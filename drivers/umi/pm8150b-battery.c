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
#define SMB5_CHGR_FAST_CHARGE_CURRENT_CFG	0x1061	/* 50 mA / LSB */

#define SMB5_USBIN_APSD_STATUS			0x1307
#define SMB5_APSD_DTC_STATUS_DONE_BIT		BIT(0)
#define SMB5_USBIN_APSD_RESULT_STATUS		0x1308
#define SMB5_APSD_FLOAT_BIT			BIT(4)
#define SMB5_APSD_DCP_BIT			BIT(3)
#define SMB5_APSD_CDP_BIT			BIT(2)
#define SMB5_APSD_OCP_BIT			BIT(1)
#define SMB5_APSD_SDP_BIT			BIT(0)

#define SMB5_USBIN_INT_RT_STS			0x1310
#define SMB5_USBIN_PLUGIN_RT_STS		BIT(4)

#define SMB5_USBIN_CMD_APSD			0x1341
#define SMB5_CMD_ICL_OVERRIDE_BIT		BIT(1)
#define SMB5_CMD_APSD_RERUN_BIT			BIT(0)

#define SMB5_USBIN_ADAPTER_ALLOW_CFG		0x1360
#define SMB5_ADAPTER_ALLOW_5V_9V_12V		0x08
#define SMB5_USBIN_OPTIONS_1_CFG		0x1362
#define SMB5_HVDCP_EN_BIT			BIT(3)
#define SMB5_HVDCP_AUTONOMOUS_MODE_EN_BIT	BIT(0)
#define SMB5_USBIN_LOAD_CFG			0x1365
#define SMB5_ICL_OVERRIDE_AFTER_APSD_BIT	BIT(4)
#define SMB5_USBIN_ICL_OPTIONS			0x1366
#define SMB5_USBIN_MODE_CHG_BIT			BIT(0)	/* 1 = High-Current mode (>500mA) */
#define SMB5_USBIN_CURRENT_LIMIT_CFG		0x1370	/* 50 mA / LSB */
#define SMB5_USBIN_AICL_OPTIONS_CFG		0x1380
#define SMB5_USBIN_AICL_EN_BIT			BIT(2)
#define SMB5_USBIN_AICL_RERUN_EN_BIT		BIT(4)
#define SMB5_MISC_ICL_STATUS			0x1607	/* 50 mA / LSB */

#define SMB5_STEP_UA				50000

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
	bool last_online;
	int icl_ua;
	int fcc_ua;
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

static enum power_supply_usb_type pm8150b_get_usb_type(struct pm8150b_batt *b)
{
	unsigned int apsd_sts = 0, apsd_res = 0;

	if (!pm8150b_usb_online(b))
		return POWER_SUPPLY_USB_TYPE_UNKNOWN;

	if (regmap_read(b->regmap, SMB5_USBIN_APSD_STATUS, &apsd_sts) ||
	    !(apsd_sts & SMB5_APSD_DTC_STATUS_DONE_BIT))
		return POWER_SUPPLY_USB_TYPE_SDP;

	if (regmap_read(b->regmap, SMB5_USBIN_APSD_RESULT_STATUS, &apsd_res))
		return POWER_SUPPLY_USB_TYPE_SDP;

	if (apsd_res & SMB5_APSD_DCP_BIT)
		return POWER_SUPPLY_USB_TYPE_DCP;
	if (apsd_res & SMB5_APSD_CDP_BIT)
		return POWER_SUPPLY_USB_TYPE_CDP;
	if (apsd_res & (SMB5_APSD_OCP_BIT | SMB5_APSD_FLOAT_BIT))
		return POWER_SUPPLY_USB_TYPE_DCP;
	return POWER_SUPPLY_USB_TYPE_SDP;
}

