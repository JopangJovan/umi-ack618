#!/usr/bin/env python3
"""Bypass DPU CRTC/encoder modeset teardown for seamless 60Hz <-> 90Hz switches.

When a CMD-mode AMOLED panel switches between 60Hz and 90Hz with identical
hdisplay, vdisplay, and pixel clock, clearing crtc_state->mode_changed in
dpu_crtc_atomic_check() turns the commit into a zero-teardown fastset so the
DPU pipeline stays active and panel-xiaomi-umi applies the new timing/gamma
table inline during dpu_crtc_atomic_flush().
"""
import sys
from pathlib import Path


def main():
    p = Path(sys.argv[1])
    src = p.read_text()
    changed = False

    if "dpu_pending_seamless_vrefresh" not in src:
        anchor_decl = '#include "dpu_trace.h"\n'
        add_decl = (
            '#include "dpu_trace.h"\n\n'
            'extern void __weak umi_panel_seamless_set_vrefresh(u32 vrefresh);\n'
            'static u32 dpu_pending_seamless_vrefresh;\n'
        )
        if anchor_decl not in src:
            sys.exit(f"anchor_decl not found in {p}")
        src = src.replace(anchor_decl, add_decl, 1)

        anchor_flush = (
            '\tif (unlikely(!cstate->num_mixers))\n'
            '\t\treturn;\n'
        )
        add_flush = (
            '\tif (unlikely(!cstate->num_mixers))\n'
            '\t\treturn;\n\n'
            '\tif (dpu_pending_seamless_vrefresh) {\n'
            '\t\tu32 vref = dpu_pending_seamless_vrefresh;\n\n'
            '\t\tdpu_pending_seamless_vrefresh = 0;\n'
            '\t\tif (umi_panel_seamless_set_vrefresh)\n'
            '\t\t\tumi_panel_seamless_set_vrefresh(vref);\n'
            '\t}\n'
        )
        if anchor_flush not in src:
            sys.exit(f"anchor_flush not found in {p}")
        src = src.replace(anchor_flush, add_flush, 1)

        anchor_check = (
            '\t/* don\'t reallocate resources if only ACTIVE has beeen changed */\n'
            '\tif (crtc_state->mode_changed || crtc_state->connectors_changed) {'
        )
        add_check = (
            '\t{\n'
            '\t\tstruct drm_crtc_state *old_crtc_state =\n'
            '\t\t\tdrm_atomic_get_old_crtc_state(state, crtc);\n'
            '\t\tu32 new_vrefresh = drm_mode_vrefresh(&crtc_state->adjusted_mode);\n\n'
            '\t\tif (crtc_state->mode_changed && !crtc_state->active_changed &&\n'
            '\t\t    !crtc_state->connectors_changed && old_crtc_state &&\n'
            '\t\t    old_crtc_state->active && crtc_state->active &&\n'
            '\t\t    old_crtc_state->adjusted_mode.hdisplay ==\n'
            '\t\t\tcrtc_state->adjusted_mode.hdisplay &&\n'
            '\t\t    old_crtc_state->adjusted_mode.vdisplay ==\n'
            '\t\t\tcrtc_state->adjusted_mode.vdisplay &&\n'
            '\t\t    old_crtc_state->adjusted_mode.clock ==\n'
            '\t\t\tcrtc_state->adjusted_mode.clock &&\n'
            '\t\t    (new_vrefresh == 60 || new_vrefresh == 90)) {\n'
            '\t\t\tcrtc_state->mode_changed = false;\n'
            '\t\t\tdpu_pending_seamless_vrefresh = new_vrefresh;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\t/* don\'t reallocate resources if only ACTIVE has beeen changed */\n'
            '\tif (crtc_state->mode_changed || crtc_state->connectors_changed) {'
        )
        if anchor_check not in src:
            sys.exit(f"anchor_check not found in {p}")
        src = src.replace(anchor_check, add_check, 1)
        changed = True

    if "umi_panel_notify_frame_done" not in src:
        anchor_sym = 'extern void __weak umi_panel_seamless_set_vrefresh(u32 vrefresh);\n'
        add_sym = (
            'extern void __weak umi_panel_seamless_set_vrefresh(u32 vrefresh);\n'
            'extern void __weak umi_panel_notify_frame_done(void);\n'
        )
        if anchor_sym not in src:
            sys.exit(f"anchor_sym not found in {p}")
        src = src.replace(anchor_sym, add_sym, 1)

        anchor_done = (
            '\tif (frame_done)\n'
            '\t\tcomplete_all(&dpu_crtc->frame_done_comp);\n'
        )
        add_done = (
            '\tif (frame_done) {\n'
            '\t\tcomplete_all(&dpu_crtc->frame_done_comp);\n'
            '\t\tif (umi_panel_notify_frame_done)\n'
            '\t\t\tumi_panel_notify_frame_done();\n'
            '\t}\n'
        )
        if anchor_done not in src:
            sys.exit(f"anchor_done not found in {p}")
        src = src.replace(anchor_done, add_done, 1)
        changed = True

    if not changed:
        print(f"Already patched: {p}")
        return

    p.write_text(src)
    print(f"Patched seamless DPU fastset & frame_done hook in {p}")


if __name__ == "__main__":
    main()
