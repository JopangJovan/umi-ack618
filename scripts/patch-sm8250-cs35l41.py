#!/usr/bin/env python3
"""
Patch sound/soc/qcom/sm8250.c so TERTIARY_MI2S_RX configures ALL codec DAIs
(both CS35L41 stereo amps on Xiaomi Mi 10 umi) with DAI fmt + SCLK sysclk,
preventing CS35L41 PLL lock timeout (Enable(1) failed: -110).
"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()

if "for_each_rtd_codec_dais(rtd, i, codec_dai)" in s:
    print("sm8250.c already patched for multi-codec CS35L41 sysclk")
    sys.exit(0)

old = """\tcase TERTIARY_MI2S_RX:
\t\tcodec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
\t\tsnd_soc_dai_set_sysclk(cpu_dai,
\t\t\tQ6AFE_LPASS_CLK_ID_TER_MI2S_IBIT,
\t\t\tMI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
\t\tsnd_soc_dai_set_fmt(cpu_dai, fmt);
\t\tsnd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
\t\tbreak;"""

new = """\tcase TERTIARY_MI2S_RX: {
\t\tint i;

\t\tcodec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
\t\tsnd_soc_dai_set_sysclk(cpu_dai,
\t\t\tQ6AFE_LPASS_CLK_ID_TER_MI2S_IBIT,
\t\t\tMI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
\t\tsnd_soc_dai_set_fmt(cpu_dai, fmt);
\t\tfor_each_rtd_codec_dais(rtd, i, codec_dai) {
\t\t\tsnd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
\t\t\tsnd_soc_dai_set_sysclk(codec_dai, 0, MI2S_BCLK_RATE,
\t\t\t\t\t       SND_SOC_CLOCK_IN);
\t\t\tsnd_soc_component_set_sysclk(codec_dai->component, 0, 0,
\t\t\t\t\t\t     MI2S_BCLK_RATE,
\t\t\t\t\t\t     SND_SOC_CLOCK_IN);
\t\t}
\t\tbreak;
\t}"""

assert old in s, "Could not find TERTIARY_MI2S_RX block in sm8250.c!"
p.write_text(s.replace(old, new, 1))
print("Patched sm8250.c for dual CS35L41 SCLK sysclk + fmt")
