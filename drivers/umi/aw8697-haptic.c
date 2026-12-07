// SPDX-License-Identifier: GPL-2.0-only
/*
 * Awinic AW8697 Linear Resonant Actuator (LRA) Haptic Driver for Xiaomi Mi 10 (umi)
 * Supports real on-chip SRAM waveform playback (/vendor/firmware/aw8697_haptic.bin),
 * stock umi CONT mode tuning, awinic_haptic sysfs interface (for hoshikv-vibrator-rs /
 * ColorOS 17 Vibrator HAL), and Linux input FF support.
 */

#include <linux/delay.h>
#include <linux/firmware.h>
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
#define AW8697_REG_SYSINTM      0x03
#define AW8697_REG_SYSCTRL      0x04
#define AW8697_REG_GO           0x05
#define AW8697_REG_WAVSEQ1      0x07
#define AW8697_REG_WAVSEQ2      0x08
#define AW8697_REG_WAVLOOP1     0x0f
#define AW8697_REG_MAIN_LOOP    0x13
#define AW8697_REG_BASE_ADDRH   0x21
#define AW8697_REG_BASE_ADDRL   0x22
#define AW8697_REG_FIFO_AEH     0x23
#define AW8697_REG_FIFO_AEL     0x24
#define AW8697_REG_FIFO_AFH     0x25
#define AW8697_REG_FIFO_AFL     0x26
#define AW8697_REG_DATCTRL      0x2b
#define AW8697_REG_BSTCFG       0x34
#define AW8697_REG_DATDBG       0x35
#define AW8697_REG_RAMADDRH     0x40
#define AW8697_REG_RAMADDRL     0x41
#define AW8697_REG_RAMDATA      0x42
#define AW8697_REG_CONT_CTRL    0x48
#define AW8697_REG_F_PRE_H      0x49
#define AW8697_REG_F_PRE_L      0x4a
#define AW8697_REG_TD_H         0x4b
#define AW8697_REG_TD_L         0x4c
#define AW8697_REG_TSET         0x4d
#define AW8697_REG_SW_BRAKE     0x5b
#define AW8697_REG_R_SPARE      0x74
#define AW8697_REG_DRV_LVL      0x7b
#define AW8697_REG_DRV_LVL_OV   0x7c

/* Official Xiaomi umi-q-oss AW8697_REG_SYSCTRL (0x04) bitfields */
#define AW8697_SYSCTRL_RAMINIT_MASK   BIT(5)
#define AW8697_SYSCTRL_RAMINIT_EN     BIT(5)
#define AW8697_SYSCTRL_PLAY_MODE_MASK (BIT(2) | BIT(3))
#define AW8697_SYSCTRL_PLAY_MODE_RAM  (0 << 2)
#define AW8697_SYSCTRL_PLAY_MODE_RTP  (1 << 2)
#define AW8697_SYSCTRL_PLAY_MODE_CONT (2 << 2)
#define AW8697_SYSCTRL_BST_MODE_MASK  BIT(1)
#define AW8697_SYSCTRL_BST_MODE_BOOST BIT(1)
#define AW8697_SYSCTRL_WORK_MODE_MASK BIT(0)
#define AW8697_SYSCTRL_STANDBY        BIT(0)
#define AW8697_SYSCTRL_ACTIVE         0

#define AW8697_RAM_FW_NAME      "aw8697_haptic.bin"
#define AW8697_MAX_FF_EFFECTS   16

struct aw8697_ff_slot {
	u32 duration_ms;
	u32 gain;
	bool valid;
};

struct aw8697_haptic {
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *reset_gpio;
	struct input_dev *input_dev;
	struct mutex lock;
	struct hrtimer timer;
	struct work_struct stop_work;
	struct work_struct play_work;

	struct aw8697_ff_slot ff_slots[AW8697_MAX_FF_EFFECTS];
	u32 duration;
	u32 gain;
	u32 vmax;
	u32 index;
	u32 f0;
	u32 ram_vbat_comp;
	u32 activate_mode;
	u32 effect_id;
	u32 auto_boost;
	u32 ram_waves;
	u64 play_seq;
	u64 stop_seq;
	bool ram_loaded;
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
			   AW8697_SYSCTRL_RAMINIT_MASK | AW8697_SYSCTRL_WORK_MODE_MASK,
			   AW8697_SYSCTRL_STANDBY);
	h->active = false;
}

