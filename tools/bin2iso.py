#!/usr/bin/env python3
"""bin2iso.py TRACK.bin OUT.iso [EXTRACT_DIR] -- MODE2/2352 -> 2048-byte ISO, list (and extract) ISO9660 files."""
import os, sys

raw = open(sys.argv[1], "rb").read()
n = len(raw) // 2352
iso = bytearray()
for i in range(n):
    s = raw[i * 2352:(i + 1) * 2352]
    mode = s[15]
    iso += s[16:16 + 2048] if mode == 1 else s[24:24 + 2048]
open(sys.argv[2], "wb").write(iso)
out = sys.argv[3] if len(sys.argv) > 3 else None


def walk(lba, size, path):
    d = iso[lba * 2048: lba * 2048 + size]
    p = 0
    while p < len(d):
        l = d[p]
        if l == 0:
            p = (p // 2048 + 1) * 2048
            continue
        ext = int.from_bytes(d[p + 2:p + 6], "little")
        sz = int.from_bytes(d[p + 10:p + 14], "little")
        fl = d[p + 25]
        nl = d[p + 32]
        name = d[p + 33:p + 33 + nl].decode("ascii", "replace")
        p += l
        if name in ("\x00", "\x01"):
            continue
        full = path + "/" + name.split(";")[0]
        if fl & 2:
            walk(ext, sz, full)
        else:
            print(f"{ext:6d} {sz:9d} {full}")
            if out:
                dst = os.path.join(out, full.lstrip("/"))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                open(dst, "wb").write(iso[ext * 2048: ext * 2048 + sz])


pvd = iso[16 * 2048:17 * 2048]
assert pvd[1:6] == b"CD001"
print("volume:", pvd[40:72].decode().strip())
root = pvd[156:156 + 34]
walk(int.from_bytes(root[2:6], "little"), int.from_bytes(root[10:14], "little"), "")