static void pm8150b_configure_charger(struct pm8150b_batt *b)
{
	enum power_supply_usb_type usb_type;
	unsigned int apsd_res = 0, icl_sts = 0;
	int target_icl_ua, target_fcc_ua;

	if (!pm8150b_usb_online(b)) {
		b->icl_ua = 0;
		b->fcc_ua = 0;
		return;
	}

	usb_type = pm8150b_get_usb_type(b);
	regmap_read(b->regmap, SMB5_USBIN_APSD_RESULT_STATUS, &apsd_res);

	/*
	 * Enable SMB5 High-Current mode + hardware AICL (so weak cables/ports
	 * automatically back off safely before VBUS droops) + HVDCP autonomous
	 * 9V/12V negotiation for Quick Charge wall adapters.
	 */
	if (usb_type == POWER_SUPPLY_USB_TYPE_DCP ||
	    usb_type == POWER_SUPPLY_USB_TYPE_CDP) {
		target_icl_ua = 3000000; /* 3.0A max (AICL auto-scales to adapter) */
		target_fcc_ua = 3000000; /* 3.0A fast charge (safe for 4780mAh) */
	} else {
		/* USB SDP (PC host): request 1.0A with AICL safe fallback */
		target_icl_ua = 1000000;
		target_fcc_ua = 1500000;
	}

	/* Allow 5V/9V/12V adapters and autonomous HVDCP (QC 2.0/3.0) */
	regmap_write(b->regmap, SMB5_USBIN_ADAPTER_ALLOW_CFG,
		     SMB5_ADAPTER_ALLOW_5V_9V_12V);
	regmap_update_bits(b->regmap, SMB5_USBIN_OPTIONS_1_CFG,
			   SMB5_HVDCP_EN_BIT | SMB5_HVDCP_AUTONOMOUS_MODE_EN_BIT,
			   SMB5_HVDCP_EN_BIT | SMB5_HVDCP_AUTONOMOUS_MODE_EN_BIT);

	/* Enable hardware AICL so input current never collapses weak adapters */
	regmap_update_bits(b->regmap, SMB5_USBIN_AICL_OPTIONS_CFG,
			   SMB5_USBIN_AICL_EN_BIT | SMB5_USBIN_AICL_RERUN_EN_BIT,
			   SMB5_USBIN_AICL_EN_BIT | SMB5_USBIN_AICL_RERUN_EN_BIT);

	/* Switch from USB51 (500mA) to High-Current mode and override APSD ICL */
	regmap_update_bits(b->regmap, SMB5_USBIN_ICL_OPTIONS,
			   SMB5_USBIN_MODE_CHG_BIT, SMB5_USBIN_MODE_CHG_BIT);
	regmap_update_bits(b->regmap, SMB5_USBIN_LOAD_CFG,
			   SMB5_ICL_OVERRIDE_AFTER_APSD_BIT,
			   SMB5_ICL_OVERRIDE_AFTER_APSD_BIT);
	regmap_write(b->regmap, SMB5_USBIN_CURRENT_LIMIT_CFG,
		     target_icl_ua / SMB5_STEP_UA);
	regmap_write(b->regmap, SMB5_CHGR_FAST_CHARGE_CURRENT_CFG,
		     target_fcc_ua / SMB5_STEP_UA);
	regmap_update_bits(b->regmap, SMB5_USBIN_CMD_APSD,
			   SMB5_CMD_ICL_OVERRIDE_BIT, SMB5_CMD_ICL_OVERRIDE_BIT);

	b->icl_ua = target_icl_ua;
	b->fcc_ua = target_fcc_ua;

	regmap_read(b->regmap, SMB5_MISC_ICL_STATUS, &icl_sts);
	dev_info(b->dev,
		 "SMB5 charge cfg: usb_type=%d apsd=0x%02x target_icl=%dmA target_fcc=%dmA hw_icl=%dmA\n",
		 usb_type, apsd_res, target_icl_ua / 1000, target_fcc_ua / 1000,
		 icl_sts * (SMB5_STEP_UA / 1000));
}

static int pm8150b_usb_get_prop(struct power_supply *psy,
				enum power_supply_property psp,
				union power_supply_propval *val)
{
	struct pm8150b_batt *b = power_supply_get_drvdata(psy);
	unsigned int icl_sts = 0;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = pm8150b_usb_online(b) ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = pm8150b_get_usb_type(b);
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = 9000000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = b->icl_ua ?: 3000000;
		return 0;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		if (!regmap_read(b->regmap, SMB5_MISC_ICL_STATUS, &icl_sts))
			val->intval = icl_sts * SMB5_STEP_UA;
		else
			val->intval = b->icl_ua;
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
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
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
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
		     BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP),
	.properties = pm8150b_usb_props,
	.num_properties = ARRAY_SIZE(pm8150b_usb_props),
	.get_property = pm8150b_usb_get_prop,
};

static void pm8150b_update_usb_wakeup(struct pm8150b_batt *b)
{
	bool online = pm8150b_usb_online(b);

	if (online != b->last_online) {
		b->last_online = online;
		if (online)
			pm8150b_configure_charger(b);
	}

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
