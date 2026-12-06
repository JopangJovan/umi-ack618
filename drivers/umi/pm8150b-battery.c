// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal Qualcomm PM8150B Gen4 Fuel Gauge + SMB5 Charger telemetry driver
 * for Xiaomi Mi 10 (umi / SM8250) on ACK 6.18.
 *
 * Reads live battery SOC, voltage, current, temperature, and USB/wireless
 * charging state directly from the PM8150B SPMI regmap and exposes standard
 * Linux power_supply devices ("battery", "usb", and "wireless") for Android
 * health HAL, plus OTG/wireless VBUS path GPIO routing.
 */
#include <linux/gpio/consumer.h>
#include <linux/jiffies.h>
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
#define SMB5_CHGR_CHARGING_ENABLE_CMD		0x1042
#define SMB5_CHARGING_ENABLE_CMD_BIT		BIT(0)

#define SMB5_DCDC_ICL_MAX_STATUS		0x1106	/* 50 mA / LSB */
#define SMB5_DCDC_ICL_STATUS			0x1107	/* 50 mA / LSB */
#define SMB5_DCDC_AICL_ICL_STATUS		0x1108	/* 50 mA / LSB */
#define SMB5_DCDC_POWER_PATH_STATUS		0x110B
#define SMB5_DCDC_CMD_OTG			0x1140
#define SMB5_OTG_EN_BIT				BIT(0)
#define SMB5_DCDC_OTG_CURRENT_LIMIT_CFG		0x1152
#define SMB5_DCDC_OTG_1500MA			0x02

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

#define SMB5_USBIN_CMD_IL			0x1340
#define SMB5_USBIN_SUSPEND_BIT			BIT(0)
#define SMB5_USBIN_CMD_APSD			0x1341
#define SMB5_CMD_APSD_RERUN_BIT			BIT(0)
#define SMB5_USBIN_CMD_ICL_OVERRIDE		0x1342
#define SMB5_CMD_ICL_OVERRIDE_BIT		BIT(0)

#define SMB5_USBIN_ADAPTER_ALLOW_CFG		0x1360
#define SMB5_ADAPTER_ALLOW_5V_TO_12V		0x0c
#define SMB5_USBIN_OPTIONS_1_CFG		0x1362
#define SMB5_HVDCP_AUTH_ALG_EN_BIT		BIT(6)
#define SMB5_HVDCP_AUTONOMOUS_MODE_EN_BIT	BIT(5)
#define SMB5_BC1P2_SRC_DETECT_BIT		BIT(3)
#define SMB5_HVDCP_EN_BIT			BIT(2)
#define SMB5_USBIN_OPTIONS_2_CFG		0x1363
#define SMB5_FLOAT_DIS_CHGING_BIT		BIT(2)
#define SMB5_SUSPEND_FLOAT_BIT			BIT(1)
#define SMB5_USBIN_LOAD_CFG			0x1365
#define SMB5_ICL_OVERRIDE_AFTER_APSD_BIT	BIT(4)
#define SMB5_USBIN_ICL_OPTIONS			0x1366
#define SMB5_USB51_MODE_BIT			BIT(1)
#define SMB5_USBIN_MODE_CHG_BIT			BIT(0)	/* 1 = High-Current mode (>500mA) */
#define SMB5_USBIN_CURRENT_LIMIT_CFG		0x1370	/* 50 mA / LSB */
#define SMB5_USBIN_AICL_OPTIONS_CFG		0x1380
#define SMB5_USBIN_AICL_EN_BIT			BIT(2)
#define SMB5_USBIN_AICL_RERUN_EN_BIT		BIT(4)

#define SMB5_MISC_WD_CFG			0x1651
#define SMB5_WD_CFG_DISABLE_MASK		(BIT(7) | BIT(6) | BIT(1))
#define SMB5_MISC_SNARL_BARK_BITE_WD_CFG	0x1653

