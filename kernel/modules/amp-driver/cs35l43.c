// SPDX-License-Identifier: GPL-2.0
/*
 * Cirrus Logic CS35L43 speaker amplifier, as used twice in the Galaxy S23 Ultra.
 *
 * Written anew for mainline after Cirrus Logic's driver in Samsung's kernel (Copyright 2021 Cirrus Logic, Inc.,
 * Author: David Rhodes); register order and values are theirs. Differences, on purpose:
 *  - the sound always goes through the protection program in the chip, there is no switch around it;
 *  - the amplifier refuses to start unless that program runs and has the speaker's factory calibration;
 *  - after a fault the amplifier is off and stays off until the next stream, after three faults for good;
 *  - no hibernation, no text logs, no ultrasonic mode, no recording side.
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/firmware/cirrus/cs_dsp.h>
#include <linux/firmware/cirrus/wmfw.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/tlv.h>
#include "cs35l43-regs.h"
#include "cs35l43.h"

#define ALG_PROT	0x5f210
#define ALG_AUDIO	0x5f212
#define ALG_VIMON	0x5f224
#define ALG_HALO	0x1800d6
#define VIMON_VALID	2
#define VOL_0DB		CS35L43_AMP_VOL_CTRL_DEFAULT	/* our scale: 0 = mute, 817 = 0 dB, 0.125 dB a step */
#define GAIN_MAX	18				/* Android's setting for music; the chip could do 20 */
#define MAX_FAULTS	3

#define FAULTS (CS35L43_AMP_ERR_EINT1_MASK | CS35L43_BST_SHORT_ERR_EINT1_MASK | CS35L43_BST_DCM_UVP_ERR_EINT1_MASK | \
		CS35L43_BST_OVP_ERR_EINT1_MASK | CS35L43_DC_WATCHDOG_IRQ_RISE_EINT1_MASK | CS35L43_TEMP_ERR_EINT1_MASK)
#define RELEASES (CS35L43_AMP_SHORT_ERR_RLS_MASK | CS35L43_BST_SHORT_ERR_RLS_MASK | CS35L43_BST_OVP_ERR_RLS_MASK | \
		  CS35L43_BST_UVP_ERR_RLS_MASK | CS35L43_TEMP_ERR_RLS_MASK)

struct cs35l43 {
	struct cs_dsp dsp;
	struct device *dev;
	struct regmap *regmap;
	struct gpio_desc *reset;
	struct work_struct load;
	struct mutex lock;	/* on, faults, volume */
	const char *part;
	u32 cal_r, cal_vsc, cal_isc;	/* the factory's measurements of this very speaker */
	u32 slot, ipk;
	int slots, slot_width;
	unsigned int vol;
	unsigned int faults;
	bool protected;		/* program runs and knows the speaker */
	bool dsp_ready;		/* cs_dsp_halo_init was done */
	bool on, muted, boost;
};

static int ctl(struct cs35l43 *a, const char *name, unsigned int alg, u32 *val, bool write)
{
	struct cs_dsp_coeff_ctl *c;
	__be32 v = cpu_to_be32(*val);
	int ret;

	guard(mutex)(&a->dsp.pwr_lock);
	c = cs_dsp_get_ctl(&a->dsp, name, WMFW_ADSP2_XM, alg);
	if (!c) {
		dev_err(a->dev, "the protection program has no %s\n", name);
		return -ENOENT;
	}
	ret = write ? cs_dsp_coeff_write_ctrl(c, 0, &v, sizeof(v)) : cs_dsp_coeff_read_ctrl(c, 0, &v, sizeof(v));
	if (!write && ret >= 0)
		*val = be32_to_cpu(v);
	return ret < 0 ? ret : 0;
}

static int ctl_set(struct cs35l43 *a, const char *name, unsigned int alg, u32 val)
{
	u32 back = 0;
	int ret = ctl(a, name, alg, &val, true) ?: ctl(a, name, alg, &back, false);

	if (!ret && back != val) {
		dev_err(a->dev, "%s: wrote %x, reads %x\n", name, val, back);
		ret = -EIO;
	}
	return ret;
}

