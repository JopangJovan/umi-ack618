// SPDX-License-Identifier: GPL-2.0-only
/*
 * Awinic AW8697 Linear Resonant Actuator (LRA) Haptic Driver for Xiaomi Mi 10 (umi)
 * Exposes awinic_haptic sysfs interface on the I2C device (for oplus_vibrator_aidl_port
 * and Android Vibrator HAL) plus Linux input FF_RUMBLE support.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/hrtimer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define AW8697_REG_ID           0x00
#define AW8697_CHIPID           0x97
#define AW8697_REG_SYSST        0x01
#define AW8697_REG_SYSINT       0x02
#define AW8697_REG_SYSCTRL      0x04
#define AW8697_REG_GO           0x05
#define AW8697_REG_WAVSEQ1      0x07
#define AW8697_REG_WAVLOOP1     0x0f
#define AW8697_REG_DATDBG       0x06
#define AW8697_REG_DBGCTRL      0x20
#define AW8697_REG_CONT_CTRL    0x48
#define AW8697_REG_F_PRE_H      0x49
#define AW8697_REG_F_PRE_L      0x4a
#define AW8697_REG_TD_H         0x4b
#define AW8697_REG_TD_L         0x4c
#define AW8697_REG_TSET         0x4d
#define AW8697_REG_DRV_LVL      0x51
#define AW8697_REG_DRV_LVL_OV   0x52
#define AW8697_REG_NUM_F0_1     0x53
#define AW8697_REG_NUM_F0_2     0x54
#define AW8697_REG_NUM_F0_3     0x55
#define AW8697_REG_DETCTRL      0x5f
#define AW8697_REG_RLDET        0x60
#define AW8697_REG_OSDET        0x61
#define AW8697_REG_VBATDET      0x62
#define AW8697_REG_BSTDBG1      0x68
#define AW8697_REG_BSTCFG       0x6e
#define AW8697_REG_ANADBG       0x6f
#define AW8697_REG_ANACTRL      0x70
#define AW8697_REG_DATCTRL      0x72
#define AW8697_REG_PWMPRC       0x73
#define AW8697_REG_PWMDBG       0x74
#define AW8697_REG_DBGSTAT      0x75
#define AW8697_REG_BST_AUTO     0x76
#define AW8697_REG_CONT_DRV     0x51

#define AW8697_SYSCTRL_STANDBY_MASK   BIT(5)
#define AW8697_SYSCTRL_PLAY_MODE_MASK (BIT(2) | BIT(3))
#define AW8697_SYSCTRL_PLAY_MODE_RAM  (0 << 2)
#define AW8697_SYSCTRL_PLAY_MODE_RTP  (1 << 2)
#define AW8697_SYSCTRL_PLAY_MODE_CONT (2 << 2)
#define AW8697_SYSCTRL_BST_MODE_MASK  BIT(4)
#define AW8697_SYSCTRL_WORK_MODE_MASK BIT(6)

struct aw8697_haptic {
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *reset_gpio;
	struct input_dev *input_dev;
	struct mutex lock;
	struct hrtimer timer;
	struct work_struct stop_work;
	struct work_struct play_work;

	u32 duration;
	u32 gain;
	u32 vmax;
	u32 index;
	u32 f0;
	u32 ram_vbat_comp;
	bool active;
};

static const struct regmap_config aw8697_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x7f,
};

static void aw8697_hw_stop(struct aw8697_haptic *h)
{
	regmap_write(h->regmap, AW8697_REG_GO, 0x00);
	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_STANDBY_MASK,
			   AW8697_SYSCTRL_STANDBY_MASK);
	h->active = false;
}

static void aw8697_hw_play_cont(struct aw8697_haptic *h, u32 duration_ms)
{
	u32 drv_lvl;

	if (duration_ms == 0) {
		aw8697_hw_stop(h);
		return;
	}
	if (duration_ms > 5000)
		duration_ms = 5000;

	/* Map gain (0x00..0x80) to CONT_DRV_LVL (0x10..0x7f) */
	drv_lvl = (h->gain * 0x7f) / 0x80;
	if (drv_lvl < 0x10)
		drv_lvl = 0x10;
	if (drv_lvl > 0x7f)
		drv_lvl = 0x7f;

	/* Wake from standby, select LRA (WORK_MODE=0), CONT mode, boost enabled */
	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_WORK_MODE_MASK |
			   AW8697_SYSCTRL_STANDBY_MASK |
			   AW8697_SYSCTRL_PLAY_MODE_MASK |
			   AW8697_SYSCTRL_BST_MODE_MASK,
			   AW8697_SYSCTRL_PLAY_MODE_CONT |
			   AW8697_SYSCTRL_BST_MODE_MASK);

	/* 170 Hz LRA preset from umi stock DT (vib_f0_pre = 0x06a4) */
	regmap_write(h->regmap, AW8697_REG_BSTCFG, 0x1f);
	regmap_write(h->regmap, AW8697_REG_F_PRE_H, 0x06);
	regmap_write(h->regmap, AW8697_REG_F_PRE_L, 0xa4);
	regmap_write(h->regmap, AW8697_REG_TD_H, 0x00);
	regmap_write(h->regmap, AW8697_REG_TD_L, 0xf0);
	regmap_write(h->regmap, AW8697_REG_TSET, 0x12);
	regmap_write(h->regmap, AW8697_REG_CONT_CTRL, 0x4c);
	regmap_write(h->regmap, AW8697_REG_DRV_LVL, drv_lvl);
	regmap_write(h->regmap, AW8697_REG_DRV_LVL_OV, 0x7f);
	regmap_write(h->regmap, AW8697_REG_GO, 0x01);

	h->active = true;
	hrtimer_start(&h->timer, ms_to_ktime(duration_ms), HRTIMER_MODE_REL);
}

