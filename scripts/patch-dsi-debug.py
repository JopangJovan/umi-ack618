#!/usr/bin/env python3
"""Diagnostic + polling fallback for SM8250 DSI0 CMD_DMA timeout (-110)."""
import sys
from pathlib import Path

def main():
    p = Path(sys.argv[1])
    src = p.read_text()
    if "dsi_cmd_dma_tx: timeout" in src:
        print(f"{p}: already patched")
        return

    old = """\tif (triggered) {
\t\tret = wait_for_completion_timeout(&msm_host->dma_comp,
\t\t\t\t\tmsecs_to_jiffies(200));
\t\tDBG("ret=%d", ret);
\t\tif (ret == 0)
\t\t\tret = -ETIMEDOUT;
\t\telse
\t\t\tret = len;
\t} else {"""

    new = """\tif (triggered) {
\t\tret = wait_for_completion_timeout(&msm_host->dma_comp,
\t\t\t\t\tmsecs_to_jiffies(200));
\t\tDBG("ret=%d", ret);
\t\tif (ret == 0) {
\t\t\tu32 intr = dsi_read(msm_host, REG_DSI_INTR_CTRL);
\t\t\tu32 st0 = dsi_read(msm_host, REG_DSI_STATUS0);
\t\t\tu32 fifo = dsi_read(msm_host, REG_DSI_FIFO_STATUS);
\t\t\tu32 ctrl = dsi_read(msm_host, REG_DSI_CTRL);
\t\t\tif (intr & DSI_IRQ_CMD_DMA_DONE) {
\t\t\t\tdsi_write(msm_host, REG_DSI_INTR_CTRL, intr);
\t\t\t\tpr_warn_ratelimited("dsi_cmd_dma_tx: IRQ missed but CMD_DMA_DONE set (intr=0x%x st0=0x%x)\\n", intr, st0);
\t\t\t\tret = len;
\t\t\t} else {
\t\t\t\tpr_err_ratelimited("dsi_cmd_dma_tx: timeout intr=0x%x st0=0x%x fifo=0x%x ctrl=0x%x\\n",
\t\t\t\t\t\t   intr, st0, fifo, ctrl);
\t\t\t\tret = -ETIMEDOUT;
\t\t\t}
\t\t} else {
\t\t\tret = len;
\t\t}
\t} else {"""

    if old not in src:
        sys.exit(f"Anchor not found in {p}")
    p.write_text(src.replace(old, new, 1))
    print(f"Patched {p} with DSI CMD_DMA diagnostic/fallback")

if __name__ == "__main__":
    main()