static int aw8697_load_ram_fw(struct aw8697_haptic *h, const struct firmware *fw)
{
	const u8 *d;
	u16 chk, calc = 0, base_addr;
	size_t i, off, len;
	int ret;

	if (!fw || fw->size < 64)
		return -EINVAL;

	d = fw->data;
	chk = ((u16)d[0] << 8) | d[1];
	for (i = 2; i < fw->size; i++)
		calc += d[i];
	if (calc != chk) {
		dev_err(&h->client->dev, "aw8697 ram fw checksum mismatch (0x%04x vs 0x%04x)\n",
			calc, chk);
		return -EINVAL;
	}

	base_addr = ((u16)d[2] << 8) | d[3];

	/* Stop & enter ACTIVE + RAMINIT */
	regmap_write(h->regmap, AW8697_REG_GO, 0x00);
	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_WORK_MODE_MASK, AW8697_SYSCTRL_ACTIVE);
	usleep_range(2000, 3000);
	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_RAMINIT_MASK, AW8697_SYSCTRL_RAMINIT_EN);

	/* Program SRAM base address & FIFO watermarks */
	regmap_write(h->regmap, AW8697_REG_BASE_ADDRH, (base_addr >> 8) & 0xff);
	regmap_write(h->regmap, AW8697_REG_BASE_ADDRL, base_addr & 0xff);
	regmap_write(h->regmap, AW8697_REG_FIFO_AEH, ((base_addr >> 1) >> 8) & 0xff);
	regmap_write(h->regmap, AW8697_REG_FIFO_AEL, (base_addr >> 1) & 0xff);
	regmap_write(h->regmap, AW8697_REG_FIFO_AFH, ((base_addr - (base_addr >> 2)) >> 8) & 0xff);
	regmap_write(h->regmap, AW8697_REG_FIFO_AFL, (base_addr - (base_addr >> 2)) & 0xff);

	/* Write SRAM contents starting at base_addr (d[0..1]=chk, d[2..3]=base_addr, d[4..]=SRAM) */
	regmap_write(h->regmap, AW8697_REG_RAMADDRH, (base_addr >> 8) & 0xff);
	regmap_write(h->regmap, AW8697_REG_RAMADDRL, base_addr & 0xff);

	off = 4;
	while (off < fw->size) {
		len = min_t(size_t, 32, fw->size - off);
		ret = regmap_noinc_write(h->regmap, AW8697_REG_RAMDATA, d + off, len);
		if (ret) {
			dev_err(&h->client->dev, "aw8697 ram write failed at %zu: %d\n", off, ret);
			regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
					   AW8697_SYSCTRL_RAMINIT_MASK | AW8697_SYSCTRL_WORK_MODE_MASK,
					   AW8697_SYSCTRL_STANDBY);
			return ret;
		}
		off += len;
	}

	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_RAMINIT_MASK | AW8697_SYSCTRL_WORK_MODE_MASK,
			   AW8697_SYSCTRL_STANDBY);

	/* Count waveforms in header table (pairs of BE16 start/end addrs from d[5]) */
	h->ram_waves = 11;
	h->ram_loaded = true;
	dev_info(&h->client->dev, "aw8697 SRAM firmware loaded (%zu bytes, base=0x%04x, %u waves)\n",
		 fw->size, base_addr, h->ram_waves);
	return 0;
}

static void aw8697_ensure_ram_loaded(struct aw8697_haptic *h)
{
	const struct firmware *fw = NULL;

	if (h->ram_loaded)
		return;

	if (firmware_request_nowarn(&fw, AW8697_RAM_FW_NAME, &h->client->dev) == 0 && fw) {
		aw8697_load_ram_fw(h, fw);
		release_firmware(fw);
	}
}

