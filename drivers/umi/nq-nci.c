// SPDX-License-Identifier: GPL-2.0-only
/*
 * NXP SN100U / Qualcomm /dev/nq-nci I2C NFC driver for Xiaomi Mi 10 (umi) on ACK 6.18.
 * Supports Android android.hardware.nfc@1.2-service (NXP NCI HAL).
 */

#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define NQ_MAGIC            0xE9
#define NFC_SET_PWR         _IOW(NQ_MAGIC, 0x01, unsigned int)
#define ESE_SET_PWR         _IOW(NQ_MAGIC, 0x02, unsigned int)
#define ESE_GET_PWR         _IOR(NQ_MAGIC, 0x03, unsigned int)
#define SET_RX_BLOCK        _IOW(NQ_MAGIC, 0x04, unsigned int)
#define SET_EMULATOR_TEST   _IOW(NQ_MAGIC, 0x05, unsigned int)
#define NFCC_INIT_CORE_RST  _IOW(NQ_MAGIC, 0x06, unsigned int)
#define NFC_GET_PLATFORM    _IOR(NQ_MAGIC, 0x07, unsigned int)

#define MAX_BUFFER_SIZE     512
#define NCI_HDR_LEN         3

struct nq_dev {
	struct i2c_client *client;
	struct miscdevice miscdev;
	struct gpio_desc *irq_gpio;
	struct gpio_desc *ven_gpio;
	struct gpio_desc *firm_gpio;
	struct gpio_desc *clkreq_gpio;

	wait_queue_head_t read_wq;
	struct mutex read_mutex;
	spinlock_t irq_lock;
	bool irq_enabled;
	bool release_read;
	int irq;
	u32 ese_pwr_state;
};

static struct nq_dev *g_nq;

static void nq_disable_irq_nosync(struct nq_dev *nq)
{
	unsigned long flags;

	spin_lock_irqsave(&nq->irq_lock, flags);
	if (nq->irq_enabled) {
		disable_irq_nosync(nq->irq);
		nq->irq_enabled = false;
	}
	spin_unlock_irqrestore(&nq->irq_lock, flags);
}

static void nq_enable_irq(struct nq_dev *nq)
{
	unsigned long flags;

	spin_lock_irqsave(&nq->irq_lock, flags);
	if (!nq->irq_enabled) {
		nq->irq_enabled = true;
		enable_irq(nq->irq);
	}
	spin_unlock_irqrestore(&nq->irq_lock, flags);
}

static irqreturn_t nq_irq_handler(int irq, void *dev_id)
{
	struct nq_dev *nq = dev_id;

	nq_disable_irq_nosync(nq);
	wake_up_interruptible(&nq->read_wq);
	return IRQ_HANDLED;
}

static ssize_t nq_dev_read(struct file *filp, char __user *buf,
			   size_t count, loff_t *offset)
{
	struct nq_dev *nq = g_nq;
	u8 tmp[MAX_BUFFER_SIZE];
	int ret;

	if (!nq)
		return -ENODEV;
	if (count > MAX_BUFFER_SIZE)
		count = MAX_BUFFER_SIZE;

	mutex_lock(&nq->read_mutex);

	if (!gpiod_get_value_cansleep(nq->irq_gpio)) {
		if (filp->f_flags & O_NONBLOCK) {
			ret = -EAGAIN;
			goto out;
		}
		nq->release_read = false;
		nq_enable_irq(nq);
		ret = wait_event_interruptible(
			nq->read_wq,
			gpiod_get_value_cansleep(nq->irq_gpio) || nq->release_read);
		nq_disable_irq_nosync(nq);
		if (ret)
			goto out;
		if (nq->release_read) {
			ret = -EIO;
			goto out;
		}
	}

	ret = i2c_master_recv(nq->client, tmp, count);
	if (ret < 0)
		goto out;
	if (ret > count) {
		ret = -EIO;
		goto out;
	}
	if (copy_to_user(buf, tmp, ret))
		ret = -EFAULT;

out:
	mutex_unlock(&nq->read_mutex);
	return ret;
}

static ssize_t nq_dev_write(struct file *filp, const char __user *buf,
			    size_t count, loff_t *offset)
{
	struct nq_dev *nq = g_nq;
	u8 tmp[MAX_BUFFER_SIZE];
	int ret;

	if (!nq)
		return -ENODEV;
	if (count > MAX_BUFFER_SIZE)
		count = MAX_BUFFER_SIZE;
	if (copy_from_user(tmp, buf, count))
		return -EFAULT;

	ret = i2c_master_send(nq->client, tmp, count);
	if (ret != count)
		return ret < 0 ? ret : -EIO;
	return ret;
}

static __poll_t nq_dev_poll(struct file *filp, poll_table *wait)
{
	struct nq_dev *nq = g_nq;
	__poll_t mask = 0;

	if (!nq)
		return EPOLLERR;

	poll_wait(filp, &nq->read_wq, wait);
	if (gpiod_get_value_cansleep(nq->irq_gpio))
		mask |= EPOLLIN | EPOLLRDNORM;
	else
		nq_enable_irq(nq);
	return mask;
}

