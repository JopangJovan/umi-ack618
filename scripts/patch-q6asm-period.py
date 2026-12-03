#!/usr/bin/env python3
"""
Lower q6asm-dai period/buffer step from 480 frames (10 ms @ 48 kHz) to 48 frames
(1 ms @ 48 kHz) so Android low-latency-playback (192 frames = 4 ms) and
AudioOut_2D (768 frames = 16 ms) succeed on mainline q6asm-dai.
"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()

old = """\tret = snd_pcm_hw_constraint_step(runtime, 0,
\t\tSNDRV_PCM_HW_PARAM_PERIOD_SIZE, 480);
\tif (ret < 0) {
\t\tdev_err(dev, "constraint for period bytes step ret = %d\\n",
\t\t\t\t\t\t\t\tret);
\t}
\tret = snd_pcm_hw_constraint_step(runtime, 0,
\t\tSNDRV_PCM_HW_PARAM_BUFFER_SIZE, 480);"""

new = """\tret = snd_pcm_hw_constraint_step(runtime, 0,
\t\tSNDRV_PCM_HW_PARAM_PERIOD_SIZE, 48);
\tif (ret < 0) {
\t\tdev_err(dev, "constraint for period bytes step ret = %d\\n",
\t\t\t\t\t\t\t\tret);
\t}
\tret = snd_pcm_hw_constraint_step(runtime, 0,
\t\tSNDRV_PCM_HW_PARAM_BUFFER_SIZE, 48);"""

if old in s:
    p.write_text(s.replace(old, new, 1))
    print("Patched q6asm-dai.c: period/buffer step 480 -> 48 frames")
elif "SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 48);" in s:
    print("q6asm-dai.c already patched")
else:
    sys.exit("Could not find 480-frame step constraint in q6asm-dai.c")
