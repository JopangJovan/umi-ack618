// SPDX-License-Identifier: GPL-2.0-only
/*
 * Goodix Optical Fingerprint on Display (FOD) + Xiaomi Touch FOD bridge
 * for Xiaomi Mi 10 (umi) on ACK 6.18.
 *
 * Exposes:
 *   - /dev/goodix_fp     (GF_IOC_* ioctls + Netlink 25 IRQ events)
 *   - /dev/xiaomi-touch  (0x5400 mode/value ioctl for fod-touchcmd)
 */

#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/pm_qos.h>
#include <linux/pm_wakeup.h>
#include <linux/skbuff.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <net/sock.h>

#define NETLINK_GOODIX          25
#define GF_NET_EVENT_IRQ        1

#define GF_IOC_MAGIC            'g'
#define GF_IOC_INIT             _IOR(GF_IOC_MAGIC, 0, u8)
#define GF_IOC_EXIT             _IO(GF_IOC_MAGIC, 1)
#define GF_IOC_RESET            _IO(GF_IOC_MAGIC, 2)
#define GF_IOC_ENABLE_IRQ       _IO(GF_IOC_MAGIC, 3)
#define GF_IOC_DISABLE_IRQ      _IO(GF_IOC_MAGIC, 4)
#define GF_IOC_ENABLE_SPI_CLK   _IOW(GF_IOC_MAGIC, 5, u32)
#define GF_IOC_DISABLE_SPI_CLK  _IO(GF_IOC_MAGIC, 6)
#define GF_IOC_ENABLE_POWER     _IO(GF_IOC_MAGIC, 7)
#define GF_IOC_DISABLE_POWER    _IO(GF_IOC_MAGIC, 8)
#define GF_IOC_ENTER_SLEEP_MODE _IO(GF_IOC_MAGIC, 11)
#define GF_IOC_GET_FW_INFO      _IOR(GF_IOC_MAGIC, 12, u8)
#define GF_IOC_REMOVE           _IO(GF_IOC_MAGIC, 13)
#define GF_IOC_CHIP_READY       _IO(GF_IOC_MAGIC, 14)

struct goodix_fp_dev {
	struct device *dev;
	struct miscdevice misc;
	struct miscdevice touch_misc;
	struct gpio_desc *pwr_gpio;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *irq_gpio;
	int irq;
	bool irq_enabled;
	bool irq_wake_enabled;
	struct sock *nl_sk;
	u32 nl_pid;
	struct mutex lock;
	struct pm_qos_request latency_qos;
	struct work_struct qos_boost_work;
	struct delayed_work qos_release_work;
};

static struct goodix_fp_dev *g_fp;

static void goodix_nl_send(struct goodix_fp_dev *fp, u8 msg_type)
{
	struct sk_buff *skb;
	struct nlmsghdr *nlh;
	u32 pid = READ_ONCE(fp->nl_pid);

	if (!fp->nl_sk || !pid)
		return;

	skb = nlmsg_new(1, GFP_ATOMIC);
	if (!skb)
		return;

	nlh = nlmsg_put(skb, 0, 0, 0, 1, 0);
	if (!nlh) {
		kfree_skb(skb);
		return;
	}
	NETLINK_CB(skb).portid = 0;
	NETLINK_CB(skb).dst_group = 0;
	*(u8 *)nlmsg_data(nlh) = msg_type;
	nlmsg_unicast(fp->nl_sk, skb, pid);
}

static void goodix_nl_recv(struct sk_buff *skb)
{
	struct nlmsghdr *nlh;

	if (!g_fp || !skb || skb->len < nlmsg_total_size(0))
		return;

	nlh = nlmsg_hdr(skb);
	if (nlh->nlmsg_pid) {
		WRITE_ONCE(g_fp->nl_pid, nlh->nlmsg_pid);
		dev_info(g_fp->dev, "Goodix FOD netlink registered pid=%u\n", nlh->nlmsg_pid);
	}
}

static void goodix_qos_release_work(struct work_struct *work)
{
	struct goodix_fp_dev *fp = container_of(to_delayed_work(work),
						struct goodix_fp_dev,
						qos_release_work);

	cpu_latency_qos_update_request(&fp->latency_qos, PM_QOS_DEFAULT_VALUE);
}

static void goodix_boost_latency(struct goodix_fp_dev *fp, unsigned int ms)
{
	/* Block deep CPU C-states during optical SPI readout + TZ matching */
	cpu_latency_qos_update_request(&fp->latency_qos, 0);
	mod_delayed_work(system_highpri_wq, &fp->qos_release_work,
			 msecs_to_jiffies(ms));
}

