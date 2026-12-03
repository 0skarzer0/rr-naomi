#!/usr/bin/env python3
"""fixsrc.py SRC_DIR OUT_DIR -- mechanical changes to rr-decomp's src/fn/*.c so a modern GCC builds them for the SH-4.

1. `((T *)p)++` (cast as lvalue, an old GCC extension) -> RR_POSTINC(p, T).
2. Literal scratchpad addresses 0x1F800xxx -> (RR_SPAD + 0xxxx): the PlayStation's 1 KB of fast RAM becomes an
   array (port/include/rr_port.h), since 0x1F800000 means nothing on the SH-4.
Everything else is left as rr-decomp wrote it; hand changes go in decomp/rr-naomi.patch.
"""
import os
import re
import sys

src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
postinc = re.compile(r"\(\(\s*([A-Za-z_][A-Za-z_0-9 ]*?)\s*\*\s*\)\s*([A-Za-z_][A-Za-z_0-9]*)\s*\)\+\+")
spad = re.compile(r"0x1[Ff]800([0-9A-Fa-f]{3})\b")
n_inc = n_spad = 0
for name in sorted(os.listdir(src)):
    if not name.endswith(".c"):
        continue
    text = open(os.path.join(src, name), encoding="utf-8").read()
    text, a = postinc.subn(r"RR_POSTINC(\2, \1)", text)
    text, b = spad.subn(r"(RR_SPAD + 0x\1)", text)
    n_inc += a
    n_spad += b
    open(os.path.join(out, name), "w", encoding="utf-8").write(text)
print(f"fixsrc: {n_inc} cast increments, {n_spad} scratchpad addresses")
