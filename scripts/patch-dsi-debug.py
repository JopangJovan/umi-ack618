#!/usr/bin/env python3
"""Fix stale ABL cont-splash DSI0 IRQ bits blocking edge-triggered dsi_isr on SM8250.

ABL leaves DSI0 INTR_CTRL with CMD_MDP_DONE (bit 8) and MASK_CMD_MDP_DONE (bit 9)
asserted (0x02000700). Because msm_mdss IRQ 4 is edge-triggered, the combined DSI0
IRQ wire stays stuck HIGH and dsi_isr never fires. Clear all stale W1C status bits
and masks in msm_dsi_host_enable_irq() before enabling IRQ 4.
"""
import sys
from pathlib import Path

def main():
    p = Path(sys.argv[1])
    src = p.read_text()

    if "Clear stale ABL cont-splash DSI IRQ" not in src:
        old_en = """void msm_dsi_host_enable_irq(struct mipi_dsi_host *host)
{
\tstruct msm_dsi_host *msm_host = to_msm_dsi_host(host);

\tenable_irq(msm_host->irq);
}"""
        new_en = """void msm_dsi_host_enable_irq(struct mipi_dsi_host *host)
{
\tstruct msm_dsi_host *msm_host = to_msm_dsi_host(host);

\t/* Clear stale ABL cont-splash DSI IRQ status & masks before enabling edge IRQ */
\tdsi_write(msm_host, REG_DSI_INTR_CTRL,
\t\t  DSI_IRQ_CMD_DMA_DONE | DSI_IRQ_CMD_MDP_DONE |
\t\t  DSI_IRQ_VIDEO_DONE | DSI_IRQ_BTA_DONE | DSI_IRQ_ERROR);
\twmb();
\tenable_irq(msm_host->irq);
}"""
        if old_en not in src:
            sys.exit(f"enable_irq anchor not found in {p}")
        src = src.replace(old_en, new_en, 1)

    if "dsi_cmd_dma_tx: timeout" not in src:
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
            sys.exit(f"dma_tx anchor not found in {p}")
        src = src.replace(old, new, 1)

    p.write_text(src)
    print(f"Patched {p} with stale DSI IRQ clear + CMD_DMA diagnostic")

if __name__ == "__main__":
    main()
