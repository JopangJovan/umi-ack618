#!/usr/bin/env python3
"""Bind each DPU cursor plane exclusively to its paired CRTC.

_dpu_kms_drm_obj_init() initializes cursor_planes[] up to max_crtc_count and
assigns cursor_planes[i] to crtc i via dpu_crtc_init(), yet passes
((1UL << max_crtc_count) - 1) as possible_crtcs for every cursor plane. When a
second SSPP cursor plane exists, hwc3-drm sees two cursor planes matching CRTC 0
and logs "Encountered multiple cursor planes for CRTC 89" on every commit.
"""
import sys
from pathlib import Path


def main():
    p = Path(sys.argv[1])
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


if __name__ == "__main__":
    main()