static void goodix_qos_boost_work(struct work_struct *work)
{
	struct goodix_fp_dev *fp = container_of(work, struct goodix_fp_dev,
						qos_boost_work);

	goodix_boost_latency(fp, 500);
}

static irqreturn_t goodix_irq_handler(int irq, void *data)
{
	struct goodix_fp_dev *fp = data;

	pm_wakeup_event(fp->dev, 1000);
	goodix_nl_send(fp, GF_NET_EVENT_IRQ);
	queue_work(system_highpri_wq, &fp->qos_boost_work);
	return IRQ_HANDLED;
}

static void goodix_hw_reset(struct goodix_fp_dev *fp, u32 delay_ms)
{
	if (!fp->reset_gpio)
		return;

	gpiod_set_value_cansleep(fp->reset_gpio, 0);
	usleep_range(3000, 3500);
	gpiod_set_value_cansleep(fp->reset_gpio, 1);
	if (delay_ms) {
		if (delay_ms < 20)
			usleep_range(delay_ms * 1000, delay_ms * 1000 + 500);
		else
			msleep(delay_ms);
	}
}

static long goodix_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct goodix_fp_dev *fp = container_of(filp->private_data,
						struct goodix_fp_dev, misc);
	u8 netlink_route = NETLINK_GOODIX;
	u8 fw_info = 0;

	if (_IOC_TYPE(cmd) != GF_IOC_MAGIC)
		return -ENOTTY;

	mutex_lock(&fp->lock);
	switch (_IOC_NR(cmd)) {
	case 0: /* GF_IOC_INIT */
		if (arg && copy_to_user((void __user *)arg, &netlink_route, sizeof(netlink_route))) {
			mutex_unlock(&fp->lock);
			return -EFAULT;
		}
		break;
	case 1: /* GF_IOC_EXIT */
		WRITE_ONCE(fp->nl_pid, 0);
		break;
	case 2: /* GF_IOC_RESET */
		goodix_hw_reset(fp, 5);
		break;
	case 3: /* GF_IOC_ENABLE_IRQ */
		if (fp->irq > 0 && !fp->irq_enabled) {
			enable_irq(fp->irq);
			if (!fp->irq_wake_enabled && enable_irq_wake(fp->irq) == 0)
				fp->irq_wake_enabled = true;
			fp->irq_enabled = true;
		}
		break;
	case 4: /* GF_IOC_DISABLE_IRQ */
		if (fp->irq > 0 && fp->irq_enabled) {
			if (fp->irq_wake_enabled) {
				disable_irq_wake(fp->irq);
				fp->irq_wake_enabled = false;
			}
			disable_irq_nosync(fp->irq);
			fp->irq_enabled = false;
		}
		break;
	case 5: /* GF_IOC_ENABLE_SPI_CLK */
		goodix_boost_latency(fp, 500);
		break;
	case 6: /* GF_IOC_DISABLE_SPI_CLK */
	case 11: /* GF_IOC_ENTER_SLEEP_MODE */
	case 13: /* GF_IOC_REMOVE */
	case 14: /* GF_IOC_CHIP_READY */
		break;
	case 7: /* GF_IOC_ENABLE_POWER */
		if (fp->pwr_gpio) {
			gpiod_set_value_cansleep(fp->pwr_gpio, 1);
			usleep_range(10000, 11000);
		}
		break;
	case 8: /* GF_IOC_DISABLE_POWER */
		if (fp->pwr_gpio)
			gpiod_set_value_cansleep(fp->pwr_gpio, 0);
		break;
	case 12: /* GF_IOC_GET_FW_INFO */
		if (arg && copy_to_user((void __user *)arg, &fw_info, sizeof(fw_info))) {
			mutex_unlock(&fp->lock);
			return -EFAULT;
		}
		break;
	default:
		break;
	}
	mutex_unlock(&fp->lock);
	return 0;
}

static const struct file_operations goodix_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = goodix_ioctl,
	.compat_ioctl = goodix_ioctl,
};

/*
 * /dev/xiaomi-touch bridge (stock 4.19 xiaomi_touch.h ABI):
 *   TOUCH_MAGIC = 'T' (0x54)
 *     nr 0 = SET_CUR_VALUE (0x5400): int buf[2] = { mode, value }
 *     nr 1 = GET_CUR_VALUE (0x5401): int buf[2] = { mode, ... } -> buf[0] = value
 *     nr 2 = RESET_MODE    (0x5402): int buf[2] = { mode, ... }
 *     nr 3 = GET_MAX_VALUE (0x5403)
 *     nr 4 = GET_MIN_VALUE (0x5404)
 *     nr 5 = GET_DEF_VALUE (0x5405)
 *   Mode 14 = Touch_Doubletap_Mode -> wired into fts521 DT2W.
 */
