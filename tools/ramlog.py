#!/usr/bin/env python3
"""ramlog.py RAM.bin : print the port's log ring (port/main.c, "RRLOG!!") from a dump of the 32 MB of RAM."""
import struct, sys

ram = open(sys.argv[1], "rb").read()
i = ram.find(b"RRLOG!!\0")
if i < 0:
    sys.exit("no RRLOG ring in the dump")
pos, = struct.unpack_from("<I", ram, i + 8)
size = 0x10000
text = ram[i + 12:i + 12 + size]
if pos > size:
    k = pos % size
    text = text[k:] + text[:k]
else:
    text = text[:pos]
print(f"(ring at RAM +0x{i:X}, {pos} bytes written)")
sys.stdout.write(text.decode("latin-1"))