static int healthy(struct cs35l43 *a)
{
	static const unsigned int scratch[] = { CS35L43_DSP1_SCRATCH1, CS35L43_DSP1_SCRATCH2, CS35L43_DSP1_SCRATCH3, CS35L43_DSP1_SCRATCH4 };
	u32 halo = 0, err = 0, v;
	int i, ret;

	ret = ctl(a, "HALO_STATE", ALG_HALO, &halo, false) ?: ctl(a, "ERROR", ALG_AUDIO, &err, false);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(scratch); i++) {
		ret = regmap_read(a->regmap, scratch[i], &v);
		if (ret)
			return ret;
		if (v)
			err |= BIT(31);
	}
	if (halo == 2 && !err)
		return 0;
	dev_err(a->dev, "protection program not well: state %u, error %x\n", halo, err);
	return -EIO;
}

/* what Samsung's setup leaves in the chip on this phone, read back from it (NG = noise gate, VPBR = battery droop protection) */
static const struct reg_sequence settings[] = {
	{ CS35L43_TST_DAC_MSM_CONFIG, 0x11330000 },
	{ CS35L43_NG_CONFIG, 0x00003f46 },
	{ CS35L43_MIXER_NGATE_CH1_CFG, 0x00010406 },
	{ CS35L43_MIXER_NGATE_CH2_CFG, 0x00010406 },
	{ CS35L43_VPBR_CONFIG, 0x02005206 },
	{ CS35L43_BLOCK_ENABLES2, 0x01001010 },
	{ CS35L43_ASP_CONTROL3, 0x00000003 },
	{ CS35L43_GPIO_PAD_CONTROL, 0x62000000 },	/* pin 2 is the interrupt: open drain, low = fault */
	{ CS35L43_ALIVE_DCIN_WD, 0x00000003 },		/* direct current watchdog */
	{ CS35L43_DACPCM1_INPUT, CS35L43_INPUT_DSP_TX5 },	/* the speaker hears only the protection program */
	{ CS35L43_DACPCM2_INPUT, CS35L43_INPUT_DSP_TX6 },
	{ CS35L43_DSP1RX1_INPUT, CS35L43_INPUT_SRC_ASPRX1 },
	{ CS35L43_DSP1RX2_INPUT, CS35L43_INPUT_SRC_ASPRX1 },
	{ CS35L43_DSP1RX3_INPUT, CS35L43_INPUT_SRC_VBSTMON },
	{ CS35L43_DSP1RX4_INPUT, CS35L43_INPUT_SRC_IMON },
	{ CS35L43_DSP1RX5_INPUT, CS35L43_INPUT_SRC_VMON },
	{ CS35L43_DSP1RX6_INPUT, CS35L43_INPUT_SRC_VPMON },
};
static const struct reg_sequence pup[] = { { 0x40, 0x55 }, { 0x40, 0xaa }, { 0x2084, 0x000f1aa0 }, { 0x40, 0xcc }, { 0x40, 0x33 } };
static const struct reg_sequence pdn[] = { { 0x40, 0x55 }, { 0x40, 0xaa }, { 0x2084, 0x000f1aa3 }, { 0x40, 0xcc }, { 0x40, 0x33 } };

static int set_vol(struct cs35l43 *a, bool mute)
{
	unsigned int v = mute || !a->vol ? CS35L43_AMP_VOL_PCM_MUTE : (a->vol - VOL_0DB) & CS35L43_AMP_VOL_PCM_MASK;

	return regmap_update_bits(a->regmap, CS35L43_AMP_CTRL, CS35L43_AMP_VOL_PCM_MASK << CS35L43_AMP_VOL_PCM_SHIFT, v << CS35L43_AMP_VOL_PCM_SHIFT);
}

