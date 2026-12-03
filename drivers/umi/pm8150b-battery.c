// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal Qualcomm PM8150B Gen4 Fuel Gauge + SMB5 Charger telemetry driver
 * for Xiaomi Mi 10 (umi / SM8250) on ACK 6.18.
 *
 * Reads live battery SOC, voltage, current, temperature, and USB charging
 * state directly from the PM8150B SPMI regmap and exposes standard Linux
 * power_supply devices ("battery" and "usb") for Android health HAL.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

/* PM8150B SMB5 Charger registers (SPMI pmic@2) */
#define SMB5_CHGR_BATTERY_CHARGER_STATUS_1	0x1006
#define SMB5_CHGR_STATUS_MASK			0x07
#define SMB5_CHGR_TRICKLE			0
#define SMB5_CHGR_PRE				1
#define SMB5_CHGR_FAST				2
#define SMB5_CHGR_FULLON			3
#define SMB5_CHGR_TAPER				4
#define SMB5_CHGR_TERMINATE			5
#define SMB5_CHGR_INHIBIT			6
#define SMB5_CHGR_DISABLE			7

#define SMB5_USBIN_INT_RT_STS			0x1310
#define SMB5_USBIN_PLUGIN_RT_STS		BIT(4)

/* PM8150B Gen4 Fuel Gauge registers (SPMI pmic@2) */
#define FG_BATT_SOC_MONOTONIC_SOC		0x4009
#define FG_BATT_INFO_BATT_TEMP_LSB		0x4150
#define FG_BATT_INFO_VBATT_LSB			0x41a0
#define FG_BATT_INFO_IBATT_LSB			0x41a2

struct pm8150b_batt {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *batt_psy;
	struct power_supply *usb_psy;
	struct delayed_work poll_work;
	bool usb_awake;
};

static int pm8150b_read_u16(struct regmap *rm, unsigned int reg, u16 *out)
{
	u8 buf[2];
	int ret;

	ret = regmap_bulk_read(rm, reg, buf, 2);
	if (ret)
		return ret;
	*out = (u16)buf[0] | ((u16)buf[1] << 8);
	return 0;
}

static bool pm8150b_usb_online(struct pm8150b_batt *b)
{
	unsigned int val = 0;

	if (regmap_read(b->regmap, SMB5_USBIN_INT_RT_STS, &val))
		return false;
	return !!(val & SMB5_USBIN_PLUGIN_RT_STS);
}

static int pm8150b_batt_get_status(struct pm8150b_batt *b)
{
	unsigned int val = 0;

	if (!pm8150b_usb_online(b))
		return POWER_SUPPLY_STATUS_DISCHARGING;

	if (regmap_read(b->regmap, SMB5_CHGR_BATTERY_CHARGER_STATUS_1, &val))
		return POWER_SUPPLY_STATUS_CHARGING;

	switch (val & SMB5_CHGR_STATUS_MASK) {
	case SMB5_CHGR_TRICKLE:
	case SMB5_CHGR_PRE:
	case SMB5_CHGR_FAST:
	case SMB5_CHGR_FULLON:
	case SMB5_CHGR_TAPER:
		return POWER_SUPPLY_STATUS_CHARGING;
	case SMB5_CHGR_TERMINATE:
		return POWER_SUPPLY_STATUS_FULL;
	case SMB5_CHGR_INHIBIT:
		return POWER_SUPPLY_STATUS_NOT_CHARGING;
	default:
		return POWER_SUPPLY_STATUS_DISCHARGING;
	}
}

static int pm8150b_batt_get_prop(struct power_supply *psy,
				 enum power_supply_property psp,
				 union power_supply_propval *val)
{
	struct pm8150b_batt *b = power_supply_get_drvdata(psy);
	unsigned int u8val = 0;
	u16 u16val = 0;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = pm8150b_batt_get_status(b);
		return 0;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = POWER_SUPPLY_HEALTH_GOOD;
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LIPO;
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY:
		ret = regmap_read(b->regmap, FG_BATT_SOC_MONOTONIC_SOC, &u8val);
		if (ret)
			return ret;
		val->intval = DIV_ROUND_CLOSEST(u8val * 100, 255);
		if (val->intval > 100)
			val->intval = 100;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = pm8150b_read_u16(b->regmap, FG_BATT_INFO_VBATT_LSB, &u16val);
		if (ret)
			return ret;
		/* 122.0703 uV per LSB */
		val->intval = (int)(((u64)u16val * 122070ULL) / 1000ULL);
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		val->intval = 4450000;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
		val->intval = 3400000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = pm8150b_read_u16(b->regmap, FG_BATT_INFO_IBATT_LSB, &u16val);
		if (ret)
			return ret;
		/* Signed 16-bit, 488.28125 uA per LSB */
		val->intval = (int)(((s64)(s16)u16val * 488281LL) / 1000LL);
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		ret = pm8150b_read_u16(b->regmap, FG_BATT_INFO_BATT_TEMP_LSB, &u16val);
		if (ret)
			return ret;
		/* 0.0625 K per LSB -> tenths of deg C */
		val->intval = (int)(((s32)u16val * 625) / 1000 - 2731);
		if (val->intval < -400 || val->intval > 800)
			val->intval = 250;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		val->intval = 4780000;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		ret = regmap_read(b->regmap, FG_BATT_SOC_MONOTONIC_SOC, &u8val);
		if (ret)
			return ret;
		val->intval = (int)(((u64)u8val * 4780000ULL) / 255ULL);
		return 0;
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		val->intval = 1;
		return 0;
	default:
		return -EINVAL;
	}
}

