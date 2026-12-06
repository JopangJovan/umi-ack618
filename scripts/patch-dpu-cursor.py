#!/usr/bin/env python3
"""Bind each DPU cursor plane exclusively to its paired CRTC.

1) _dpu_kms_drm_obj_init() in dpu_kms.c passes ((1UL << max_crtc_count) - 1) for
   every cursor plane even though cursor_planes[i] is paired 1:1 with crtc i.
2) dpu_plane_init_common() in dpu_plane.c accepts possible_crtcs yet hardcodes
   0xff in drmm_universal_plane_alloc(), throwing away the caller's bitmask.
When SM8250 exposes 2 cursor SSPPs, hwc3-drm sees two cursor planes on CRTC 0
and logs "Encountered multiple cursor planes for CRTC 89" on every frame.
"""
import sys
from pathlib import Path


def patch_dpu_kms(p: Path) -> None:
    src = p.read_text()
    if "plane_possible_crtcs" in src:
        print(f"Already patched: {p}")
        return

    old_decl = "\t\tenum drm_plane_type type;\n"
    new_decl = (
        "\t\tenum drm_plane_type type;\n"
        "\t\tunsigned long plane_possible_crtcs;\n"
    )
    if old_decl not in src:
        sys.exit(f"plane type decl anchor not found in {p}")
    src = src.replace(old_decl, new_decl, 1)

    old_init = (
        "\t\tif (dpu_use_virtual_planes)\n"
        "\t\t\tplane = dpu_plane_init_virtual(dev, type, (1UL << max_crtc_count) - 1);\n"
        "\t\telse\n"
        "\t\t\tplane = dpu_plane_init(dev, catalog->sspp[i].id, type,\n"
        "\t\t\t\t\t       (1UL << max_crtc_count) - 1);\n"
    )
    new_init = (
        "\t\tplane_possible_crtcs = (type == DRM_PLANE_TYPE_CURSOR) ?\n"
        "\t\t\tBIT(cursor_planes_idx) : ((1UL << max_crtc_count) - 1);\n\n"
        "\t\tif (dpu_use_virtual_planes)\n"
        "\t\t\tplane = dpu_plane_init_virtual(dev, type, plane_possible_crtcs);\n"
        "\t\telse\n"
        "\t\t\tplane = dpu_plane_init(dev, catalog->sspp[i].id, type,\n"
        "\t\t\t\t\t       plane_possible_crtcs);\n"
    )
    if old_init not in src:
        sys.exit(f"cursor plane init anchor not found in {p}")

    p.write_text(src.replace(old_init, new_init, 1))
    print(f"Patched per-CRTC cursor plane_possible_crtcs in {p}")


def patch_dpu_plane(p: Path) -> None:
    src = p.read_text()
    new = (
        "\tpdpu = drmm_universal_plane_alloc(dev, struct dpu_plane, base,\n"
        "\t\t\t\tpossible_crtcs, &dpu_plane_funcs,\n"
    )
    if new in src:
        print(f"Already patched: {p}")
        return

    old = (
        "\tpdpu = drmm_universal_plane_alloc(dev, struct dpu_plane, base,\n"
        "\t\t\t\t0xff, &dpu_plane_funcs,\n"
    )
    if old not in src:
        sys.exit(f"drmm_universal_plane_alloc 0xff anchor not found in {p}")

    p.write_text(src.replace(old, new, 1))
    print(f"Patched possible_crtcs forwarding in {p}")


def main():
    if len(sys.argv) < 3:
        sys.exit(f"Usage: {sys.argv[0]} <dpu_kms.c> <dpu_plane.c>")
    patch_dpu_kms(Path(sys.argv[1]))
    patch_dpu_plane(Path(sys.argv[2]))


if __name__ == "__main__":
    main()
