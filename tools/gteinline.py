#!/usr/bin/env python3
"""gteinline.py M0_DIR OUT_DIR -- rr-decomp's software GTE (tools/m0/gte.c, gte.h), made inlinable.

The PsyQ code translated by psyq2c reaches the GTE through five functions: gte_read_data(reg), gte_write_data(reg, v),
gte_read_ctrl, gte_write_ctrl and gte_command(code), always with a constant reg or code (they come from the MIPS
instruction). As calls into another file each one is a real call and a switch; on the SH-4 that was most of the time
of a frame on the board. Here they become static always_inline functions in gte_impl.c, which gte.h includes, so the
compiler reduces each call to its own register or operation. The GTE's arithmetic is not changed.

OUT_DIR/gte.h replaces the five prototypes with `#include "gte_impl.c"`; OUT_DIR/gte_impl.c is gte.c with those
five functions static. Only the translated code (psyq.c) includes gte.h: it then holds the one GTE.
"""
import os
import re
import sys

m0, out = sys.argv[1], sys.argv[2]
h = open(os.path.join(m0, "gte.h"), encoding="utf-8").read()
c = open(os.path.join(m0, "gte.c"), encoding="utf-8").read()
FNS = ["gte_write_data", "gte_read_data", "gte_write_ctrl", "gte_read_ctrl", "gte_command"]
INL = "static inline __attribute__((always_inline)) "

protos = re.compile(r"^(void|u32) (" + "|".join(FNS) + r")\([^)]*\);\n", re.M)
h, n = protos.subn("", h)
assert n == len(FNS), f"gte.h: {n} prototypes found, {len(FNS)} expected"
h = h.replace("#endif", '#include "gte_impl.c"\n#endif')

c, n = re.subn(r"^(void|u32) (" + "|".join(FNS) + r")\(", lambda m: INL + m.group(0), c, flags=re.M)
assert n == len(FNS), f"gte.c: {n} definitions found, {len(FNS)} expected"

# The small helpers (flags, saturations, the register stacks), called a dozen times per operation with a constant
# register number: inline too (as calls they were a quarter of the GTE's time).
HELPERS = ["flag_end", "mac123", "mac0", "sat_ir", "sat_ir0", "sat_col", "sat_sz3", "sat_sxy",
           "push_sz", "push_sxy", "push_rgb", "gte_divide"]
c, n = re.subn(r"^static (void|s32|s16|u8|u16|u32) (" + "|".join(HELPERS) + r")\(",
               lambda m: "static inline __attribute__((always_inline)) " + m.group(0)[len("static "):], c, flags=re.M)
assert n == len(HELPERS), f"gte.c: {n} helpers found, {len(HELPERS)} expected"

# gte_divide: the leading zeros of SZ3 (as a 16-bit number) in four steps instead of a loop of up to 16 (the SH-4 has
# no clz instruction: __builtin_clz is a library call). Same z: SZ3 = 0 never gets there (h >= 0 = SZ3 * 2 returns).
LOOP = "for (z = 0; z < 16 && !((sz3 << z) & 0x8000); z++) { }"
assert c.count(LOOP) == 1, "gte_divide: leading-zero loop not found"
c = c.replace(LOOP, "{ u32 t = sz3; z = 0; if (t < 0x100) { z += 8; t <<= 8; } if (t < 0x1000) { z += 4; t <<= 4; } "
                    "if (t < 0x4000) { z += 2; t <<= 2; } if (t < 0x8000) z += 1; }")

# rtp, interp_far and mat_vec: 32-bit paths when the values allow it (port/psyq/gte_fast.c), the originals kept as the exact
# fallback. gte_write_ctrl keeps gte_rt_small up to date when the code loads the rotation matrix ...
for fn in ("rtp", "interp_far", "mat_vec"):
    c, n = re.subn(r"^static void %s\(" % fn, "static __attribute__((noinline, cold)) void %s_exact(" % fn, c, flags=re.M)
    assert n == 1, f"gte.c: {fn} not found"
c = c.replace("GTE gte;", "GTE gte;\nstatic int gte_rt_small;\nstatic inline void gte_rt_check(int);\n"
              "static void rtp(const s16 *, int, int, int);\n"
              "static void mat_vec(const s16 *, s16, s16, s16, s32, s32, s32, int, int);\n"
              "static void gte_m_check(void);\nstatic void interp_far(int, int, s32, s32, s32);", 1)
RT = "if (reg < 5) { gte.RT[reg * 2] = lo; if (reg * 2 + 1 < 9) gte.RT[reg * 2 + 1] = hi; return; }"
assert c.count(RT) == 1, "gte_write_ctrl: rotation matrix store not found"
c = c.replace(RT, RT.replace("return; }", "gte_rt_check(reg); return; }"))
# ... gte_llm_small and gte_lcm_small when it loads the light or colour matrix (mat_vec) ...
for mtx in ("LLM", "LCM"):
    ST = "gte.%s[i] = lo; if (i + 1 < 9) gte.%s[i + 1] = hi; return; }" % (mtx, mtx)
    assert c.count(ST) == 1, f"gte_write_ctrl: {mtx} store not found"
    c = c.replace(ST, ST.replace("return; }", "gte_m_check(); return; }"))
# ... and gte_rtp_ok / gte_of_small when it loads the translation or the screen offset.
for r, name in ((5, "TRX"), (6, "TRY"), (7, "TRZ"), (24, "OFX"), (25, "OFY")):
    CASE = "case %d:%s gte.%s = (s32)v; break;" % (r, " " if r < 10 else "", name)
    assert c.count(CASE) == 1, f"gte_write_ctrl: {name} store not found"
    c = c.replace(CASE, CASE.replace("break;", "gte_ok_update(); break;"))
c = c.replace("static inline void gte_rt_check(int);", "static inline void gte_rt_check(int);\n"
              "static inline void gte_ok_update(void);", 1)
fast = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "port", "psyq", "gte_fast.c"),
            encoding="utf-8").read()
# RTPT: the three vertices in one call (rtpt, gte_fast.c), the stacks written once in the common case.
RTPT = re.compile(r"case 0x30:\s*rtp\(gte\.VX0, gte\.VY0, gte\.VZ0, sf, lm, 0\);\s*"
                  r"rtp\(gte\.VX1, gte\.VY1, gte\.VZ1, sf, lm, 0\);\s*rtp\(gte\.VX2, gte\.VY2, gte\.VZ2, sf, lm, 1\);")
c, n = RTPT.subn("case 0x30: rtpt(sf, lm);", c)
assert n == 1, "gte_command: RTPT not found"
CMD = INL + "void gte_command(u32 code)"
assert c.count(CMD) == 1, "gte_command not found"
# RTPS: rtp with the vertex's address (gte_fast.c reads it with mac.w).
RTPS = "case 0x01: rtp(gte.VX0, gte.VY0, gte.VZ0, sf, lm, 1); break;"
assert c.count(RTPS) == 1, "gte_command: RTPS not found"
c = c.replace(RTPS, "case 0x01: rtp(&gte.VX0, sf, lm, 1); break;")
c = c.replace(CMD, "/* ---- port/psyq/gte_fast.c ---- */\n" + fast + "\n" + CMD)
c = c.replace('#include "gte.h"', "/* included by gte.h (tools/gteinline.py) */")

open(os.path.join(out, "gte.h"), "w", encoding="utf-8").write(h)
open(os.path.join(out, "gte_impl.c"), "w", encoding="utf-8").write(c)
print(f"gteinline: {len(FNS)} GTE entry points inline")
