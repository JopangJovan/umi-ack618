#!/usr/bin/env python3
"""Minimal, exact Android boot image v2 unpacker and repacker."""
import argparse
import hashlib
import json
import os
import struct
import sys

PAGE_ALIGN = lambda sz, pg: ((sz + pg - 1) // pg) * pg


def unpack(img_path, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    with open(img_path, "rb") as f:
        data = f.read()

    magic = data[:8]
    assert magic == b"ANDROID!", f"Bad magic: {magic!r}"
    (k_sz, k_addr, r_sz, r_addr, s_sz, s_addr, tags_addr,
     page_sz, hdr_ver, os_ver) = struct.unpack("<10I", data[8:48])
    assert hdr_ver == 2, f"Expected header version 2, got {hdr_ver}"
    name = data[48:64].split(b"\x00")[0].decode("utf-8", errors="replace")
    cmdline = data[64:576].split(b"\x00")[0].decode("utf-8", errors="replace")
    extra_cmd = data[608:1632].split(b"\x00")[0].decode("utf-8", errors="replace")
    rec_dtbo_sz, rec_dtbo_off, hdr_sz = struct.unpack("<IQI", data[1632:1648])
    dtb_sz, dtb_addr = struct.unpack("<IQ", data[1648:1660])

    off = page_sz
    kernel = data[off:off + k_sz]
    off += PAGE_ALIGN(k_sz, page_sz)
    ramdisk = data[off:off + r_sz]
    off += PAGE_ALIGN(r_sz, page_sz)
    second = data[off:off + s_sz]
    off += PAGE_ALIGN(s_sz, page_sz)
    rec_dtbo = data[off:off + rec_dtbo_sz]
    off += PAGE_ALIGN(rec_dtbo_sz, page_sz)
    dtb = data[off:off + dtb_sz]

    for fname, blob in [("kernel", kernel), ("ramdisk", ramdisk), ("dtb", dtb)]:
        with open(os.path.join(out_dir, fname), "wb") as f:
            f.write(blob)

    meta = {
        "header_version": hdr_ver,
        "page_size": page_sz,
        "os_version": os_ver,
        "name": name,
        "cmdline": cmdline + extra_cmd,
        "kernel_addr": k_addr,
        "ramdisk_addr": r_addr,
        "second_addr": s_addr,
        "tags_addr": tags_addr,
        "dtb_addr": dtb_addr,
        "kernel_size": k_sz,
        "ramdisk_size": r_sz,
        "dtb_size": dtb_sz,
    }
    with open(os.path.join(out_dir, "header.json"), "w") as f:
        json.dump(meta, f, indent=2)
    print(f"Unpacked {img_path} -> {out_dir}")
    print(f"  kernel={k_sz}B ramdisk={r_sz}B dtb={dtb_sz}B")


def pack(meta_path, kernel_path, ramdisk_path, dtb_path, out_path, cmdline_override=None):
    with open(meta_path) as f:
        meta = json.load(f)
    with open(kernel_path, "rb") as f:
        kernel = f.read()
    with open(ramdisk_path, "rb") as f:
        ramdisk = f.read()
    with open(dtb_path, "rb") as f:
        dtb = f.read()

    page_sz = meta["page_size"]
    cmdline_full = cmdline_override if cmdline_override is not None else meta["cmdline"]
    cmd_bytes = cmdline_full.encode("utf-8")
    assert len(cmd_bytes) < 512 + 1024, "cmdline too long"
    cmd_part1 = cmd_bytes[:511].ljust(512, b"\x00")
    cmd_part2 = cmd_bytes[511:].ljust(1024, b"\x00")

    name_bytes = meta["name"].encode("utf-8")[:15].ljust(16, b"\x00")

    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, b"", b"", dtb):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    img_id = sha.digest().ljust(32, b"\x00")

    hdr = bytearray()
    hdr += b"ANDROID!"
    hdr += struct.pack(
        "<10I",
        len(kernel), meta["kernel_addr"],
        len(ramdisk), meta["ramdisk_addr"],
        0, meta["second_addr"],
        meta["tags_addr"],
        page_sz,
        2,
        meta["os_version"],
    )
    hdr += name_bytes
    hdr += cmd_part1
    hdr += img_id
    hdr += cmd_part2
    hdr += struct.pack("<IQI", 0, 0, 1660)
    hdr += struct.pack("<IQ", len(dtb), meta["dtb_addr"])
    assert len(hdr) == 1660

    def pad(b):
        rem = len(b) % page_sz
        return b if rem == 0 else b + b"\x00" * (page_sz - rem)

    out = pad(bytes(hdr)) + pad(kernel) + pad(ramdisk) + pad(dtb)
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out)
    print(f"Packed {out_path} ({len(out)} bytes)")
    print(f"  kernel={len(kernel)}B ramdisk={len(ramdisk)}B dtb={len(dtb)}B")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    u = sub.add_parser("unpack")
    u.add_argument("boot_img")
    u.add_argument("out_dir")
    p = sub.add_parser("pack")
    p.add_argument("--meta", required=True)
    p.add_argument("--kernel", required=True)
    p.add_argument("--ramdisk", required=True)
    p.add_argument("--dtb", required=True)
    p.add_argument("--cmdline", default=None)
    p.add_argument("-o", "--out", required=True)
    args = ap.parse_args()
    if args.cmd == "unpack":
        unpack(args.boot_img, args.out_dir)
    else:
        pack(args.meta, args.kernel, args.ramdisk, args.dtb, args.out, args.cmdline)