static int pm8150b_usb_get_prop(struct power_supply *psy,
				enum power_supply_property psp,
				union power_supply_propval *val)
{
	struct pm8150b_batt *b = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = pm8150b_usb_online(b) ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = 5000000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = 2000000;
		return 0;
	default:
		return -EINVAL;
	}
}

static enum power_supply_property pm8150b_batt_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
};

static enum power_supply_property pm8150b_usb_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_MAX,
};

static const struct power_supply_desc pm8150b_batt_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = pm8150b_batt_props,
	.num_properties = ARRAY_SIZE(pm8150b_batt_props),
	.get_property = pm8150b_batt_get_prop,
};

static const struct power_supply_desc pm8150b_usb_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = pm8150b_usb_props,
	.num_properties = ARRAY_SIZE(pm8150b_usb_props),
	.get_property = pm8150b_usb_get_prop,
};

static void pm8150b_update_usb_wakeup(struct pm8150b_batt *b)
{
	bool online = pm8150b_usb_online(b);

	if (online && !b->usb_awake) {
		pm_stay_awake(b->dev);
		b->usb_awake = true;
	} else if (!online && b->usb_awake) {
		pm_relax(b->dev);
		b->usb_awake = false;
	}
}

static void pm8150b_poll_work(struct work_struct *work)
{
	struct pm8150b_batt *b = container_of(work, struct pm8150b_batt,
					      poll_work.work);

	pm8150b_update_usb_wakeup(b);
	power_supply_changed(b->batt_psy);
	power_supply_changed(b->usb_psy);
	schedule_delayed_work(&b->poll_work, msecs_to_jiffies(5000));
}

static int pm8150b_batt_probe(struct platform_device *pdev)
{
	struct power_supply_config psy_cfg = {};
	struct pm8150b_batt *b;
	unsigned int soc = 0;
	u16 vbatt = 0;

	b = devm_kzalloc(&pdev->dev, sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;

	b->dev = &pdev->dev;
	b->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!b->regmap)
		return dev_err_probe(&pdev->dev, -ENODEV, "no parent SPMI regmap\n");

	platform_set_drvdata(pdev, b);
	psy_cfg.drv_data = b;
	psy_cfg.fwnode = dev_fwnode(&pdev->dev);

	b->batt_psy = devm_power_supply_register(&pdev->dev, &pm8150b_batt_desc,
						 &psy_cfg);
	if (IS_ERR(b->batt_psy))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->batt_psy),
				     "failed to register battery psy\n");

	b->usb_psy = devm_power_supply_register(&pdev->dev, &pm8150b_usb_desc,
						&psy_cfg);
	if (IS_ERR(b->usb_psy))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->usb_psy),
				     "failed to register usb psy\n");

	regmap_read(b->regmap, FG_BATT_SOC_MONOTONIC_SOC, &soc);
	pm8150b_read_u16(b->regmap, FG_BATT_INFO_VBATT_LSB, &vbatt);
	dev_info(&pdev->dev, "PM8150B battery online: soc=%u%% vbatt=%llu mV usb=%d\n",
		 DIV_ROUND_CLOSEST(soc * 100, 255),
		 ((u64)vbatt * 122070ULL) / 1000000ULL,
		 pm8150b_usb_online(b));

	device_init_wakeup(&pdev->dev, true);
	pm8150b_update_usb_wakeup(b);

	INIT_DELAYED_WORK(&b->poll_work, pm8150b_poll_work);
	schedule_delayed_work(&b->poll_work, msecs_to_jiffies(5000));
	return 0;
}

static void pm8150b_batt_remove(struct platform_device *pdev)
{
	struct pm8150b_batt *b = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&b->poll_work);
	if (b->usb_awake) {
		pm_relax(b->dev);
		b->usb_awake = false;
	}
}

static const struct of_device_id pm8150b_batt_of_match[] = {
	{ .compatible = "qcom,pm8150b-fg-simple" },
	{ }
};
MODULE_DEVICE_TABLE(of, pm8150b_batt_of_match);

static struct platform_driver pm8150b_batt_driver = {
	.probe = pm8150b_batt_probe,
	.remove = pm8150b_batt_remove,
	.driver = {
		.name = "pm8150b-battery",
		.of_match_table = pm8150b_batt_of_match,
	},
};
module_platform_driver(pm8150b_batt_driver);

MODULE_DESCRIPTION("Minimal PM8150B Fuel Gauge + SMB5 telemetry driver for umi ACK 6.18");
MODULE_LICENSE("GPL");
