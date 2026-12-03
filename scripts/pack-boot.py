#!/usr/bin/env python3
"""
Repack an Android boot v2 image with a new Image.gz, DTB, optional cmdline,
and optional ack618-setup.sh update inside the appended overlay.d CPIO.
NEVER flashes the device — writes a local .img for RAM-only `fastboot boot`.
"""
import argparse
import os
import struct
import sys


def align(n, p):
    return ((n + p - 1) // p) * p


def align4(n):
    return (n + 3) & ~3


def patch_overlay_cpio(cpio: bytes, replacements: dict) -> bytes:
    """Replace named files inside the last concatenated newc CPIO archive."""
    if not replacements:
        return cpio

    # Find the second CPIO (starts right after the first TRAILER!!! entry)
    first_trailer = cpio.find(b"TRAILER!!!")
    if first_trailer < 0:
        raise RuntimeError("No TRAILER!!! found in ramdisk CPIO")
    split_off = cpio.find(b"070701", first_trailer + 10)
    if split_off < 0:
        # Single CPIO archive
        split_off = 0

    out_cpio = bytearray(cpio[:split_off])
    pos = split_off
    found = set()
    while pos < len(cpio):
        idx = cpio.find(b"070701", pos)
        if idx < 0:
            break
        pos = idx
        h = cpio[pos : pos + 110]
        filesize = int(h[54:62], 16)
        namesize = int(h[94:102], 16)
        name_start = pos + 110
        name = cpio[name_start : name_start + namesize - 1].decode("utf-8", errors="replace")
        data_start = align4(name_start + namesize)
        data = cpio[data_start : data_start + filesize]
        next_pos = align4(data_start + filesize)

        if name in replacements:
            data = replacements[name]
            h = h[:54] + f"{len(data):08x}".encode() + h[62:]
            found.add(name)

        out_cpio.extend(h)
        out_cpio.extend(cpio[name_start : name_start + namesize])
        out_cpio.extend(b"\x00" * (align4(len(out_cpio)) - len(out_cpio)))
        out_cpio.extend(data)
        out_cpio.extend(b"\x00" * (align4(len(out_cpio)) - len(out_cpio)))
        pos = next_pos
        if name == "TRAILER!!!":
            break

    missing = set(replacements.keys()) - found
    if missing:
        raise RuntimeError(f"CPIO entries not found: {missing}")
    return bytes(out_cpio)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True, help="Base boot v2 image")
    ap.add_argument("--kernel", help="New Image.gz (optional)")
    ap.add_argument("--dtb", help="New DTB (optional)")
    ap.add_argument("--cmdline", help="Override full kernel cmdline (optional)")
    ap.add_argument("--setup-sh", help="Replace overlay.d/sbin/ack618-setup.sh from file")
    ap.add_argument("--init-rc", help="Replace overlay.d/init.ack618.rc from file")
    ap.add_argument("-o", "--out", required=True, help="Output boot image path")
    args = ap.parse_args()

    with open(args.base, "rb") as f:
        base = f.read()

    hdr = bytearray(base[:4096])
    assert hdr[:8] == b"ANDROID!", "Not an Android boot image"
    kern_sz, _, ramdisk_sz, _, _, _, _, page_sz, hdr_ver, _ = struct.unpack("<10I", hdr[8:48])
    _, _, hdr_sz, dtb_sz, _ = struct.unpack("<IQIIQ", hdr[1632:1660])
    assert hdr_ver == 2, f"Expected boot header v2, got v{hdr_ver}"

    kern_off = align(hdr_sz, page_sz)
    ramdisk_off = kern_off + align(kern_sz, page_sz)
    dtb_off = ramdisk_off + align(ramdisk_sz, page_sz)

    kern_bytes = open(args.kernel, "rb").read() if args.kernel else base[kern_off : kern_off + kern_sz]
    ramdisk_bytes = base[ramdisk_off : ramdisk_off + ramdisk_sz]
    dtb_bytes = open(args.dtb, "rb").read() if args.dtb else base[dtb_off : dtb_off + dtb_sz]

    repl = {}
    if args.setup_sh:
        repl["overlay.d/sbin/ack618-setup.sh"] = open(args.setup_sh, "rb").read()
    if args.init_rc:
        repl["overlay.d/init.ack618.rc"] = open(args.init_rc, "rb").read()
    if repl:
        ramdisk_bytes = patch_overlay_cpio(ramdisk_bytes, repl)

    if args.cmdline is not None:
        cmd_b = args.cmdline.encode("utf-8")
        assert len(cmd_b) < 512 + 1024, "Cmdline too long"
        c1 = cmd_b[:511]
        c2 = cmd_b[511:]
        hdr[64:576] = c1 + b"\x00" * (512 - len(c1))
        hdr[608:1632] = c2 + b"\x00" * (1024 - len(c2))

    struct.pack_into("<I", hdr, 8, len(kern_bytes))
    struct.pack_into("<I", hdr, 16, len(ramdisk_bytes))
    struct.pack_into("<I", hdr, 1648, len(dtb_bytes))

    with open(args.out, "wb") as f:
        f.write(hdr[:page_sz])
        f.write(kern_bytes + b"\x00" * (align(len(kern_bytes), page_sz) - len(kern_bytes)))
        f.write(ramdisk_bytes + b"\x00" * (align(len(ramdisk_bytes), page_sz) - len(ramdisk_bytes)))
        f.write(dtb_bytes + b"\x00" * (align(len(dtb_bytes), page_sz) - len(dtb_bytes)))

    print(
        f"Packed {args.out}: total={os.path.getsize(args.out)} "
        f"kern={len(kern_bytes)} ramdisk={len(ramdisk_bytes)} dtb={len(dtb_bytes)}"
    )


if __name__ == "__main__":
    main()
