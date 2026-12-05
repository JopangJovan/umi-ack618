#!/usr/bin/env python3
"""Skip DSI host/PHY/PLL teardown during seamless CMD-mode refresh-rate switches.

On CMD-mode AMOLED panels (like umi's Samsung j2_p2_1_38_0c_0a) where 60Hz and
90Hz share the exact same hdisplay, vdisplay, DSC config, and pixel/DSI bit
clock, drm_atomic_helper_commit_modeset_disables() still calls
dsi_mgr_bridge_post_disable() -> dsi_mgr_bridge_pre_enable() on mode_changed,
which powers down the DSI PHY/PLL for ~30-50ms and causes visible flicker.

When crtc->state->active && crtc->state->mode_changed on a CMD-mode link, skip
the paired post_disable() and pre_enable() so the DSI link stays live while
panel-xiaomi-umi sends the 47-byte HS-mode timing-switch DCS sequence.
"""
import sys
from pathlib import Path


def main():
    p = Path(sys.argv[1])
    src = p.read_text()

    if "dsi_seamless_skip" in src:
        print(f"Already patched: {p}")
        return

    anchor_pre = "static void dsi_mgr_bridge_pre_enable(struct drm_bridge *bridge)\n{"
    helper_and_pre = """static bool dsi_seamless_skip[DSI_MAX];

static bool dsi_mgr_is_seamless_switch(struct drm_bridge *bridge, int id)
{
\tstruct msm_dsi *msm_dsi = dsi_mgr_get_dsi(id);
\tstruct drm_crtc *crtc;

\tif (!msm_dsi || !msm_dsi->host)
\t\treturn false;
\tif (msm_dsi_host_get_mode_flags(msm_dsi->host) & MIPI_DSI_MODE_VIDEO)
\t\treturn false;
\tif (!bridge->encoder || !bridge->encoder->crtc ||
\t    !bridge->encoder->crtc->state)
\t\treturn false;
\tcrtc = bridge->encoder->crtc;
\treturn crtc->state->active && crtc->state->mode_changed;
}

static void dsi_mgr_bridge_pre_enable(struct drm_bridge *bridge)
{"""

    if anchor_pre not in src:
        sys.exit(f"anchor_pre not found in {p}")
    src = src.replace(anchor_pre, helper_and_pre, 1)

    old_pre_body = """\tDBG("id=%d", id);

\t/* Do nothing with the host if it is slave-DSI in case of bonded DSI */
\tif (is_bonded_dsi && !IS_MASTER_DSI_LINK(id))
\t\treturn;

\tret = dsi_mgr_bridge_power_on(bridge);"""

    new_pre_body = """\tDBG("id=%d", id);

\tif (id < DSI_MAX && dsi_seamless_skip[id]) {
\t\tdsi_seamless_skip[id] = false;
\t\treturn;
\t}

\t/* Do nothing with the host if it is slave-DSI in case of bonded DSI */
\tif (is_bonded_dsi && !IS_MASTER_DSI_LINK(id))
\t\treturn;

\tret = dsi_mgr_bridge_power_on(bridge);"""

    if old_pre_body not in src:
        sys.exit(f"old_pre_body not found in {p}")
    src = src.replace(old_pre_body, new_pre_body, 1)

    old_post_body = """\t/*
\t * Do nothing with the host if it is slave-DSI in case of bonded DSI.
\t * It is safe to call dsi_mgr_phy_disable() here because a single PHY
\t * won't be diabled until both PHYs request disable.
\t */
\tif (is_bonded_dsi && !IS_MASTER_DSI_LINK(id))
\t\tgoto disable_phy;"""

    new_post_body = """\tif (id < DSI_MAX && dsi_mgr_is_seamless_switch(bridge, id)) {
\t\tdsi_seamless_skip[id] = true;
\t\treturn;
\t}
\tif (id < DSI_MAX)
\t\tdsi_seamless_skip[id] = false;

\t/*
\t * Do nothing with the host if it is slave-DSI in case of bonded DSI.
\t * It is safe to call dsi_mgr_phy_disable() here because a single PHY
\t * won't be diabled until both PHYs request disable.
\t */
\tif (is_bonded_dsi && !IS_MASTER_DSI_LINK(id))
\t\tgoto disable_phy;"""

    if old_post_body not in src:
        sys.exit(f"old_post_body not found in {p}")
    src = src.replace(old_post_body, new_post_body, 1)

    p.write_text(src)
    print(f"Patched seamless CMD-mode DSI switch in {p}")


if __name__ == "__main__":
    main()