#define SMB5_STEP_UA				50000
#define SMB5_POLL_MS				1000
#define TCPM_PSY_NAME				"tcpm-source-psy-c440000.spmi:pmic@2:typec@1500"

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
	struct power_supply *wls_psy;
	struct power_supply *tcpm_psy;
	struct gpio_desc *ncp_en_gpio;
	struct gpio_desc *ncp_pass_gpio;
	struct gpio_desc *dc_chg_gpio;
	struct gpio_desc *vbus_dis_gpio;
	struct gpio_desc *wpc_det_gpio;
	struct delayed_work poll_work;
	bool usb_awake;
	bool last_online;
	bool last_wls_online;
	bool last_otg_active;
	enum power_supply_usb_type last_usb_type;
	bool last_pd_active;
	int last_pd_uv;
	int last_pd_ua;
	int voltage_max_uv;
	int icl_ua;
	int fcc_ua;
	int last_soc;
	int last_chg_status;
	unsigned long last_batt_notify;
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

static bool pm8150b_otg_active(struct pm8150b_batt *b)
{
	unsigned int val = 0;

	if (regmap_read(b->regmap, SMB5_DCDC_CMD_OTG, &val))
		return false;
	return !!(val & SMB5_OTG_EN_BIT);
}

static bool pm8150b_wls_online(struct pm8150b_batt *b)
{
	return b->wpc_det_gpio && gpiod_get_value_cansleep(b->wpc_det_gpio) > 0;
}

static bool pm8150b_usbin_present(struct pm8150b_batt *b)
{
	unsigned int val = 0;

	if (regmap_read(b->regmap, SMB5_USBIN_INT_RT_STS, &val))
		return false;
	return !!(val & SMB5_USBIN_PLUGIN_RT_STS);
}

static bool pm8150b_usb_online(struct pm8150b_batt *b)
{
	return pm8150b_usbin_present(b) &&
	       !pm8150b_wls_online(b) &&
	       !pm8150b_otg_active(b);
}

