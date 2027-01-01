// SPDX-License-Identifier: GPL-2.0
/* The Galaxy S23 Ultra's sound card: the audio processor's TDM port and the two speaker amplifiers.
 * The streams for programs come from the layout file qcom/s23/s23ultra-tplg.bin.
 * Both speakers start switched off, so the whole path can run in silence. */
#include <dt-bindings/sound/qcom,q6dsp-lpass-ports.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#define LPAIF_MI2S_BCLK 2	/* q6prm.h */
#define SLOTS 4
#define WIDTH 32

static int fixup(struct snd_soc_pcm_runtime *rtd, struct snd_pcm_hw_params *p)
{
	struct snd_interval *rate = hw_param_interval(p, SNDRV_PCM_HW_PARAM_RATE), *ch = hw_param_interval(p, SNDRV_PCM_HW_PARAM_CHANNELS);

	rate->min = rate->max = 48000;
	ch->min = ch->max = 2;
	snd_mask_none(hw_param_mask(p, SNDRV_PCM_HW_PARAM_FORMAT));
	snd_mask_set_format(hw_param_mask(p, SNDRV_PCM_HW_PARAM_FORMAT), SNDRV_PCM_FORMAT_S16_LE);
	return 0;
}

static int hw_params(struct snd_pcm_substream *sub, struct snd_pcm_hw_params *p)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(sub);
	struct snd_soc_dai *cpu = snd_soc_rtd_to_cpu(rtd, 0), *amp;
	int i, ret;

	ret = snd_soc_dai_set_fmt(cpu, SND_SOC_DAIFMT_BP_FP) ?: snd_soc_dai_set_tdm_slot(cpu, 0, 3, SLOTS, WIDTH);
	if (ret)
		return ret;
	for_each_rtd_codec_dais(rtd, i, amp) {
		ret = snd_soc_dai_set_fmt(amp, SND_SOC_DAIFMT_DSP_A | SND_SOC_DAIFMT_IB_NF | SND_SOC_DAIFMT_CBC_CFC) ?:
		      snd_soc_dai_set_tdm_slot(amp, 0, 3, SLOTS, WIDTH);
		if (ret)
			return ret;
	}
	return snd_soc_dai_set_sysclk(cpu, LPAIF_MI2S_BCLK, 48000 * SLOTS * WIDTH, 0);
}

static const struct snd_soc_ops ops = { .hw_params = hw_params };

static const struct snd_soc_dapm_widget widgets[] = {
	SND_SOC_DAPM_SPK("Left Speaker", NULL),
	SND_SOC_DAPM_SPK("Right Speaker", NULL),
};
static const struct snd_soc_dapm_route routes[] = {
	{ "Left Speaker", NULL, "Left SPK" },
	{ "Right Speaker", NULL, "Right SPK" },
};
static const struct snd_kcontrol_new controls[] = {
	SOC_DAPM_PIN_SWITCH("Left Speaker"),
	SOC_DAPM_PIN_SWITCH("Right Speaker"),
};

static int late_probe(struct snd_soc_card *card)
{
	struct snd_soc_dapm_context *dapm = snd_soc_card_to_dapm(card);

	snd_soc_dapm_disable_pin(dapm, "Left Speaker");
	snd_soc_dapm_disable_pin(dapm, "Right Speaker");
	return snd_soc_dapm_sync(dapm);
}

static int probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *cpu __free(device_node) = of_get_child_by_name(dev->of_node, "cpu");
	struct device_node *amp __free(device_node) = of_get_child_by_name(dev->of_node, "codec");
	struct device_node *plat __free(device_node) = of_get_child_by_name(dev->of_node, "platform");
	struct snd_soc_card *card = devm_kzalloc(dev, sizeof(*card), GFP_KERNEL);
	struct snd_soc_dai_link *l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	struct snd_soc_dai_link_component *c = devm_kcalloc(dev, 2, sizeof(*c), GFP_KERNEL);
	int ret;

	if (!card || !l || !c)
		return -ENOMEM;
	if (!cpu || !amp || !plat)
		return -EINVAL;
	l->cpus = &c[0];
	l->num_cpus = 1;
	l->platforms = &c[1];
	l->num_platforms = 1;
	ret = snd_soc_of_get_dlc(cpu, NULL, l->cpus, 0);
	if (ret)
		return dev_err_probe(dev, ret, "port\n");
	ret = snd_soc_of_get_dai_link_codecs(dev, amp, l);
	if (ret)
		return dev_err_probe(dev, ret, "amplifiers\n");
	l->platforms->of_node = of_parse_phandle(plat, "sound-dai", 0);
	l->name = l->stream_name = "Speakers";
	l->id = PRIMARY_TDM_RX_0;
	l->no_pcm = 1;
	l->playback_only = 1;
	l->nonatomic = 1;
	l->ignore_pmdown_time = 1;
	l->ops = &ops;
	l->be_hw_params_fixup = fixup;

	card->dev = dev;
	card->owner = THIS_MODULE;
	card->name = "s23ultra";
	card->driver_name = "s23";
	card->dai_link = l;
	card->num_links = 1;
	card->dapm_widgets = widgets;
	card->num_dapm_widgets = ARRAY_SIZE(widgets);
	card->dapm_routes = routes;
	card->num_dapm_routes = ARRAY_SIZE(routes);
	card->controls = controls;
	card->num_controls = ARRAY_SIZE(controls);
	card->late_probe = late_probe;
	return dev_err_probe(dev, devm_snd_soc_register_card(dev, card), "card\n");
}

static const struct of_device_id of_match[] = { { .compatible = "qkx,s23-sound" }, { } };
MODULE_DEVICE_TABLE(of, of_match);
static struct platform_driver drv = { .probe = probe, .driver = { .name = "qkx_card", .of_match_table = of_match } };
module_platform_driver(drv);
MODULE_DESCRIPTION("Galaxy S23 Ultra sound card");
MODULE_LICENSE("GPL");