static void amp_off(struct cs35l43 *a)
{
	regmap_update_bits(a->regmap, CS35L43_BLOCK_ENABLES, CS35L43_AMP_EN_MASK, 0);
	regmap_multi_reg_write_bypassed(a->regmap, pdn, ARRAY_SIZE(pdn));
	usleep_range(1000, 1100);
	regmap_write(a->regmap, CS35L43_GLOBAL_ENABLES, 0);
	a->on = false;
}

static int amp_on(struct cs35l43 *a)
{
	u32 state = 0;
	int ret;

	if (!a->protected || a->faults >= MAX_FAULTS) {
		dev_err(a->dev, "staying silent: %s\n", a->protected ? "too many faults" : "the speaker protection is not running");
		return -EIO;
	}
	ret = healthy(a);
	if (ret)
		return ret;
	/* let go of old faults */
	regmap_write(a->regmap, CS35L43_IRQ1_EINT_1, FAULTS);
	regmap_write(a->regmap, CS35L43_ERROR_RELEASE, 0);
	regmap_write(a->regmap, CS35L43_ERROR_RELEASE, RELEASES);
	regmap_write(a->regmap, CS35L43_ERROR_RELEASE, 0);

	ret = regmap_write(a->regmap, CS35L43_DSP_VIRTUAL1_MBOX_1, CS35L43_MBOX_CMD_AUDIO_PLAY);
	if (ret)
		return ret;
	usleep_range(2000, 2200);
	ret = ctl(a, "AUDIO_STATE", ALG_AUDIO, &state, false);
	if (ret)
		return ret;
	if (state != CS35L43_AUDIO_STATE_WAITING && state != CS35L43_AUDIO_STATE_RUNNING &&
	    state != CS35L43_AUDIO_STATE_RAMPDOWN && state != CS35L43_AUDIO_STATE_AUX_NG_MUTED) {
		dev_err(a->dev, "the protection program did not start playing: %u\n", state);
		return -EIO;
	}
	regmap_update_bits(a->regmap, CS35L43_BLOCK_ENABLES, CS35L43_BST_EN_MASK, (a->boost ? CS35L43_BST_EN_DEFAULT : 0) << CS35L43_BST_EN_SHIFT);
	regmap_multi_reg_write_bypassed(a->regmap, pup, ARRAY_SIZE(pup));
	regmap_write(a->regmap, CS35L43_GLOBAL_ENABLES, 1);
	ret = regmap_update_bits(a->regmap, CS35L43_BLOCK_ENABLES, CS35L43_AMP_EN_MASK, CS35L43_AMP_EN_MASK);
	if (ret) {
		amp_off(a);
		return ret;
	}
	a->on = true;
	dev_info(a->dev, "on, protection state %u\n", state);
	return 0;
}

static int amp_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(snd_soc_dapm_to_component(w->dapm));
	u32 state = 0;

	guard(mutex)(&a->lock);
	switch (event) {
	case SND_SOC_DAPM_POST_PMU:
		return amp_on(a);
	case SND_SOC_DAPM_PRE_PMD:
		if (a->protected) {
			regmap_write(a->regmap, CS35L43_DSP_VIRTUAL1_MBOX_1, CS35L43_MBOX_CMD_AUDIO_PAUSE);
			usleep_range(2000, 2200);
			ctl(a, "AUDIO_STATE", ALG_AUDIO, &state, false);
			dev_info(a->dev, "off, protection state %u\n", state);
		}
		amp_off(a);
		return 0;
	}
	return 0;
}

static irqreturn_t amp_irq(int irq, void *data)
{
	struct cs35l43 *a = data;
	unsigned int s, m, s3, m3;

	guard(mutex)(&a->lock);
	if (regmap_read(a->regmap, CS35L43_IRQ1_EINT_1, &s) || regmap_read(a->regmap, CS35L43_IRQ1_MASK_1, &m) ||
	    regmap_read(a->regmap, CS35L43_IRQ1_EINT_3, &s3) || regmap_read(a->regmap, CS35L43_IRQ1_MASK_3, &m3))
		return IRQ_NONE;
	s &= ~m;
	s3 &= ~m3;
	if (!s && !s3)
		return IRQ_NONE;
	a->faults++;
	dev_crit(a->dev, "fault %u: %08x %08x, switching off\n", a->faults, s, s3);
	amp_off(a);
	if (s3)
		a->protected = false;	/* the program itself failed */
	regmap_write(a->regmap, CS35L43_IRQ1_EINT_1, s);
	regmap_write(a->regmap, CS35L43_IRQ1_EINT_3, s3);
	return IRQ_HANDLED;
}