#define XIAOMI_TOUCH_MAGIC		'T'
#define XIAOMI_TOUCH_DOUBLETAP_MODE	14
#define XIAOMI_TOUCH_MODE_MAX		32

static int xiaomi_touch_modes[XIAOMI_TOUCH_MODE_MAX];

int __weak fts_umi_set_dt2w(bool enable)
{
	return 0;
}

static int xiaomi_touch_apply_mode(int mode, int val)
{
	if (mode < 0 || mode >= XIAOMI_TOUCH_MODE_MAX)
		return -EINVAL;

	xiaomi_touch_modes[mode] = val;
	pr_info("xiaomi-touch: set mode=%d val=%d\n", mode, val);

	if (mode == XIAOMI_TOUCH_DOUBLETAP_MODE)
		return fts_umi_set_dt2w(val != 0);

	return 0;
}

static long xiaomi_touch_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	int buf[2] = { 0, 0 };
	unsigned int nr = _IOC_NR(cmd);

	if (_IOC_TYPE(cmd) != XIAOMI_TOUCH_MAGIC)
		return 0;

	if (!arg)
		return -EINVAL;

	if (copy_from_user(buf, (void __user *)arg, sizeof(buf)))
		return -EFAULT;

	switch (nr) {
	case 0: /* TOUCH_IOC_SET_CUR_VALUE / SETMODE (0x5400) */
		return xiaomi_touch_apply_mode(buf[0], buf[1]);
	case 1: /* TOUCH_IOC_GET_CUR_VALUE / GETMODE (0x5401) */
		if (buf[0] < 0 || buf[0] >= XIAOMI_TOUCH_MODE_MAX)
			return -EINVAL;
		buf[0] = xiaomi_touch_modes[buf[0]];
		if (copy_to_user((void __user *)arg, buf, sizeof(buf)))
			return -EFAULT;
		return 0;
	case 2: /* TOUCH_IOC_RESET_MODE (0x5402) */
		return xiaomi_touch_apply_mode(buf[0], 0);
	case 3: /* TOUCH_IOC_GET_MAX_VALUE (0x5403) */
		buf[0] = 1;
		if (copy_to_user((void __user *)arg, buf, sizeof(buf)))
			return -EFAULT;
		return 0;
	case 4: /* TOUCH_IOC_GET_MIN_VALUE (0x5404) */
	case 5: /* TOUCH_IOC_GET_DEF_VALUE (0x5405) */
		buf[0] = 0;
		if (copy_to_user((void __user *)arg, buf, sizeof(buf)))
			return -EFAULT;
		return 0;
	default:
		return 0;
	}
}

static ssize_t xiaomi_touch_write(struct file *filp, const char __user *ubuf,
				  size_t count, loff_t *ppos)
{
	char kbuf[32];
	int mode = 0, val = 0;
	size_t len = min(count, sizeof(kbuf) - 1);

	if (copy_from_user(kbuf, ubuf, len))
		return -EFAULT;
	kbuf[len] = '\0';

	if (sscanf(kbuf, "%d,%d", &mode, &val) == 2 ||
	    sscanf(kbuf, "%d %d", &mode, &val) == 2) {
		int ret = xiaomi_touch_apply_mode(mode, val);
		if (ret)
			return ret;
	}
	return count;
}

static const struct file_operations xiaomi_touch_fops = {
	.owner = THIS_MODULE,
	.write = xiaomi_touch_write,
	.unlocked_ioctl = xiaomi_touch_ioctl,
	.compat_ioctl = xiaomi_touch_ioctl,
};

static struct gpio_desc *goodix_get_dt_gpio(struct device *dev, const char *legacy_prop,
					    const char *std_con, enum gpiod_flags flags)
{
	int gpio;
	unsigned long req_flags = (flags == GPIOD_IN) ? GPIOF_IN : GPIOF_OUT_INIT_HIGH;

	if (dev->of_node && legacy_prop) {
		gpio = of_get_named_gpio(dev->of_node, legacy_prop, 0);
		if (gpio_is_valid(gpio)) {
			if (devm_gpio_request_one(dev, gpio, req_flags, legacy_prop) == 0)
				return gpio_to_desc(gpio);
		}
	}
	return devm_gpiod_get_optional(dev, std_con, flags);
}