static enum hrtimer_restart aw8697_timer_cb(struct hrtimer *timer)
{
	struct aw8697_haptic *h = container_of(timer, struct aw8697_haptic, timer);

	schedule_work(&h->stop_work);
	return HRTIMER_NORESTART;
}

static void aw8697_stop_work_fn(struct work_struct *work)
{
	struct aw8697_haptic *h = container_of(work, struct aw8697_haptic, stop_work);

	mutex_lock(&h->lock);
	aw8697_hw_stop(h);
	mutex_unlock(&h->lock);
}

static void aw8697_play_work_fn(struct work_struct *work)
{
	struct aw8697_haptic *h = container_of(work, struct aw8697_haptic, play_work);

	mutex_lock(&h->lock);
	if (h->duration > 0)
		aw8697_hw_play_cont(h, h->duration);
	else
		aw8697_hw_stop(h);
	mutex_unlock(&h->lock);
}

static int aw8697_ff_play(struct input_dev *dev, void *data, struct ff_effect *effect)
{
	struct aw8697_haptic *h = input_get_drvdata(dev);
	u32 mag = 0;

	switch (effect->type) {
	case FF_RUMBLE:
		mag = effect->u.rumble.strong_magnitude ?: effect->u.rumble.weak_magnitude;
		break;
	case FF_PERIODIC:
		mag = abs(effect->u.periodic.magnitude) * 2;
		break;
	case FF_CONSTANT:
		mag = abs(effect->u.constant.level) * 2;
		break;
	default:
		break;
	}

	if (mag > 0xffff)
		mag = 0xffff;

	if (mag) {
		h->gain = (mag * 0x80) / 0xffff;
		if (h->gain < 0x20)
			h->gain = 0x20;
		h->duration = effect->replay.length ? effect->replay.length : 30;
	} else {
		h->duration = 0;
	}
	schedule_work(&h->play_work);
	return 0;
}

/* --- awinic_haptic sysfs attributes --- */
static ssize_t activate_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", h->active ? 1 : 0);
}

static ssize_t activate_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;

	mutex_lock(&h->lock);
	hrtimer_cancel(&h->timer);
	if (val)
		aw8697_hw_play_cont(h, h->duration ? h->duration : 30);
	else
		aw8697_hw_stop(h);
	mutex_unlock(&h->lock);
	return count;
}
static DEVICE_ATTR(activate, 0664, activate_show, activate_store);

static ssize_t duration_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->duration);
}

static ssize_t duration_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->duration = val;
	return count;
}
static DEVICE_ATTR(duration, 0664, duration_show, duration_store);

static ssize_t gain_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "0x%02x\n", h->gain);
}

static ssize_t gain_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	if (val > 0x80)
		val = 0x80;
	h->gain = val;
	return count;
}
static DEVICE_ATTR(gain, 0664, gain_show, gain_store);

static ssize_t vmax_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "0x%02x\n", h->vmax);
}

static ssize_t vmax_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->vmax = val;
	return count;
}
static DEVICE_ATTR(vmax, 0664, vmax_show, vmax_store);

static ssize_t state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", h->active ? 1 : 0);
}

static ssize_t state_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	return activate_store(dev, attr, buf, count);
}
static DEVICE_ATTR(state, 0664, state_show, state_store);

static ssize_t index_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->index);
}

static ssize_t index_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->index = val;
	return count;
}
static DEVICE_ATTR(index, 0664, index_show, index_store);

static ssize_t ram_vbat_comp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "ram_vbat_comp=%u\n", h->ram_vbat_comp);
}

static ssize_t ram_vbat_comp_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->ram_vbat_comp = val ? 1 : 0;
	return count;
}
static DEVICE_ATTR(ram_vbat_comp, 0664, ram_vbat_comp_show, ram_vbat_comp_store);

static ssize_t seq_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "seq1: 0x01\n");
}
static ssize_t seq_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	return count;
}
static DEVICE_ATTR(seq, 0664, seq_show, seq_store);

