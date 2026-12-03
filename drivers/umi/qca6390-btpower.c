// SPDX-License-Identifier: GPL-2.0-only
/*
 * QCA6390 /dev/btpower compatibility driver for Android vendor.qti.bluetooth@1.0
 *
 * Exposes /dev/btpower misc device and delegates BT power-on/power-off
 * (BT_EN GPIO + QCA6390 PMU regulators) to mainline pwrseq-qcom-wcn.
 */

#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pwrseq/consumer.h>
#include <linux/uaccess.h>

#define BT_CMD_PWR_CTRL       0xbfad
#define BT_CMD_CHIPSET_VERS   0xbfae
#define BT_CMD_GET_CHIPSET_ID 0xbfaf
#define BT_CMD_CHECK_SW_CTRL  0xbfb0
#define BT_CMD_GET_VAL        0xbfb1
#define BT_CMD_SET_RADIO_ST   0xbfb2
#define BT_CMD_SET_TCS        0xbfc0

struct qca6390_btpower {
	struct device *dev;
	struct pwrseq_desc *pwrseq;
	struct mutex lock;
	bool powered;
	u32 soc_ver;
};

static struct qca6390_btpower *g_btpwr;

static long btpower_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct qca6390_btpower *ctx = g_btpwr;
	int ret = 0;

	if (!ctx)
		return -ENODEV;

	mutex_lock(&ctx->lock);
	switch (cmd) {
	case BT_CMD_PWR_CTRL:
		dev_info(ctx->dev, "BT_CMD_PWR_CTRL: arg=%lu (powered=%d)\n",
			 arg, ctx->powered);
		if (arg == 1) {
			if (!ctx->powered) {
				ret = pwrseq_power_on(ctx->pwrseq);
				if (!ret)
					ctx->powered = true;
				else
					dev_err(ctx->dev, "pwrseq_power_on failed: %d\n", ret);
			}
		} else if (arg == 0) {
			if (ctx->powered) {
				ret = pwrseq_power_off(ctx->pwrseq);
				if (!ret)
					ctx->powered = false;
				else
					dev_err(ctx->dev, "pwrseq_power_off failed: %d\n", ret);
			}
		} else if (arg == 2) {
			/* Retention mode: keep BT powered */
			ret = 0;
		}
		break;

	case BT_CMD_CHIPSET_VERS:
		ctx->soc_ver = (u32)arg;
		dev_info(ctx->dev, "BT_CMD_CHIPSET_VERS: 0x%08x\n", ctx->soc_ver);
		break;

	case BT_CMD_GET_CHIPSET_ID:
	case BT_CMD_CHECK_SW_CTRL:
	case BT_CMD_GET_VAL:
	case BT_CMD_SET_RADIO_ST:
	case BT_CMD_SET_TCS:
		ret = 0;
		break;

	default:
		dev_dbg(ctx->dev, "Unhandled btpower ioctl 0x%x (arg=0x%lx)\n", cmd, arg);
		ret = 0;
		break;
	}
	mutex_unlock(&ctx->lock);
	return ret;
}

static const struct file_operations btpower_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = btpower_ioctl,
	.compat_ioctl   = btpower_ioctl,
};

static struct miscdevice btpower_miscdev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = "btpower",
	.fops  = &btpower_fops,
	.mode  = 0666,
};

static int qca6390_btpower_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct qca6390_btpower *ctx;
	int ret;

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->dev = dev;
	mutex_init(&ctx->lock);

	ctx->pwrseq = devm_pwrseq_get(dev, "bluetooth");
	if (IS_ERR(ctx->pwrseq))
		return dev_err_probe(dev, PTR_ERR(ctx->pwrseq),
				     "Failed to get bluetooth pwrseq\n");

	g_btpwr = ctx;
	platform_set_drvdata(pdev, ctx);

	ret = misc_register(&btpower_miscdev);
	if (ret) {
		g_btpwr = NULL;
		return dev_err_probe(dev, ret, "Failed to register /dev/btpower\n");
	}

	dev_info(dev, "QCA6390 /dev/btpower registered via pwrseq-qcom-wcn\n");
	return 0;
}

static void qca6390_btpower_remove(struct platform_device *pdev)
{
	struct qca6390_btpower *ctx = platform_get_drvdata(pdev);

	misc_deregister(&btpower_miscdev);
	mutex_lock(&ctx->lock);
	if (ctx->powered) {
		pwrseq_power_off(ctx->pwrseq);
		ctx->powered = false;
	}
	mutex_unlock(&ctx->lock);
	g_btpwr = NULL;
}

static const struct of_device_id qca6390_btpower_of_match[] = {
	{ .compatible = "umi,qca6390-btpower" },
	{ }
};
MODULE_DEVICE_TABLE(of, qca6390_btpower_of_match);

static struct platform_driver qca6390_btpower_driver = {
	.probe  = qca6390_btpower_probe,
	.remove = qca6390_btpower_remove,
	.driver = {
		.name           = "qca6390-btpower",
		.of_match_table = qca6390_btpower_of_match,
	},
};
module_platform_driver(qca6390_btpower_driver);

MODULE_DESCRIPTION("QCA6390 /dev/btpower pwrseq bridge for Android Bluetooth HAL");
MODULE_LICENSE("GPL");