static int get_fw(struct cs35l43 *a, const struct firmware **fw, char *name, size_t n, const char *kind)
{
	int ret;

	snprintf(name, n, "%s-dsp1-spk-prot.%s", a->part, kind);
	ret = request_firmware(fw, name, a->dev);
	if (ret)
		dev_err(a->dev, "%s missing: %d, the speaker stays off\n", name, ret);
	return ret;
}

static void load_protection(struct work_struct *work)
{
	struct cs35l43 *a = container_of(work, struct cs35l43, load);
	const struct firmware *prog = NULL, *tune = NULL;
	char pn[64], tn[64];
	u32 halo = 0;
	int i, ret;

	ret = get_fw(a, &prog, pn, sizeof(pn), "wmfw") ?: get_fw(a, &tune, tn, sizeof(tn), "bin");
	if (ret)
		goto out;
	ret = cs_dsp_power_up(&a->dsp, prog, pn, tune, tn, "Protection");
	if (ret)
		goto out;
	ret = regmap_write(a->regmap, CS35L43_PWRMGT_CTL, CS35L43_MEM_RDY) ?: cs_dsp_run(&a->dsp);
	if (ret)
		goto out;
	for (i = 0; i < 20 && halo != 2; i++) {
		usleep_range(10000, 10100);
		ret = ctl(a, "HALO_STATE", ALG_HALO, &halo, false);
		if (ret)
			goto out;
	}
	ret = ctl_set(a, "CAL_R_SEL", ALG_PROT, a->cal_r) ?: ctl_set(a, "VIMON_CAL_STATE", ALG_VIMON, VIMON_VALID) ?:
	      ctl_set(a, "VIMON_CAL_VSC", ALG_VIMON, a->cal_vsc) ?: ctl_set(a, "VIMON_CAL_ISC", ALG_VIMON, a->cal_isc) ?:
	      regmap_write(a->regmap, CS35L43_DSP_VIRTUAL1_MBOX_1, CS35L43_MBOX_CMD_PREVENT_HIBERNATE) ?: healthy(a);
	if (!ret) {
		guard(mutex)(&a->lock);
		a->protected = true;
	}
out:
	release_firmware(prog);
	release_firmware(tune);
	dev_info(a->dev, "speaker protection: %d%s\n", ret, ret ? "" : ", running with this speaker's calibration");
}

static int vol_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *i)
{
	i->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	i->count = 1;
	i->value.integer.min = 0;
	i->value.integer.max = VOL_0DB;
	return 0;
}

static int vol_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(k));

	v->value.integer.value[0] = a->vol;
	return 0;
}

static int vol_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(k));
	long n = v->value.integer.value[0];

	if (n < 0 || n > VOL_0DB)
		return -EINVAL;
	guard(mutex)(&a->lock);
	if (n == a->vol)
		return 0;
	a->vol = n;
	return (a->muted ? 0 : set_vol(a, false)) ?: 1;
}

static int boost_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(k));

	v->value.integer.value[0] = a->boost;
	return 0;
}

static int boost_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(k));
	bool n = v->value.integer.value[0];

	guard(mutex)(&a->lock);
	if (n == a->boost)
		return 0;
	a->boost = n;	/* from the next start on */
	return 1;
}

