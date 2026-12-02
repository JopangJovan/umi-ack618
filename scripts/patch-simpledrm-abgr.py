#!/usr/bin/env python3
"""
Enable DRM_FORMAT_ABGR8888 / DRM_FORMAT_XBGR8888 (Android SurfaceFlinger RGBA_8888)
on Linux 6.18 simpledrm (drm_sysfb) + drm_fb_blit().
"""
import sys, os

if len(sys.argv) != 2:
    sys.exit("Usage: patch-simpledrm-abgr.py <kernel_src>")

src = sys.argv[1]

# 1. Bump DRM_SYSFB_PLANE_NFORMATS from +1 to +3 in drm_sysfb_helper.h
hdr = os.path.join(src, "drivers/gpu/drm/sysfb/drm_sysfb_helper.h")
with open(hdr) as f:
    txt = f.read()
if "((_num_native) + 3)" not in txt:
    old = "#define DRM_SYSFB_PLANE_NFORMATS(_num_native) \\\n\t((_num_native) + 1)"
    new = "#define DRM_SYSFB_PLANE_NFORMATS(_num_native) \\\n\t((_num_native) + 3)"
    assert old in txt, f"DRM_SYSFB_PLANE_NFORMATS not found in {hdr}"
    txt = txt.replace(old, new, 1)
    with open(hdr, "w") as f:
        f.write(txt)
    print(f"Patched {hdr}: DRM_SYSFB_PLANE_NFORMATS +3")
else:
    print(f"Already patched: {hdr}")

# 2. Add DRM_FORMAT_ABGR8888 and DRM_FORMAT_XBGR8888 to extra_fourccs in drm_sysfb_modeset.c
ms = os.path.join(src, "drivers/gpu/drm/sysfb/drm_sysfb_modeset.c")
with open(ms) as f:
    txt = f.read()
if "DRM_FORMAT_ABGR8888,\n\t\tDRM_FORMAT_XBGR8888," not in txt:
    old = "\tstatic const u32 extra_fourccs[] = {\n\t\tDRM_FORMAT_XRGB8888,\n\t};"
    new = (
        "\tstatic const u32 extra_fourccs[] = {\n"
        "\t\tDRM_FORMAT_XRGB8888,\n"
        "\t\tDRM_FORMAT_ABGR8888,\n"
        "\t\tDRM_FORMAT_XBGR8888,\n"
        "\t};"
    )
    assert old in txt, f"extra_fourccs not found in {ms}"
    txt = txt.replace(old, new, 1)
    with open(ms, "w") as f:
        f.write(txt)
    print(f"Patched {ms}: added ABGR8888/XBGR8888 to extra_fourccs")
else:
    print(f"Already patched: {ms}")

# 3. Handle ABGR8888/XBGR8888 -> ARGB8888/XRGB8888 in drm_fb_blit()
fh = os.path.join(src, "drivers/gpu/drm/drm_format_helper.c")
with open(fh) as f:
    txt = f.read()
marker = "/* umi-ack618: ABGR8888/XBGR8888 -> ARGB8888/XRGB8888 */"
if marker not in txt:
    old = "\t} else if (fb_format == DRM_FORMAT_XRGB8888) {"
    new = (
        f"\t{marker}\n"
        "\t} else if (fb_format == DRM_FORMAT_ABGR8888 || fb_format == DRM_FORMAT_XBGR8888) {\n"
        "\t\tif (dst_format == DRM_FORMAT_ARGB8888 || dst_format == DRM_FORMAT_XRGB8888) {\n"
        "\t\t\tdrm_fb_xrgb8888_to_abgr8888(dst, dst_pitch, src, fb, clip, state);\n"
        "\t\t\treturn 0;\n"
        "\t\t}\n"
        "\t} else if (fb_format == DRM_FORMAT_XRGB8888) {"
    )
    assert old in txt, f"drm_fb_blit anchor not found in {fh}"
    txt = txt.replace(old, new, 1)
    with open(fh, "w") as f:
        f.write(txt)
    print(f"Patched {fh}: added ABGR8888/XBGR8888 -> ARGB8888/XRGB8888 in drm_fb_blit")
else:
    print(f"Already patched: {fh}")