static long nq_dev_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct nq_dev *nq = g_nq;

	if (!nq)
		return -ENODEV;

	switch (cmd) {
	case NFC_SET_PWR:
		if (arg == 0) {
			/* Power off */
			if (nq->firm_gpio)
				gpiod_set_value_cansleep(nq->firm_gpio, 0);
			if (nq->ven_gpio)
				gpiod_set_value_cansleep(nq->ven_gpio, 0);
			msleep(10);
		} else if (arg == 1) {
			/* Power on (NCI normal mode) */
			if (nq->firm_gpio)
				gpiod_set_value_cansleep(nq->firm_gpio, 0);
			if (nq->ven_gpio)
				gpiod_set_value_cansleep(nq->ven_gpio, 1);
			msleep(10);
		} else if (arg == 2) {
			/* Firmware download mode */
			if (nq->ven_gpio)
				gpiod_set_value_cansleep(nq->ven_gpio, 0);
			if (nq->firm_gpio)
				gpiod_set_value_cansleep(nq->firm_gpio, 1);
			msleep(10);
			if (nq->ven_gpio)
				gpiod_set_value_cansleep(nq->ven_gpio, 1);
			msleep(10);
		} else if (arg == 3 || arg == 4) {
			/* Hard reset / cold reset */
			if (nq->ven_gpio) {
				gpiod_set_value_cansleep(nq->ven_gpio, 0);
				msleep(10);
				gpiod_set_value_cansleep(nq->ven_gpio, 1);
				msleep(10);
			}
		} else if (arg == 5) {
			/* Unblock pending read */
			nq->release_read = true;
			wake_up_interruptible(&nq->read_wq);
		}
		return 0;

	case ESE_SET_PWR:
		nq->ese_pwr_state = (u32)arg;
		return 0;

	case ESE_GET_PWR:
		return nq->ese_pwr_state;

	case SET_RX_BLOCK:
	case SET_EMULATOR_TEST:
	case NFCC_INIT_CORE_RST:
	case NFC_GET_PLATFORM:
		return 0;

	default:
		return 0;
	}
}

static const struct file_operations nq_dev_fops = {
	.owner          = THIS_MODULE,
	.read           = nq_dev_read,
	.write          = nq_dev_write,
	.poll           = nq_dev_poll,
	.unlocked_ioctl = nq_dev_ioctl,
	.compat_ioctl   = nq_dev_ioctl,
};

static int nq_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct nq_dev *nq;
	int ret;

	nq = devm_kzalloc(dev, sizeof(*nq), GFP_KERNEL);
	if (!nq)
		return -ENOMEM;

	nq->client = client;
	init_waitqueue_head(&nq->read_wq);
	mutex_init(&nq->read_mutex);
	spin_lock_init(&nq->irq_lock);

	nq->irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(nq->irq_gpio))
		return dev_err_probe(dev, PTR_ERR(nq->irq_gpio), "irq gpio failed\n");

	nq->ven_gpio = devm_gpiod_get_optional(dev, "ven", GPIOD_OUT_LOW);
	if (IS_ERR(nq->ven_gpio))
		return dev_err_probe(dev, PTR_ERR(nq->ven_gpio), "ven gpio failed\n");

	nq->firm_gpio = devm_gpiod_get_optional(dev, "firm", GPIOD_OUT_LOW);
	if (IS_ERR(nq->firm_gpio))
		return dev_err_probe(dev, PTR_ERR(nq->firm_gpio), "firm gpio failed\n");

	nq->clkreq_gpio = devm_gpiod_get_optional(dev, "clkreq", GPIOD_IN);
	if (IS_ERR(nq->clkreq_gpio))
		nq->clkreq_gpio = NULL;

	nq->irq = gpiod_to_irq(nq->irq_gpio);
	if (nq->irq < 0)
		return dev_err_probe(dev, nq->irq, "gpiod_to_irq failed\n");

	nq->irq_enabled = true;
	ret = devm_request_irq(dev, nq->irq, nq_irq_handler,
			       IRQF_TRIGGER_HIGH, "nq-nci", nq);
	if (ret)
		return dev_err_probe(dev, ret, "request_irq failed\n");
	nq_disable_irq_nosync(nq);

	nq->miscdev.minor = MISC_DYNAMIC_MINOR;
	nq->miscdev.name  = "nq-nci";
	nq->miscdev.fops  = &nq_dev_fops;
	nq->miscdev.mode  = 0666;

	g_nq = nq;
	i2c_set_clientdata(client, nq);

	ret = misc_register(&nq->miscdev);
	if (ret) {
		g_nq = NULL;
		return dev_err_probe(dev, ret, "misc_register /dev/nq-nci failed\n");
	}

	dev_info(dev, "NXP SN100U /dev/nq-nci registered (irq=%d)\n", nq->irq);
	return 0;
}

static void nq_remove(struct i2c_client *client)
{
	struct nq_dev *nq = i2c_get_clientdata(client);

	nq_disable_irq_nosync(nq);
	misc_deregister(&nq->miscdev);
	g_nq = NULL;
}

static const struct of_device_id nq_of_match[] = {
	{ .compatible = "qcom,sn-nci" },
	{ .compatible = "qcom,nq-nci" },
	{ }
};
MODULE_DEVICE_TABLE(of, nq_of_match);

static const struct i2c_device_id nq_id[] = {
	{ "nq-nci", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, nq_id);

static struct i2c_driver nq_driver = {
	.driver = {
		.name           = "nq-nci",
		.of_match_table = nq_of_match,
	},
	.probe    = nq_probe,
	.remove   = nq_remove,
	.id_table = nq_id,
};
module_i2c_driver(nq_driver);

MODULE_DESCRIPTION("NXP SN100U /dev/nq-nci I2C NFC driver for Xiaomi Mi 10 (umi)");
MODULE_LICENSE("GPL");