static int goodix_fp_probe(struct platform_device *pdev)
{
	struct goodix_fp_dev *fp;
	struct netlink_kernel_cfg nl_cfg = {
		.input = goodix_nl_recv,
	};
	int ret;

	if (g_fp)
		return -EBUSY;

	fp = devm_kzalloc(&pdev->dev, sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;

	fp->dev = &pdev->dev;
	mutex_init(&fp->lock);
	INIT_WORK(&fp->qos_boost_work, goodix_qos_boost_work);
	INIT_DELAYED_WORK(&fp->qos_release_work, goodix_qos_release_work);
	cpu_latency_qos_add_request(&fp->latency_qos, PM_QOS_DEFAULT_VALUE);
	device_init_wakeup(&pdev->dev, true);

	fp->pwr_gpio = goodix_get_dt_gpio(&pdev->dev, "fp-gpio-pwr", "pwr", GPIOD_OUT_HIGH);
	if (IS_ERR(fp->pwr_gpio))
		return PTR_ERR(fp->pwr_gpio);

	fp->reset_gpio = goodix_get_dt_gpio(&pdev->dev, "goodix,gpio-reset", "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(fp->reset_gpio))
		return PTR_ERR(fp->reset_gpio);

	fp->irq_gpio = goodix_get_dt_gpio(&pdev->dev, "goodix,gpio-irq", "irq", GPIOD_IN);
	if (IS_ERR(fp->irq_gpio))
		return PTR_ERR(fp->irq_gpio);

	if (fp->pwr_gpio) {
		gpiod_set_value_cansleep(fp->pwr_gpio, 1);
		msleep(10);
	}
	goodix_hw_reset(fp, 5);

	g_fp = fp;
	fp->nl_sk = netlink_kernel_create(&init_net, NETLINK_GOODIX, &nl_cfg);
	if (!fp->nl_sk)
		dev_warn(&pdev->dev, "failed to create netlink %d socket\n", NETLINK_GOODIX);

	if (fp->irq_gpio) {
		fp->irq = gpiod_to_irq(fp->irq_gpio);
		if (fp->irq > 0) {
			ret = devm_request_irq(&pdev->dev, fp->irq, goodix_irq_handler,
					       IRQF_TRIGGER_RISING | IRQF_ONESHOT,
					       "goodix_fp", fp);
			if (ret) {
				dev_warn(&pdev->dev, "request_irq(%d) failed: %d\n", fp->irq, ret);
				fp->irq = -1;
			} else {
				disable_irq_nosync(fp->irq);
				fp->irq_enabled = false;
			}
		}
	}

	fp->misc.minor = MISC_DYNAMIC_MINOR;
	fp->misc.name = "goodix_fp";
	fp->misc.fops = &goodix_fops;
	ret = misc_register(&fp->misc);
	if (ret)
		return ret;

	fp->touch_misc.minor = MISC_DYNAMIC_MINOR;
	fp->touch_misc.name = "xiaomi-touch";
	fp->touch_misc.fops = &xiaomi_touch_fops;
	if (misc_register(&fp->touch_misc))
		dev_warn(&pdev->dev, "failed to register /dev/xiaomi-touch\n");

	platform_set_drvdata(pdev, fp);
	dev_info(&pdev->dev, "Goodix FOD ready (/dev/goodix_fp, nl=%d, irq=%d)\n",
		 NETLINK_GOODIX, fp->irq);
	return 0;
}

static void goodix_fp_remove(struct platform_device *pdev)
{
	struct goodix_fp_dev *fp = platform_get_drvdata(pdev);

	if (fp->irq > 0 && fp->irq_wake_enabled)
		disable_irq_wake(fp->irq);
	cancel_work_sync(&fp->qos_boost_work);
	cancel_delayed_work_sync(&fp->qos_release_work);
	cpu_latency_qos_remove_request(&fp->latency_qos);
	misc_deregister(&fp->touch_misc);
	misc_deregister(&fp->misc);
	if (fp->nl_sk)
		netlink_kernel_release(fp->nl_sk);
	g_fp = NULL;
}

static const struct of_device_id goodix_fp_of_match[] = {
	{ .compatible = "goodix,fingerprint" },
	{ }
};
MODULE_DEVICE_TABLE(of, goodix_fp_of_match);

static struct platform_driver goodix_fp_driver = {
	.driver = {
		.name = "goodix_fp",
		.of_match_table = goodix_fp_of_match,
	},
	.probe = goodix_fp_probe,
	.remove = goodix_fp_remove,
};
module_platform_driver(goodix_fp_driver);

MODULE_DESCRIPTION("Goodix Optical FOD Driver for Xiaomi Mi 10 (umi)");
MODULE_LICENSE("GPL");