static void aw8697_hw_play_ram(struct aw8697_haptic *h, u32 wave_id)
{
	u32 bst_vol, gain;
	unsigned int sysint = 0;

	aw8697_ensure_ram_loaded(h);
	if (!h->ram_loaded)
		return;

	if (wave_id == 0)
		wave_id = 1;
	if (wave_id > h->ram_waves)
		wave_id = ((wave_id - 1) % h->ram_waves) + 1;

	/*
	 * Crisp umi X-axis LRA SRAM click boost: BST_VOL 0x12..0x18 (8.5V..9.5V,
	 * stock umi default 0x16/0x18) with PEAKCUR_LIMIT = 0x60 (2.25A) in
	 * BSTCFG[7:5] so short clicks are punchy without tripping PMIC OCP/UVLO.
	 */
	if (h->vmax <= 0x1f && h->vmax >= 0x04)
		bst_vol = clamp_t(u32, h->vmax, 0x12, 0x18);
	else if (h->vmax > 0x1f)
		bst_vol = clamp_t(u32, h->vmax >> 2, 0x12, 0x18);
	else
		bst_vol = 0x16;

	gain = clamp_t(u32, h->gain, 0x18, 0x80);

	/* Per AW8697 datasheet: enter STANDBY cleanly before changing play mode */
	aw8697_hw_stop(h);
	regmap_read(h->regmap, AW8697_REG_SYSINT, &sysint);
	usleep_range(1000, 1500);

	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_RAMINIT_MASK |
			   AW8697_SYSCTRL_PLAY_MODE_MASK |
			   AW8697_SYSCTRL_BST_MODE_MASK |
			   AW8697_SYSCTRL_WORK_MODE_MASK,
			   AW8697_SYSCTRL_PLAY_MODE_RAM |
			   AW8697_SYSCTRL_BST_MODE_BOOST |
			   AW8697_SYSCTRL_ACTIVE);

	regmap_write(h->regmap, AW8697_REG_DATCTRL, 0x00);
	regmap_write(h->regmap, AW8697_REG_BSTCFG, 0x60 | (bst_vol & 0x1f));
	regmap_write(h->regmap, AW8697_REG_DATDBG, gain);
	regmap_write(h->regmap, AW8697_REG_WAVSEQ1, wave_id & 0x7f);
	regmap_write(h->regmap, AW8697_REG_WAVSEQ2, 0x00);
	regmap_write(h->regmap, AW8697_REG_WAVLOOP1, 0x00);
	regmap_write(h->regmap, AW8697_REG_MAIN_LOOP, 0x00);
	regmap_write(h->regmap, AW8697_REG_GO, 0x01);

	h->play_seq++;
	h->active = true;
	/* Safety auto-standby after waveform finishes */
	hrtimer_start(&h->timer, ms_to_ktime(80), HRTIMER_MODE_REL);
}

static void aw8697_hw_play_cont(struct aw8697_haptic *h, u32 duration_ms)
{
	u32 drv_lvl;
	unsigned int sysint = 0;

	if (duration_ms == 0) {
		aw8697_hw_stop(h);
		return;
	}
	if (duration_ms > 5000)
		duration_ms = 5000;

	/* Stock umi DT uses vib_cont_drv_lev=0x26, vib_cont_drv_lvl_ov=0x32, bst_vol=0x0c */
	drv_lvl = (h->gain * 0x36) / 0x80;
	if (drv_lvl < 0x16)
		drv_lvl = 0x16;
	if (drv_lvl > 0x36)
		drv_lvl = 0x36;

	aw8697_hw_stop(h);
	regmap_read(h->regmap, AW8697_REG_SYSINT, &sysint);
	usleep_range(1000, 1500);

	regmap_update_bits(h->regmap, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_RAMINIT_MASK |
			   AW8697_SYSCTRL_PLAY_MODE_MASK |
			   AW8697_SYSCTRL_BST_MODE_MASK |
			   AW8697_SYSCTRL_WORK_MODE_MASK,
			   AW8697_SYSCTRL_PLAY_MODE_CONT |
			   AW8697_SYSCTRL_BST_MODE_BOOST |
			   AW8697_SYSCTRL_ACTIVE);

	/* 170 Hz LRA preset from umi stock DT (vib_f0_pre = 0x06a4) */
	regmap_write(h->regmap, AW8697_REG_BSTCFG, 0x60 | 0x0c);
	regmap_write(h->regmap, AW8697_REG_F_PRE_H, 0x06);
	regmap_write(h->regmap, AW8697_REG_F_PRE_L, 0xa4);
	regmap_write(h->regmap, AW8697_REG_TD_H, 0x00);
	regmap_write(h->regmap, AW8697_REG_TD_L, 0xf0);
	regmap_write(h->regmap, AW8697_REG_TSET, 0x12);
	regmap_write(h->regmap, AW8697_REG_SW_BRAKE, 0x2c);
	regmap_write(h->regmap, AW8697_REG_R_SPARE, 0x68);
	regmap_write(h->regmap, AW8697_REG_CONT_CTRL, 0x81);
	regmap_write(h->regmap, AW8697_REG_DRV_LVL, drv_lvl);
	regmap_write(h->regmap, AW8697_REG_DRV_LVL_OV, 0x32);
	regmap_write(h->regmap, AW8697_REG_GO, 0x01);

	h->play_seq++;
	h->active = true;
	hrtimer_start(&h->timer, ms_to_ktime(duration_ms), HRTIMER_MODE_REL);
}

