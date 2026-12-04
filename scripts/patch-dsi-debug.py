#!/usr/bin/env python3
"""Fix stale ABL cont-splash DSI0 IRQ & TRIG_CTRL state on SM8250 (umi).

1. ABL leaves DSI0 INTR_CTRL with CMD_MDP_DONE (bit 8) and MASK_CMD_MDP_DONE
   (bit 9) asserted (0x02000700). Because msm_mdss IRQ 4 is edge-triggered,
   clear all stale W1C status bits in msm_dsi_host_enable_irq() before
   enabling IRQ 4.
2. ABL's cont-splash CMD_MDP transfer aborts mid-frame when msm_dpu attaches
   SMMU cb=6, leaving CMD_MDP_FIFO_UNDERFLOW set while REG_DSI_TRIG_CTRL has
   BLOCK_DMA_WITHIN_FRAME (bit 12) and TE (bit 31) enabled. Before the panel
   has been initialized (no TE pulses yet), CMD_DMA blocks forever waiting for
   the aborted frame / TE. Temporarily clear BLOCK_DMA_WITHIN_FRAME and TE
   around CMD_DMA transfers in dsi_cmd_dma_tx().
"""
import re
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

    if "Re-latch pclk0 RCG after link_clk_enable" not in src:
        old_clk = """\tret = cfg_hnd->ops->link_clk_set_rate(msm_host);
\tif (!ret)
\t\tret = cfg_hnd->ops->link_clk_enable(msm_host);"""
        new_clk = """\tret = cfg_hnd->ops->link_clk_set_rate(msm_host);
\tif (!ret)
\t\tret = cfg_hnd->ops->link_clk_enable(msm_host);
\t/* Re-latch pclk0 RCG after link_clk_enable guarantees 7nm DSI PLL is locked */
\tif (!ret && msm_host->pixel_clk && msm_host->pixel_clk_rate)
\t\tclk_set_rate(msm_host->pixel_clk, msm_host->pixel_clk_rate);"""
        if old_clk in src:
            src = src.replace(old_clk, new_clk, 1)

    if "orig_trig = dsi_read(msm_host, REG_DSI_TRIG_CTRL)" not in src:
        old_trig = """\ttriggered = msm_dsi_manager_cmd_xfer_trigger(
\t\t\t\t\t\tmsm_host->id, dma_base, len);"""
        # Match flexible indentation/line-wrapping around msm_dsi_manager_cmd_xfer_trigger
        m = re.search(
            r"(\ttriggered = msm_dsi_manager_cmd_xfer_trigger\([^;]+;)",
            src,
        )
        if not m:
            sys.exit(f"cmd_xfer_trigger anchor not found in {p}")
        trig_call = m.group(1)
        wrapped_trig = (
            "\t{\n"
            "\tu32 orig_trig = dsi_read(msm_host, REG_DSI_TRIG_CTRL);\n"
            "\tdsi_write(msm_host, REG_DSI_TRIG_CTRL,\n"
            "\t\t  orig_trig & ~(DSI_TRIG_CTRL_BLOCK_DMA_WITHIN_FRAME | DSI_TRIG_CTRL_TE));\n"
            "\twmb();\n"
            + trig_call + "\n"
            "\tif (triggered) {\n"
            "\t\tret = wait_for_completion_timeout(&msm_host->dma_comp,\n"
            "\t\t\t\t\tmsecs_to_jiffies(200));\n"
            "\t\tDBG(\"ret=%d\", ret);\n"
            "\t\tif (ret == 0) {\n"
            "\t\t\tu32 intr = dsi_read(msm_host, REG_DSI_INTR_CTRL);\n"
            "\t\t\tu32 st0 = dsi_read(msm_host, REG_DSI_STATUS0);\n"
            "\t\t\tu32 fifo = dsi_read(msm_host, REG_DSI_FIFO_STATUS);\n"
            "\t\t\tu32 ctrl = dsi_read(msm_host, REG_DSI_CTRL);\n"
            "\t\t\tu32 trig = dsi_read(msm_host, REG_DSI_TRIG_CTRL);\n"
            "\t\t\tu32 dmactrl = dsi_read(msm_host, REG_DSI_CMD_DMA_CTRL);\n"
            "\t\t\tu32 clkst = dsi_read(msm_host, REG_DSI_CLK_STATUS);\n"
            "\t\t\tif (intr & DSI_IRQ_CMD_DMA_DONE) {\n"
            "\t\t\t\tdsi_write(msm_host, REG_DSI_INTR_CTRL, intr);\n"
            "\t\t\t\tpr_warn_ratelimited(\"dsi_cmd_dma_tx: IRQ missed but CMD_DMA_DONE set (intr=0x%x st0=0x%x)\\n\", intr, st0);\n"
            "\t\t\t\tret = len;\n"
            "\t\t\t} else {\n"
            "\t\t\t\tpr_err_ratelimited(\"dsi_cmd_dma_tx: timeout intr=0x%x st0=0x%x fifo=0x%x ctrl=0x%x trig=0x%x dmactrl=0x%x clkst=0x%x iova=0x%llx\\n\",\n"
            "\t\t\t\t\t\t   intr, st0, fifo, ctrl, trig, dmactrl, clkst, (unsigned long long)dma_base);\n"
            "\t\t\t\tret = -ETIMEDOUT;\n"
            "\t\t\t}\n"
            "\t\t} else {\n"
            "\t\t\tret = len;\n"
            "\t\t}\n"
            "\t} else {\n"
            "\t\tret = len;\n"
            "\t}\n"
            "\tdsi_write(msm_host, REG_DSI_TRIG_CTRL, orig_trig);\n"
            "\twmb();\n"
            "\t}"
        )

        old_block_re = re.compile(
            re.escape(trig_call)
            + r"\s*\tif \(triggered\) \{\n"
            r"\t\tret = wait_for_completion_timeout\(&msm_host->dma_comp,\n"
            r"\t\t\t\t\tmsecs_to_jiffies\(200\)\);\n"
            r"\t\tDBG\(\"ret=%d\", ret\);\n"
            r"\t\tif \(ret == 0\)\n"
            r"\t\t\tret = -ETIMEDOUT;\n"
            r"\t\telse\n"
            r"\t\t\tret = len;\n"
            r"\t\} else \{\n"
            r"\t\tret = len;\n"
            r"\t\}"
        )
        if not old_block_re.search(src):
            sys.exit(f"full dsi_cmd_dma_tx block not found in {p}")
        src = old_block_re.sub(lambda _: wrapped_trig, src, count=1)

    p.write_text(src)
    print(f"Patched {p} with stale DSI IRQ clear + TRIG_CTRL unblock + CMD_DMA diagnostic")

if __name__ == "__main__":
    main()