static ssize_t loop_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "seq1_loop: 0x00\n");
}
static ssize_t loop_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	return count;
}
static DEVICE_ATTR(loop, 0664, loop_show, loop_store);

static ssize_t rtp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static ssize_t rtp_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	return activate_store(dev, attr, "1", count);
}
static DEVICE_ATTR(rtp, 0664, rtp_show, rtp_store);

static ssize_t f0_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->f0);
}
static DEVICE_ATTR_RO(f0);

static struct attribute *aw8697_attrs[] = {
	&dev_attr_activate.attr,
	&dev_attr_duration.attr,
	&dev_attr_gain.attr,
	&dev_attr_vmax.attr,
	&dev_attr_state.attr,
	&dev_attr_index.attr,
	&dev_attr_ram_vbat_comp.attr,
	&dev_attr_seq.attr,
	&dev_attr_loop.attr,
	&dev_attr_rtp.attr,
	&dev_attr_f0.attr,
	NULL,
};

static const struct attribute_group aw8697_attr_group = {
	.attrs = aw8697_attrs,
};

static int aw8697_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct aw8697_haptic *h;
	unsigned int chip_id = 0;
	int ret;

	h = devm_kzalloc(dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;

	h->client = client;
	h->gain = 0x80;
	h->vmax = 0x1f;
	h->duration = 30;
	h->f0 = 1700;
	mutex_init(&h->lock);
	hrtimer_setup(&h->timer, aw8697_timer_cb, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	INIT_WORK(&h->stop_work, aw8697_stop_work_fn);
	INIT_WORK(&h->play_work, aw8697_play_work_fn);

	h->regmap = devm_regmap_init_i2c(client, &aw8697_regmap_config);
	if (IS_ERR(h->regmap))
		return dev_err_probe(dev, PTR_ERR(h->regmap), "regmap init failed\n");

	h->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(h->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(h->reset_gpio), "reset gpio failed\n");

	if (h->reset_gpio) {
		gpiod_set_value_cansleep(h->reset_gpio, 0);
		usleep_range(1000, 2000);
		gpiod_set_value_cansleep(h->reset_gpio, 1);
		usleep_range(3500, 4500);
	}

	ret = regmap_read(h->regmap, AW8697_REG_ID, &chip_id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read AW8697 chip ID\n");

	dev_info(dev, "AW8697 haptic chip ID: 0x%02x\n", chip_id);

	/* Put into standby initially */
	aw8697_hw_stop(h);

	i2c_set_clientdata(client, h);

	ret = devm_device_add_group(dev, &aw8697_attr_group);
	if (ret)
		return dev_err_probe(dev, ret, "failed to create sysfs group\n");

	h->input_dev = devm_input_allocate_device(dev);
	if (!h->input_dev)
		return -ENOMEM;

	h->input_dev->name = "aw8697_haptic";
	h->input_dev->id.bustype = BUS_I2C;
	input_set_drvdata(h->input_dev, h);
	input_set_capability(h->input_dev, EV_FF, FF_RUMBLE);
	input_set_capability(h->input_dev, EV_FF, FF_PERIODIC);
	input_set_capability(h->input_dev, EV_FF, FF_CONSTANT);
	input_set_capability(h->input_dev, EV_FF, FF_SINE);
	input_set_capability(h->input_dev, EV_FF, FF_CUSTOM);

	ret = input_ff_create_memless(h->input_dev, NULL, aw8697_ff_play);
	if (ret)
		return dev_err_probe(dev, ret, "failed to create ff device\n");

	ret = input_register_device(h->input_dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register input device\n");

	dev_info(dev, "AW8697 haptic registered (sysfs + input FF)\n");
	return 0;
}

static void aw8697_remove(struct i2c_client *client)
{
	struct aw8697_haptic *h = i2c_get_clientdata(client);

	hrtimer_cancel(&h->timer);
	cancel_work_sync(&h->play_work);
	cancel_work_sync(&h->stop_work);
	aw8697_hw_stop(h);
}

static const struct of_device_id aw8697_of_match[] = {
	{ .compatible = "awinic,awinic_haptic" },
	{ .compatible = "awinic,aw8697_haptic" },
	{ .compatible = "awinic,aw8697" },
	{ }
};
MODULE_DEVICE_TABLE(of, aw8697_of_match);

static const struct i2c_device_id aw8697_id[] = {
	{ "awinic_haptic", 0 },
	{ "aw8697_haptic", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, aw8697_id);

static struct i2c_driver aw8697_driver = {
	.driver = {
		.name = "awinic_haptic",
		.of_match_table = aw8697_of_match,
	},
	.probe = aw8697_probe,
	.remove = aw8697_remove,
	.id_table = aw8697_id,
};
module_i2c_driver(aw8697_driver);

MODULE_DESCRIPTION("Awinic AW8697 Haptic Driver for Xiaomi Mi 10 (umi)");
MODULE_LICENSE("GPL");