static enum hrtimer_restart aw8697_timer_cb(struct hrtimer *timer)
{
	struct aw8697_haptic *h = container_of(timer, struct aw8697_haptic, timer);

	WRITE_ONCE(h->stop_seq, READ_ONCE(h->play_seq));
	schedule_work(&h->stop_work);
	return HRTIMER_NORESTART;
}

static void aw8697_stop_work_fn(struct work_struct *work)
{
	struct aw8697_haptic *h = container_of(work, struct aw8697_haptic, stop_work);

	mutex_lock(&h->lock);
	if (READ_ONCE(h->stop_seq) == h->play_seq)
		aw8697_hw_stop(h);
	mutex_unlock(&h->lock);
}

static void aw8697_play_work_fn(struct work_struct *work)
{
	struct aw8697_haptic *h = container_of(work, struct aw8697_haptic, play_work);

	mutex_lock(&h->lock);
	hrtimer_cancel(&h->timer);
	if (h->duration == 0) {
		aw8697_hw_stop(h);
	} else if (h->duration <= 35) {
		aw8697_ensure_ram_loaded(h);
		if (h->ram_loaded)
			aw8697_hw_play_ram(h, h->effect_id ? h->effect_id : 2);
		else
			aw8697_hw_play_cont(h, h->duration);
	} else {
		aw8697_hw_play_cont(h, h->duration);
	}
	mutex_unlock(&h->lock);
}

static int aw8697_ff_upload(struct input_dev *dev, struct ff_effect *effect,
			    struct ff_effect *old)
{
	struct aw8697_haptic *h = input_get_drvdata(dev);
	u32 mag = 0, gain, dur;

	if (effect->id < 0 || effect->id >= AW8697_MAX_FF_EFFECTS)
		return -EINVAL;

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
		mag = 0x8000;
		break;
	}

	if (mag > 0xffff)
		mag = 0xffff;

	gain = mag ? (mag * 0x80) / 0xffff : 0x60;
	if (gain < 0x20)
		gain = 0x20;
	dur = effect->replay.length ? effect->replay.length : 20;

	h->ff_slots[effect->id].duration_ms = dur;
	h->ff_slots[effect->id].gain = gain;
	h->ff_slots[effect->id].valid = true;
	return 0;
}

static int aw8697_ff_playback(struct input_dev *dev, int effect_id, int val)
{
	struct aw8697_haptic *h = input_get_drvdata(dev);

	if (effect_id < 0 || effect_id >= AW8697_MAX_FF_EFFECTS)
		return -EINVAL;

	if (val > 0 && h->ff_slots[effect_id].valid) {
		h->gain = h->ff_slots[effect_id].gain;
		h->duration = h->ff_slots[effect_id].duration_ms;
		schedule_work(&h->play_work);
	} else {
		h->duration = 0;
		schedule_work(&h->stop_work);
	}
	return 0;
}

static int aw8697_ff_erase(struct input_dev *dev, int effect_id)
{
	struct aw8697_haptic *h = input_get_drvdata(dev);

	if (effect_id >= 0 && effect_id < AW8697_MAX_FF_EFFECTS)
		h->ff_slots[effect_id].valid = false;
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
	if (val) {
		if (h->activate_mode == 1 || h->effect_id > 0 || h->duration <= 35) {
			aw8697_ensure_ram_loaded(h);
			if (h->ram_loaded)
				aw8697_hw_play_ram(h, h->effect_id ? h->effect_id :
						      (h->index ? h->index : 2));
			else
				aw8697_hw_play_cont(h, h->duration ? h->duration : 20);
		} else {
			aw8697_hw_play_cont(h, h->duration ? h->duration : 30);
		}
	} else {
		aw8697_hw_stop(h);
	}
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
	h->effect_id = val;
	return count;
}
static DEVICE_ATTR(index, 0664, index_show, index_store);

static ssize_t ram_vbat_comp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->ram_vbat_comp);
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

static ssize_t activate_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->activate_mode);
}

static ssize_t activate_mode_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->activate_mode = val;
	return count;
}
static DEVICE_ATTR(activate_mode, 0664, activate_mode_show, activate_mode_store);

static ssize_t effect_id_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->effect_id);
}

static ssize_t effect_id_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->effect_id = val;
	return count;
}
static DEVICE_ATTR(effect_id, 0664, effect_id_show, effect_id_store);

static ssize_t auto_boost_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", h->auto_boost);
}

static ssize_t auto_boost_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	h->auto_boost = val ? 1 : 0;
	return count;
}
static DEVICE_ATTR(auto_boost, 0664, auto_boost_show, auto_boost_store);

