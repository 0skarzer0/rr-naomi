#!/usr/bin/env python3
"""unecm.py IN.ecm OUT.bin -- decoder for Neill Corlett's ECM format (regenerates EDC/ECC)."""
import sys

EDC = []
for i in range(256):
    e = i
    for _ in range(8):
        e = (e >> 1) ^ (0xD8018001 if e & 1 else 0)
    EDC.append(e)
F = [((i << 1) ^ (0x11D if i & 0x80 else 0)) & 0xFF for i in range(256)]
B = [0] * 256
for i in range(256):
    B[i ^ F[i]] = i


def edc(data, e=0):
    for b in data:
        e = (e >> 8) ^ EDC[(e ^ b) & 0xFF]
    return e


def ecc_block(s, base, major_count, minor_count, major_mult, minor_inc, dest):
    size = major_count * minor_count
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        a = b = 0
        for _ in range(minor_count):
            t = s[base + index]
            index += minor_inc
            if index >= size:
                index -= size
            a ^= t
            b ^= t
            a = F[a]
        a = B[F[a] ^ b]
        s[dest + major] = a
        s[dest + major + major_count] = a ^ b


def ecc(s, zeroaddr):
    saved = bytes(s[12:16])
    if zeroaddr:
        s[12:16] = b"\0\0\0\0"
    ecc_block(s, 0xC, 86, 24, 2, 86, 0x81C)
    ecc_block(s, 0xC, 52, 43, 86, 88, 0x8C8)
    if zeroaddr:
        s[12:16] = saved


def main():
    src = open(sys.argv[1], "rb").read()
    assert src[:4] == b"ECM\0", "not ECM"
    p = 4
    out = bytearray()
    sync = b"\x00" + b"\xff" * 10 + b"\x00"
    while True:
        c = src[p]; p += 1
        typ = c & 3
        num = (c >> 2) & 0x1F
        bits = 5
        while c & 0x80:
            c = src[p]; p += 1
            num |= (c & 0x7F) << bits
            bits += 7
        if num == 0xFFFFFFFF:
            break
        num += 1
        for _ in range(num if typ else 1):
            if typ == 0:
                out += src[p:p + num]; p += num
            elif typ == 1:
                s = bytearray(2352)
                s[0:12] = sync
                s[12:15] = src[p:p + 3]; p += 3
                s[15] = 1
                s[16:16 + 0x800] = src[p:p + 0x800]; p += 0x800
                s[0x810:0x814] = edc(s[0:0x810]).to_bytes(4, "little")
                ecc(s, False)
                out += s
            elif typ == 2:
                s = bytearray(2352)
                s[0x14:0x14 + 0x804] = src[p:p + 0x804]; p += 0x804
                s[0x10:0x14] = s[0x14:0x18]
                s[0x818:0x81C] = edc(s[0x10:0x818]).to_bytes(4, "little")
                ecc(s, True)
                out += s[0x10:]
            else:
                s = bytearray(2352)
                s[0x14:0x14 + 0x918] = src[p:p + 0x918]; p += 0x918
                s[0x10:0x14] = s[0x14:0x18]
                s[0x92C:0x930] = edc(s[0x10:0x92C]).to_bytes(4, "little")
                out += s[0x10:]
    want = int.from_bytes(src[p:p + 4], "little")
    got = edc(out)
    open(sys.argv[2], "wb").write(out)
    print(f"{len(out)} bytes, {len(out) // 2352} sectors, EDC {'OK' if want == got else 'MISMATCH'}")


main()