static const DECLARE_TLV_DB_SCALE(vol_tlv, -10213, 13, 1);
static const DECLARE_TLV_DB_SCALE(gain_tlv, 0, 100, 0);
static const struct snd_kcontrol_new controls[] = {
	{ .iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = "Digital Volume", .access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
	  .info = vol_info, .get = vol_get, .put = vol_put, .tlv.p = vol_tlv },
	SOC_SINGLE_TLV("Amp Gain Volume", CS35L43_AMP_GAIN, CS35L43_AMP_GAIN_PCM_SHIFT, GAIN_MAX, 0, gain_tlv),
	SOC_SINGLE_BOOL_EXT("Boost Switch", 0, boost_get, boost_put),
};

static const struct snd_soc_dapm_widget widgets[] = {
	SND_SOC_DAPM_AIF_IN("ASPRX1", NULL, 0, CS35L43_ASP_ENABLES1, CS35L43_ASP_RX1_EN_SHIFT, 0),
	SND_SOC_DAPM_SUPPLY("VMON", CS35L43_BLOCK_ENABLES, CS35L43_VMON_EN_SHIFT, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY("IMON", CS35L43_BLOCK_ENABLES, CS35L43_IMON_EN_SHIFT, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY("VPMON", CS35L43_BLOCK_ENABLES, CS35L43_VPMON_EN_SHIFT, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY("VBSTMON", CS35L43_BLOCK_ENABLES, CS35L43_VBSTMON_EN_SHIFT, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY("TEMPMON", CS35L43_BLOCK_ENABLES, CS35L43_TEMPMON_EN_SHIFT, 0, NULL, 0),
	SND_SOC_DAPM_OUT_DRV_E("Main AMP", SND_SOC_NOPM, 0, 0, NULL, 0, amp_event, SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_OUTPUT("SPK"),
};

static const struct snd_soc_dapm_route routes[] = {
	{ "ASPRX1", NULL, "AMP Playback" },
	{ "Main AMP", NULL, "ASPRX1" },
	{ "Main AMP", NULL, "VMON" }, { "Main AMP", NULL, "IMON" }, { "Main AMP", NULL, "VPMON" },
	{ "Main AMP", NULL, "VBSTMON" }, { "Main AMP", NULL, "TEMPMON" },
	{ "SPK", NULL, "Main AMP" },
};

static int set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(dai->component);
	unsigned int v = 0;

	if ((fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) != SND_SOC_DAIFMT_CBC_CFC)
		return -EINVAL;
	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_DSP_A:
		break;
	case SND_SOC_DAIFMT_I2S:
		v = 2 << CS35L43_ASP_FMT_SHIFT;
		break;
	default:
		return -EINVAL;
	}
	switch (fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_NF:
		break;
	case SND_SOC_DAIFMT_IB_NF:
		v |= CS35L43_ASP_BCLK_INV_MASK;
		break;
	case SND_SOC_DAIFMT_NB_IF:
		v |= CS35L43_ASP_FSYNC_INV_MASK;
		break;
	default:
		v |= CS35L43_ASP_BCLK_INV_MASK | CS35L43_ASP_FSYNC_INV_MASK;
	}
	return regmap_update_bits(a->regmap, CS35L43_ASP_CONTROL2, CS35L43_ASP_FMT_MASK | CS35L43_ASP_BCLK_INV_MASK | CS35L43_ASP_FSYNC_INV_MASK, v);
}

static int set_tdm_slot(struct snd_soc_dai *dai, unsigned int tx, unsigned int rx, int slots, int width)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(dai->component);

	a->slots = slots;
	a->slot_width = width;
	return 0;
}

static int hw_params(struct snd_pcm_substream *sub, struct snd_pcm_hw_params *p, struct snd_soc_dai *dai)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(dai->component);
	int width = a->slot_width ?: params_physical_width(p), slots = a->slots ?: 2, clk = params_rate(p) * width * slots;
	unsigned int fs1 = 18, fs2 = 33, cfg;
	int i;

	if (params_rate(p) != 48000)
		return -EINVAL;
	for (i = 0; i < 64 && cs35l43_pll_sysclk[i].freq != clk; i++)
		;
	if (i == 64) {
		dev_err(a->dev, "no setting for a clock of %d\n", clk);
		return -EINVAL;
	}
	cfg = cs35l43_pll_sysclk[i].clk_cfg;
	if (clk <= 6000000) {
		for (i = 0; i < 7 && cs35l43_fs_mon[i].freq != clk; i++)
			;
		if (i == 7)
			return -EINVAL;
		fs1 = cs35l43_fs_mon[i].fs1;
		fs2 = cs35l43_fs_mon[i].fs2;
	}
	/* the chip's own clock follows the wire's */
	regmap_update_bits(a->regmap, CS35L43_REFCLK_INPUT, CS35L43_PLL_OPEN_LOOP_MASK, CS35L43_PLL_OPEN_LOOP_MASK);
	regmap_update_bits(a->regmap, CS35L43_REFCLK_INPUT, CS35L43_PLL_REFCLK_FREQ_MASK, cfg << CS35L43_PLL_REFCLK_FREQ_SHIFT);
	regmap_update_bits(a->regmap, CS35L43_REFCLK_INPUT, CS35L43_PLL_REFCLK_EN_MASK, 0);
	regmap_update_bits(a->regmap, CS35L43_REFCLK_INPUT, CS35L43_PLL_REFCLK_SEL_MASK, 0);
	regmap_update_bits(a->regmap, CS35L43_REFCLK_INPUT, CS35L43_PLL_OPEN_LOOP_MASK, 0);
	regmap_update_bits(a->regmap, CS35L43_REFCLK_INPUT, CS35L43_PLL_REFCLK_EN_MASK, CS35L43_PLL_REFCLK_EN_MASK);
	regmap_write(a->regmap, CS35L43_FS_MON_0, fs1 | (fs2 << CS35L43_FS2_START_WINDOW_SHIFT));
	regmap_update_bits(a->regmap, CS35L43_GLOBAL_SAMPLE_RATE, CS35L43_GLOBAL_FS_MASK, 3);
	regmap_update_bits(a->regmap, CS35L43_ASP_CONTROL2, CS35L43_ASP_RX_WIDTH_MASK, (unsigned int)width << CS35L43_ASP_RX_WIDTH_SHIFT);
	regmap_update_bits(a->regmap, CS35L43_ASP_FRAME_CONTROL5, 0x3f, a->slot);
	return regmap_update_bits(a->regmap, CS35L43_ASP_DATA_CONTROL5, CS35L43_ASP_RX_WL_MASK, params_width(p));
}

static int mute_stream(struct snd_soc_dai *dai, int mute, int direction)
{
	struct cs35l43 *a = snd_soc_component_get_drvdata(dai->component);

	guard(mutex)(&a->lock);
	a->muted = mute;
	set_vol(a, mute);
	if (mute)
		usleep_range(5000, 5100);	/* the soft ramp, .5 ms a step of 6 dB */
	return 0;
}

static const struct snd_soc_dai_ops dai_ops = {
	.set_fmt = set_fmt, .set_tdm_slot = set_tdm_slot, .hw_params = hw_params, .mute_stream = mute_stream, .no_capture_mute = 1,
};

static struct snd_soc_dai_driver dai_drv = {
	.name = "cs35l43-pcm",
	.playback = { .stream_name = "AMP Playback", .channels_min = 1, .channels_max = 2, .rates = SNDRV_PCM_RATE_48000,
		      .formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE },
	.ops = &dai_ops,
};

static const struct snd_soc_component_driver component = {
	.name = "cs35l43",
	.controls = controls, .num_controls = ARRAY_SIZE(controls),
	.dapm_widgets = widgets, .num_dapm_widgets = ARRAY_SIZE(widgets),
	.dapm_routes = routes, .num_dapm_routes = ARRAY_SIZE(routes),
	.endianness = 1,
};

static const struct cs_dsp_region regions[] = {
	{ .type = WMFW_HALO_PM_PACKED, .base = CS35L43_DSP1_PMEM_0 },
	{ .type = WMFW_HALO_XM_PACKED, .base = CS35L43_DSP1_XMEM_PACKED_0 },
	{ .type = WMFW_HALO_YM_PACKED, .base = CS35L43_DSP1_YMEM_PACKED_0 },
	{ .type = WMFW_ADSP2_XM, .base = CS35L43_DSP1_XMEM_UNPACKED24_0 },
	{ .type = WMFW_ADSP2_YM, .base = CS35L43_DSP1_YMEM_UNPACKED24_0 },
};
static const struct cs_dsp_client_ops client_ops = { };

static const struct regmap_config regmap_cfg = {
	.reg_bits = 32, .val_bits = 32, .reg_stride = 4,
	.reg_format_endian = REGMAP_ENDIAN_BIG, .val_format_endian = REGMAP_ENDIAN_BIG,
	.max_register = CS35L43_DSP1_PMEM_5114,
	.reg_defaults = cs35l43_reg, .num_reg_defaults = CS35L43_NUM_DEFAULTS,
	.volatile_reg = cs35l43_volatile_reg, .readable_reg = cs35l43_readable_reg, .precious_reg = cs35l43_precious_reg,
	.cache_type = REGCACHE_MAPLE,
};

static void stop(void *data)
{
	struct cs35l43 *a = data;

	cancel_work_sync(&a->load);
	mutex_lock(&a->lock);
	amp_off(a);
	a->protected = false;
	mutex_unlock(&a->lock);
	if (a->dsp_ready) {
		if (a->dsp.running)
			cs_dsp_stop(&a->dsp);
		if (a->dsp.booted)
			cs_dsp_power_down(&a->dsp);
		cs_dsp_remove(&a->dsp);
	}
	gpiod_set_value_cansleep(a->reset, 0);
}

static int probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct device_node *np = dev->of_node;
	struct cs35l43 *a = devm_kzalloc(dev, sizeof(*a), GFP_KERNEL);
	unsigned int id = 0, rev = 0;
	int ret;

	if (!a)
		return -ENOMEM;
	a->dev = dev;
	a->vol = VOL_0DB - 240;		/* -30 dB until someone asks for more */
	a->muted = true;
	mutex_init(&a->lock);
	INIT_WORK(&a->load, load_protection);
	i2c_set_clientdata(client, a);
	/* no guesses here: without these the speaker cannot be protected */
	ret = of_property_read_string(np, "cirrus,dsp-part-name", &a->part) ?: of_property_read_u32(np, "qkx,cal-r", &a->cal_r) ?:
	      of_property_read_u32(np, "qkx,cal-vsc", &a->cal_vsc) ?: of_property_read_u32(np, "qkx,cal-isc", &a->cal_isc) ?:
	      of_property_read_u32(np, "qkx,rx-slot", &a->slot) ?: of_property_read_u32(np, "cirrus,bst-ipk-ma", &a->ipk);
	if (ret)
		return dev_err_probe(dev, ret, "calibration or name missing\n");
	if (!a->cal_r || a->slot > 7 || a->ipk < 1600 || a->ipk > 4100)
		return dev_err_probe(dev, -EINVAL, "calibration or limits make no sense\n");

	a->regmap = devm_regmap_init_i2c(client, &regmap_cfg);
	if (IS_ERR(a->regmap))
		return PTR_ERR(a->regmap);
	a->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);	/* 0 = held in reset */
	if (IS_ERR(a->reset))
		return dev_err_probe(dev, PTR_ERR(a->reset), "no reset line\n");
	usleep_range(2000, 2100);
	gpiod_set_value_cansleep(a->reset, 1);
	usleep_range(2000, 2100);
	regmap_read(a->regmap, CS35L43_DEVID, &id);	/* the first message may only wake it */
	ret = regmap_read(a->regmap, CS35L43_DEVID, &id) ?: regmap_read(a->regmap, CS35L43_REVID, &rev);
	if (ret || id != 0x35a42) {
		ret = ret ?: -ENODEV;
		dev_err(dev, "not a CS35L43: %x (%d)\n", id, ret);
		goto err_reset;
	}

	/* everything off and quiet first */
	ret = regmap_write(a->regmap, CS35L43_GLOBAL_ENABLES, 0) ?: regmap_write(a->regmap, CS35L43_BLOCK_ENABLES, 0) ?: set_vol(a, true) ?:
	      regmap_update_bits(a->regmap, CS35L43_AMP_CTRL, CS35L43_AMP_RAMP_PCM_MASK, 1) ?:
	      regmap_update_bits(a->regmap, CS35L43_AMP_GAIN, CS35L43_AMP_GAIN_PCM_MASK, 0) ?:
	      regmap_multi_reg_write(a->regmap, settings, ARRAY_SIZE(settings)) ?:
	      regmap_write(a->regmap, CS35L43_BST_IPK_CTL, (a->ipk - 1600) / 50 + 0x10) ?:
	      regmap_write(a->regmap, CS35L43_IRQ1_MASK_1, ~FAULTS) ?: regmap_write(a->regmap, CS35L43_IRQ1_MASK_2, ~0) ?:
	      regmap_write(a->regmap, CS35L43_IRQ1_MASK_3, ~(CS35L43_DSP1_NMI_ERR_EINT1_MASK | CS35L43_DSP1_MPU_ERR_EINT1_MASK | CS35L43_DSP1_STRM_ARB_ERR_EINT1_MASK)) ?:
	      regmap_write(a->regmap, CS35L43_IRQ1_EINT_1, ~0) ?: regmap_write(a->regmap, CS35L43_IRQ1_EINT_3, ~0);
	if (ret)
		goto err_reset;

	a->dsp.num = 1;
	a->dsp.type = WMFW_HALO;
	a->dsp.dev = dev;
	a->dsp.regmap = a->regmap;
	a->dsp.base = CS35L43_DSP1_CLOCK_FREQ;
	a->dsp.base_sysinfo = CS35L43_DSP1_SYS_INFO_ID;
	a->dsp.mem = regions;
	a->dsp.num_mems = ARRAY_SIZE(regions);
	a->dsp.lock_regions = 0xffffffff;
	a->dsp.client_ops = &client_ops;
	ret = cs_dsp_halo_init(&a->dsp);
	if (ret)
		goto err_reset;
	a->dsp_ready = true;
	regmap_update_bits(a->regmap, CS35L43_DSP1_CCM_CORE_CONTROL, 1, 0);	/* its built-in program stops */
	regmap_write(a->regmap, CS35L43_DSP1_CORE_SOFT_RESET, 1);
	ret = devm_add_action_or_reset(dev, stop, a);
	if (ret)
		return ret;
	if (client->irq > 0) {
		ret = devm_request_threaded_irq(dev, client->irq, NULL, amp_irq, IRQF_ONESHOT | IRQF_SHARED | IRQF_TRIGGER_LOW, "cs35l43", a);
		if (ret)
			return dev_err_probe(dev, ret, "no fault interrupt\n");
	} else {
		return dev_err_probe(dev, client->irq ?: -EINVAL, "no fault interrupt\n");
	}
	ret = devm_snd_soc_register_component(dev, &component, &dai_drv, 1);
	if (ret)
		return ret;
	dev_info(dev, "CS35L43 (%x) revision %x, %s, slot %u\n", id, rev, a->part, a->slot);
	schedule_work(&a->load);
	return 0;

err_reset:
	gpiod_set_value_cansleep(a->reset, 0);
	return ret;
}

static const struct of_device_id of_match[] = { { .compatible = "cirrus,cs35l43" }, { } };
MODULE_DEVICE_TABLE(of, of_match);
static const struct i2c_device_id id_table[] = { { "cs35l43" }, { } };
MODULE_DEVICE_TABLE(i2c, id_table);
static struct i2c_driver cs35l43_driver = {
	.driver = { .name = "cs35l43", .of_match_table = of_match },
	.id_table = id_table,
	.probe = probe,
};
module_i2c_driver(cs35l43_driver);
MODULE_DESCRIPTION("Cirrus Logic CS35L43 speaker amplifier");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("FW_CS_DSP");