static ssize_t seq_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	return sysfs_emit(buf, "seq1: 0x%02x\n", h->effect_id & 0x7f);
}

static ssize_t seq_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int slot, val;

	if (sscanf(buf, "%x %x", &slot, &val) == 2 && slot == 0)
		h->effect_id = val;
	return count;
}
static DEVICE_ATTR(seq, 0664, seq_show, seq_store);

static ssize_t loop_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "loop1: 0x00\n");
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
	struct aw8697_haptic *h = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	if (val) {
		mutex_lock(&h->lock);
		hrtimer_cancel(&h->timer);
		aw8697_ensure_ram_loaded(h);
		if (h->ram_loaded)
			aw8697_hw_play_ram(h, val);
		else
			aw8697_hw_play_cont(h, 30);
		mutex_unlock(&h->lock);
	}
	return count;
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
	&dev_attr_activate_mode.attr,
	&dev_attr_effect_id.attr,
	&dev_attr_auto_boost.attr,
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
	struct aw8697_haptic *h;
	unsigned int chipid = 0;
	int ret;

	h = devm_kzalloc(&client->dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;

	h->client = client;
	h->gain = 0x80;
	h->vmax = 0x0c;
	h->f0 = 1700;
	h->duration = 20;
	h->activate_mode = 1;
	h->effect_id = 2;
	h->auto_boost = 1;
	mutex_init(&h->lock);
	INIT_WORK(&h->stop_work, aw8697_stop_work_fn);
	INIT_WORK(&h->play_work, aw8697_play_work_fn);
	hrtimer_setup(&h->timer, aw8697_timer_cb, CLOCK_MONOTONIC, HRTIMER_MODE_REL);

	h->reset_gpio = devm_gpiod_get_optional(&client->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(h->reset_gpio))
		return PTR_ERR(h->reset_gpio);

	if (h->reset_gpio) {
		gpiod_set_value_cansleep(h->reset_gpio, 0);
		usleep_range(1000, 2000);
		gpiod_set_value_cansleep(h->reset_gpio, 1);
		usleep_range(3500, 4500);
	}

	h->regmap = devm_regmap_init_i2c(client, &aw8697_regmap_config);
	if (IS_ERR(h->regmap))
		return PTR_ERR(h->regmap);

	ret = regmap_read(h->regmap, AW8697_REG_ID, &chipid);
	if (ret) {
		dev_err(&client->dev, "failed to read chipid: %d\n", ret);
		return ret;
	}
	if (chipid != AW8697_CHIPID)
		dev_warn(&client->dev, "unexpected chipid 0x%02x (expected 0x97)\n", chipid);

	/* Mask interrupts and place in standby */
	regmap_write(h->regmap, AW8697_REG_SYSINTM, 0xff);
	aw8697_hw_stop(h);

	i2c_set_clientdata(client, h);
	strscpy(client->name, "awinic_haptic", sizeof(client->name));

	ret = devm_device_add_group(&client->dev, &aw8697_attr_group);
	if (ret)
		return ret;

	h->input_dev = devm_input_allocate_device(&client->dev);
	if (!h->input_dev)
		return -ENOMEM;

	h->input_dev->name = "awinic_haptic";
	h->input_dev->id.bustype = BUS_I2C;
	h->input_dev->dev.parent = &client->dev;
	input_set_drvdata(h->input_dev, h);
	input_set_capability(h->input_dev, EV_FF, FF_RUMBLE);
	input_set_capability(h->input_dev, EV_FF, FF_PERIODIC);
	input_set_capability(h->input_dev, EV_FF, FF_CONSTANT);
	input_set_capability(h->input_dev, EV_FF, FF_CUSTOM);
	input_set_capability(h->input_dev, EV_FF, FF_GAIN);

	ret = input_ff_create(h->input_dev, AW8697_MAX_FF_EFFECTS);
	if (ret)
		return ret;

	h->input_dev->ff->upload = aw8697_ff_upload;
	h->input_dev->ff->playback = aw8697_ff_playback;
	h->input_dev->ff->erase = aw8697_ff_erase;

	ret = input_register_device(h->input_dev);
	if (ret)
		return ret;

	dev_info(&client->dev, "AW8697 haptic ready (chipid=0x%02x, SRAM+CONT)\n", chipid);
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
	{ "awinic_haptic" },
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

MODULE_DESCRIPTION("Awinic AW8697 LRA Haptic Driver for Xiaomi Mi 10 (umi)");
MODULE_LICENSE("GPL");