static int pm8150b_batt_get_status(struct pm8150b_batt *b)
{
	unsigned int val = 0;

	if (!pm8150b_usbin_present(b) || pm8150b_otg_active(b))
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

static int pm8150b_read_soc(struct pm8150b_batt *b, int *soc_out)
{
	unsigned int u8val = 0;
	int ret, pct;

	ret = regmap_read(b->regmap, FG_BATT_SOC_MONOTONIC_SOC, &u8val);
	if (ret)
		return ret;
	pct = DIV_ROUND_CLOSEST(u8val * 100, 255);
	*soc_out = min(pct, 100);
	return 0;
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
		return pm8150b_read_soc(b, &val->intval);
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

static void pm8150b_query_tcpm(struct pm8150b_batt *b, bool *pd_active,
			       int *pd_uv, int *pd_ua)
{
	union power_supply_propval prop = {};
	int online = 0, usb_type = POWER_SUPPLY_USB_TYPE_UNKNOWN;

	*pd_active = false;
	*pd_uv = 0;
	*pd_ua = 0;

	if (!b->tcpm_psy)
		b->tcpm_psy = power_supply_get_by_name(TCPM_PSY_NAME);
	if (!b->tcpm_psy)
		return;

	if (!power_supply_get_property(b->tcpm_psy, POWER_SUPPLY_PROP_ONLINE, &prop))
		online = prop.intval;
	if (!online)
		return;

	if (!power_supply_get_property(b->tcpm_psy, POWER_SUPPLY_PROP_USB_TYPE, &prop))
		usb_type = prop.intval;
	if (!power_supply_get_property(b->tcpm_psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &prop))
		*pd_uv = prop.intval;
	if (!power_supply_get_property(b->tcpm_psy, POWER_SUPPLY_PROP_CURRENT_MAX, &prop))
		*pd_ua = prop.intval;

	if ((usb_type == POWER_SUPPLY_USB_TYPE_PD ||
	     usb_type == POWER_SUPPLY_USB_TYPE_PD_PPS ||
	     usb_type == POWER_SUPPLY_USB_TYPE_PD_SPR_AVS ||
	     usb_type == POWER_SUPPLY_USB_TYPE_PD_PPS_SPR_AVS) &&
	    *pd_ua > 0)
		*pd_active = true;
}

static void pm8150b_configure_charger(struct pm8150b_batt *b)
{
	enum power_supply_usb_type usb_type = POWER_SUPPLY_USB_TYPE_UNKNOWN;
	unsigned int apsd_res = 0, icl_sts = 0, aicl_sts = 0;
	unsigned int chgr_sts = 0, ppath_sts = 0;
	unsigned int opt1_val;
	int target_icl_ua, target_fcc_ua;
	bool wls_online = pm8150b_wls_online(b);
	bool pd_active = false;
	int pd_uv = 0, pd_ua = 0;

	if (!pm8150b_usbin_present(b) || pm8150b_otg_active(b)) {
		b->icl_ua = 0;
		b->fcc_ua = 0;
		b->voltage_max_uv = 5000000;
		return;
	}

	/* Ensure USBIN is unsuspended and charging is enabled in HW */
	regmap_update_bits(b->regmap, SMB5_USBIN_CMD_IL,
			   SMB5_USBIN_SUSPEND_BIT, 0);
	regmap_update_bits(b->regmap, SMB5_CHGR_CHARGING_ENABLE_CMD,
			   SMB5_CHARGING_ENABLE_CMD_BIT,
			   SMB5_CHARGING_ENABLE_CMD_BIT);

	/* Allow 5V to 12V adapters on USBIN */
	regmap_write(b->regmap, SMB5_USBIN_ADAPTER_ALLOW_CFG,
		     SMB5_ADAPTER_ALLOW_5V_TO_12V);

	if (wls_online) {
		target_icl_ua = 1500000;
		target_fcc_ua = 2000000;
		b->voltage_max_uv = 9000000;
		opt1_val = SMB5_BC1P2_SRC_DETECT_BIT;
	} else {
		pm8150b_query_tcpm(b, &pd_active, &pd_uv, &pd_ua);
		usb_type = pm8150b_get_usb_type(b);
		regmap_read(b->regmap, SMB5_USBIN_APSD_RESULT_STATUS, &apsd_res);

		if (pd_active) {
			target_icl_ua = clamp(pd_ua, 500000, 3000000);
			target_fcc_ua = 3000000;
			b->voltage_max_uv = pd_uv ?: 9000000;
			/* Disable HVDCP during USB PD while keeping BC1.2 detection */
			opt1_val = SMB5_BC1P2_SRC_DETECT_BIT;
		} else if (usb_type == POWER_SUPPLY_USB_TYPE_DCP ||
			   usb_type == POWER_SUPPLY_USB_TYPE_CDP) {
			target_icl_ua = 3000000; /* 3.0A max (AICL auto-scales to adapter) */
			target_fcc_ua = 3000000; /* 3.0A fast charge (safe for 4780mAh) */
			b->voltage_max_uv = 9000000;
			opt1_val = SMB5_HVDCP_EN_BIT |
				   SMB5_HVDCP_AUTONOMOUS_MODE_EN_BIT |
				   SMB5_BC1P2_SRC_DETECT_BIT;
		} else if (pd_ua >= 1500000) {
			/* Non-PD Type-C 1.5A / 3.0A wall adapter */
			target_icl_ua = clamp(pd_ua, 1500000, 3000000);
			target_fcc_ua = 3000000;
			b->voltage_max_uv = 5000000;
			opt1_val = SMB5_BC1P2_SRC_DETECT_BIT;
		} else {
			/* USB SDP (PC host): request 1.0A with AICL safe fallback */
			target_icl_ua = 1000000;
			target_fcc_ua = 1500000;
			b->voltage_max_uv = 5000000;
			opt1_val = SMB5_BC1P2_SRC_DETECT_BIT;
		}
	}

	regmap_update_bits(b->regmap, SMB5_USBIN_OPTIONS_1_CFG,
			   SMB5_HVDCP_EN_BIT |
			   SMB5_HVDCP_AUTONOMOUS_MODE_EN_BIT |
			   SMB5_BC1P2_SRC_DETECT_BIT,
			   opt1_val);

	/* Enable hardware AICL so input current never collapses weak adapters */
	regmap_update_bits(b->regmap, SMB5_USBIN_AICL_OPTIONS_CFG,
			   SMB5_USBIN_AICL_EN_BIT | SMB5_USBIN_AICL_RERUN_EN_BIT,
			   SMB5_USBIN_AICL_EN_BIT | SMB5_USBIN_AICL_RERUN_EN_BIT);

	/* Switch from USB51 (500mA) to High-Current mode and override APSD ICL */
	regmap_update_bits(b->regmap, SMB5_USBIN_ICL_OPTIONS,
			   SMB5_USB51_MODE_BIT | SMB5_USBIN_MODE_CHG_BIT,
			   SMB5_USBIN_MODE_CHG_BIT);
	regmap_update_bits(b->regmap, SMB5_USBIN_LOAD_CFG,
			   SMB5_ICL_OVERRIDE_AFTER_APSD_BIT,
			   SMB5_ICL_OVERRIDE_AFTER_APSD_BIT);
	regmap_write(b->regmap, SMB5_USBIN_CURRENT_LIMIT_CFG,
		     target_icl_ua / SMB5_STEP_UA);
	regmap_write(b->regmap, SMB5_CHGR_FAST_CHARGE_CURRENT_CFG,
		     target_fcc_ua / SMB5_STEP_UA);
	regmap_write(b->regmap, SMB5_USBIN_CMD_ICL_OVERRIDE,
		     SMB5_CMD_ICL_OVERRIDE_BIT);

	b->icl_ua = target_icl_ua;
	b->fcc_ua = target_fcc_ua;
	b->last_usb_type = usb_type;
	b->last_pd_active = pd_active;
	b->last_pd_uv = pd_uv;
	b->last_pd_ua = pd_ua;

	regmap_read(b->regmap, SMB5_DCDC_ICL_STATUS, &icl_sts);
	regmap_read(b->regmap, SMB5_DCDC_AICL_ICL_STATUS, &aicl_sts);
	regmap_read(b->regmap, SMB5_CHGR_BATTERY_CHARGER_STATUS_1, &chgr_sts);
	regmap_read(b->regmap, SMB5_DCDC_POWER_PATH_STATUS, &ppath_sts);
	dev_info(b->dev,
		 "SMB5 charge cfg: wls=%d usb_type=%d pd=%d(%dmV/%dmA) apsd=0x%02x target_icl=%dmA target_fcc=%dmA hw_icl=%dmA aicl=%dmA chgr=0x%02x ppath=0x%02x\n",
		 wls_online, usb_type, pd_active, pd_uv / 1000, pd_ua / 1000, apsd_res,
		 target_icl_ua / 1000, target_fcc_ua / 1000,
		 icl_sts * (SMB5_STEP_UA / 1000),
		 aicl_sts * (SMB5_STEP_UA / 1000),
		 chgr_sts, ppath_sts);
}

static int pm8150b_usb_get_prop(struct power_supply *psy,
				enum power_supply_property psp,
				union power_supply_propval *val)
{
	struct pm8150b_batt *b = power_supply_get_drvdata(psy);
	unsigned int icl_sts = 0;
	bool pd_active = false;
	int pd_uv = 0, pd_ua = 0;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = pm8150b_usb_online(b) ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_USB_TYPE:
		pm8150b_query_tcpm(b, &pd_active, &pd_uv, &pd_ua);
		if (pm8150b_usb_online(b) && pd_active)
			val->intval = POWER_SUPPLY_USB_TYPE_PD;
		else
			val->intval = pm8150b_get_usb_type(b);
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = b->voltage_max_uv ?: 9000000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = b->icl_ua ?: 3000000;
		return 0;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		if (!regmap_read(b->regmap, SMB5_DCDC_ICL_STATUS, &icl_sts))
			val->intval = icl_sts * SMB5_STEP_UA;
		else
			val->intval = b->icl_ua;
		return 0;
	default:
		return -EINVAL;
	}
}

static int pm8150b_wls_get_prop(struct power_supply *psy,
				enum power_supply_property psp,
				union power_supply_propval *val)
{
	struct pm8150b_batt *b = power_supply_get_drvdata(psy);
	bool online = pm8150b_wls_online(b);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = online ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = 9000000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = 1500000;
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

static enum power_supply_property pm8150b_wls_props[] = {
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
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
		     BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP) |
		     BIT(POWER_SUPPLY_USB_TYPE_PD) |
		     BIT(POWER_SUPPLY_USB_TYPE_PD_PPS),
	.properties = pm8150b_usb_props,
	.num_properties = ARRAY_SIZE(pm8150b_usb_props),
	.get_property = pm8150b_usb_get_prop,
};

static const struct power_supply_desc pm8150b_wls_desc = {
	.name = "wireless",
	.type = POWER_SUPPLY_TYPE_WIRELESS,
	.properties = pm8150b_wls_props,
	.num_properties = ARRAY_SIZE(pm8150b_wls_props),
	.get_property = pm8150b_wls_get_prop,
};

static void pm8150b_update_usb_wakeup(struct pm8150b_batt *b,
				      bool *usb_changed, bool *wls_changed)
{
	bool otg_active = pm8150b_otg_active(b);
	bool wls_online = pm8150b_wls_online(b);
	bool usbin = pm8150b_usbin_present(b);
	bool chg_online = usbin && !otg_active;
	bool prev_online = b->last_online;
	bool prev_wls_online = b->last_wls_online;
	bool path_changed = (otg_active != b->last_otg_active ||
			     wls_online != prev_wls_online);
	bool reconfigured = false;

	if (path_changed) {
		int dc_chg = (otg_active || wls_online) ? 1 : 0;
		int ncp_pass = (otg_active && wls_online) ? 1 : 0;

		if (b->ncp_en_gpio)
			gpiod_set_value_cansleep(b->ncp_en_gpio, 1);
		if (b->vbus_dis_gpio)
			gpiod_set_value_cansleep(b->vbus_dis_gpio, 0);
		if (b->dc_chg_gpio)
			gpiod_set_value_cansleep(b->dc_chg_gpio, dc_chg);
		if (b->ncp_pass_gpio)
			gpiod_set_value_cansleep(b->ncp_pass_gpio, ncp_pass);

		b->last_otg_active = otg_active;
		b->last_wls_online = wls_online;
		dev_info(b->dev,
			 "SMB5 path update: otg=%d wls=%d dc_chg=%d ncp_pass=%d\n",
			 otg_active, wls_online, dc_chg, ncp_pass);
	}

	if (chg_online) {
		enum power_supply_usb_type usb_type = pm8150b_get_usb_type(b);
		bool pd_active = false;
		int pd_uv = 0, pd_ua = 0;
		unsigned int icl_sts = 0;

		pm8150b_query_tcpm(b, &pd_active, &pd_uv, &pd_ua);
		regmap_read(b->regmap, SMB5_DCDC_ICL_STATUS, &icl_sts);

		if (!prev_online || path_changed ||
		    (!wls_online &&
		     (usb_type != b->last_usb_type ||
		      pd_active != b->last_pd_active ||
		      pd_uv != b->last_pd_uv ||
		      pd_ua != b->last_pd_ua)) ||
		    icl_sts == 0) {
			pm8150b_configure_charger(b);
			reconfigured = true;
		}
		b->last_online = true;
	} else if (prev_online) {
		b->last_online = false;
		b->last_usb_type = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		b->last_pd_active = false;
		b->last_pd_uv = 0;
		b->last_pd_ua = 0;
		b->icl_ua = 0;
		b->fcc_ua = 0;
		b->voltage_max_uv = 5000000;
	}

	if (chg_online && !b->usb_awake) {
		pm_stay_awake(b->dev);
		b->usb_awake = true;
	} else if (!chg_online && b->usb_awake) {
		pm_relax(b->dev);
		b->usb_awake = false;
	}

	if (wls_changed)
		*wls_changed = (wls_online != prev_wls_online);
	if (usb_changed)
		*usb_changed = path_changed || (chg_online != prev_online) || reconfigured;
}

static void pm8150b_poll_work(struct work_struct *work)
{
	struct pm8150b_batt *b = container_of(work, struct pm8150b_batt,
					      poll_work.work);
	bool usb_changed = false, wls_changed = false;
	int soc = b->last_soc;
	int status = pm8150b_batt_get_status(b);

	pm8150b_update_usb_wakeup(b, &usb_changed, &wls_changed);
	pm8150b_read_soc(b, &soc);

	if (usb_changed)
		power_supply_changed(b->usb_psy);
	if (wls_changed)
		power_supply_changed(b->wls_psy);
	if (usb_changed || wls_changed ||
	    soc != b->last_soc || status != b->last_chg_status ||
	    time_after_eq(jiffies, b->last_batt_notify + 60 * HZ)) {
		b->last_soc = soc;
		b->last_chg_status = status;
		b->last_batt_notify = jiffies;
		power_supply_changed(b->batt_psy);
	}
	schedule_delayed_work(&b->poll_work, msecs_to_jiffies(SMB5_POLL_MS));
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
	b->voltage_max_uv = 5000000;
	b->last_soc = -1;
	b->last_chg_status = -1;
	b->last_batt_notify = jiffies;
	b->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!b->regmap)
		return dev_err_probe(&pdev->dev, -ENODEV, "no parent SPMI regmap\n");

	b->ncp_en_gpio = devm_gpiod_get_optional(&pdev->dev, "ncp-enable",
						 GPIOD_OUT_HIGH);
	if (IS_ERR(b->ncp_en_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->ncp_en_gpio),
				     "failed to get ncp-enable gpio\n");

	b->ncp_pass_gpio = devm_gpiod_get_optional(&pdev->dev, "ncp-pass-enable",
						   GPIOD_OUT_LOW);
	if (IS_ERR(b->ncp_pass_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->ncp_pass_gpio),
				     "failed to get ncp-pass-enable gpio\n");

	b->dc_chg_gpio = devm_gpiod_get_optional(&pdev->dev, "dc-chg-enable",
						 GPIOD_OUT_LOW);
	if (IS_ERR(b->dc_chg_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->dc_chg_gpio),
				     "failed to get dc-chg-enable gpio\n");

	b->vbus_dis_gpio = devm_gpiod_get_optional(&pdev->dev, "vbus-disable",
						   GPIOD_OUT_LOW);
	if (IS_ERR(b->vbus_dis_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->vbus_dis_gpio),
				     "failed to get vbus-disable gpio\n");

	b->wpc_det_gpio = devm_gpiod_get_optional(&pdev->dev, "wpc-det",
						  GPIOD_IN);
	if (IS_ERR(b->wpc_det_gpio))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->wpc_det_gpio),
				     "failed to get wpc-det gpio\n");

	/* Disable SMB5 watchdog, unsuspend float chargers, enable charging, set OTG 1.5A */
	regmap_write(b->regmap, SMB5_MISC_SNARL_BARK_BITE_WD_CFG, 0);
	regmap_update_bits(b->regmap, SMB5_MISC_WD_CFG,
			   SMB5_WD_CFG_DISABLE_MASK, 0);
	regmap_update_bits(b->regmap, SMB5_USBIN_OPTIONS_2_CFG,
			   SMB5_FLOAT_DIS_CHGING_BIT | SMB5_SUSPEND_FLOAT_BIT, 0);
	regmap_update_bits(b->regmap, SMB5_CHGR_CHARGING_ENABLE_CMD,
			   SMB5_CHARGING_ENABLE_CMD_BIT,
			   SMB5_CHARGING_ENABLE_CMD_BIT);
	regmap_update_bits(b->regmap, SMB5_DCDC_OTG_CURRENT_LIMIT_CFG,
			   0x07, SMB5_DCDC_OTG_1500MA);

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

	b->wls_psy = devm_power_supply_register(&pdev->dev, &pm8150b_wls_desc,
						&psy_cfg);
	if (IS_ERR(b->wls_psy))
		return dev_err_probe(&pdev->dev, PTR_ERR(b->wls_psy),
				     "failed to register wireless psy\n");

	regmap_read(b->regmap, FG_BATT_SOC_MONOTONIC_SOC, &soc);
	pm8150b_read_u16(b->regmap, FG_BATT_INFO_VBATT_LSB, &vbatt);
	dev_info(&pdev->dev, "PM8150B battery online: soc=%u%% vbatt=%llu mV usb=%d wls=%d\n",
		 DIV_ROUND_CLOSEST(soc * 100, 255),
		 ((u64)vbatt * 122070ULL) / 1000000ULL,
		 pm8150b_usb_online(b), pm8150b_wls_online(b));

	device_init_wakeup(&pdev->dev, true);
	pm8150b_update_usb_wakeup(b, NULL, NULL);
	pm8150b_read_soc(b, &b->last_soc);
	b->last_chg_status = pm8150b_batt_get_status(b);

	INIT_DELAYED_WORK(&b->poll_work, pm8150b_poll_work);
	schedule_delayed_work(&b->poll_work, msecs_to_jiffies(SMB5_POLL_MS));
	return 0;
}

static void pm8150b_batt_remove(struct platform_device *pdev)
{
	struct pm8150b_batt *b = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&b->poll_work);
	if (b->tcpm_psy) {
		power_supply_put(b->tcpm_psy);
		b->tcpm_psy = NULL;
	}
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
