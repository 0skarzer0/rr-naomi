#!/usr/bin/env python3
"""psyq2c.py DECOMP_DIR NEEDED.txt HANDWRITTEN.txt OUT.c [--ptrs PSYQ_PTRS.txt] [--report]

The PsyQ library functions the game calls that only compute (the GTE, building primitives, AddPrim, rsin...)
are translated mechanically from MIPS to C with rr-decomp's tools/recomp.py (kazuyette, MIT), the same
translator its native runtime uses. port/psyq/rt.h gives the translated code its memory: the PlayStation's
addresses (psx_ram, the scratchpad) and the SH-4's own, which never overlap.

Functions that drive hardware (GPU, CD, SPU, pads, BIOS) are not translated: they are written by hand in port/
and listed in HANDWRITTEN.txt with the same names. A needed function that reaches hardware and is not hand
written is an error, listed with the path that reaches it.

For every needed function a wrapper with the game's name is emitted (`AddPrim`, `func_80042E08`...): it takes
up to eight arguments the SH-4 way, puts the fifth and following on the PlayStation stack where the MIPS code
looks for them, and calls the translation.

PSYQ_PTRS.txt (from psxsyms.py) lists the data words that hold the address of a PsyQ function (the GPU's device
table, callbacks): psx_psyq_relocs[] gives psx_load_exe the SH-4 function for each, or a trap that logs the call of
a function the port does not have (on the SH-4 a PlayStation code address is the boot ROM: the board would restart).
"""
import os
import re
import sys

decomp, needed_path, hand_path, out_path = sys.argv[1:5]
report = "--report" in sys.argv
ptrs_path = sys.argv[sys.argv.index("--ptrs") + 1] if "--ptrs" in sys.argv else None
sys.path.insert(0, os.path.join(decomp, "tools"))
import recomp  # noqa: E402  (rr-decomp's translator)

exe = os.path.join(decomp, "PSX.EXE")
# The full listing of the native runtime (build/m0/asm, from tools/setup.py) names more of PsyQ than the matching
# build's asm/psyq.s; both are keyed by address here, and the listing is what gets translated.
m0 = os.path.join(decomp, "build/m0/asm")
m0_files = [os.path.join(m0, f) for f in sorted(os.listdir(m0)) if f.endswith(".s")]
recomp.load_symbols(*m0_files)
listing = {}
for f in m0_files:
    txt = open(f, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r"^glabel (\w+)$(.*?)^endlabel", txt, re.S | re.M):
        ins = re.findall(r"/\* [0-9A-F]+ ([0-9A-F]{8}) [0-9A-F]{8} \*/", m.group(2))
        if ins:
            listing[m.group(1)] = (int(ins[0], 16), len(ins))


# The matching build's names (rr.yaml / asm/psyq.s), by address.
psyq_addr = {}
txt = open(os.path.join(decomp, "asm/psyq.s"), encoding="utf-8", errors="replace").read()
for m in re.finditer(r"^glabel (\w+)$(.*?)^endlabel", txt, re.S | re.M):
    ins = re.search(r"/\* [0-9A-F]+ ([0-9A-F]{8}) [0-9A-F]{8} \*/", m.group(2))
    if ins:
        psyq_addr[m.group(1)] = int(ins.group(1), 16)


def resolve(name):
    """The game's name for a function (func_8004xxxx or a PsyQ name) -> the listing's name."""
    if name in listing:
        return name
    m = re.fullmatch(r"func_([0-9A-F]{8})", name)
    a = int(m.group(1), 16) if m else psyq_addr.get(name)
    if a is not None and a in recomp.SYMS:
        return recomp.SYMS[a]
    return name


LIBC = {"memcpy", "memmove", "memset", "__movmem_i4_even", "__sdivsi3_i4i", "rr_spad", "printf", "sprintf",
        "__stack_chk_guard", "__stack_chk_fail"}   # the last two only with RR_SSP
needed = [l.strip() for l in open(needed_path) if l.strip() and l.strip() not in LIBC and not l.startswith("#")]
alias = {n: resolve(n) for n in needed}   # game name -> listing name
hand = {l.split("#")[0].strip() for l in open(hand_path) if l.split("#")[0].strip()}

info = {}


def analyse(name):
    if name in info:
        return info[name]
    if name not in listing:
        info[name] = None
        return None
    a, c = listing[name]
    ws = recomp.words_from_exe(exe, a, c)
    calls, hw, why = set(), False, ""
    for i, w in enumerate(ws):
        op = w >> 26
        if op == 3:
            t = (a + 4 * i) & 0xF0000000 | ((w & 0x3FFFFFF) << 2)
            calls.add(recomp.SYMS.get(t, f"?{t:08X}"))
        if op == 15 and (w & 0xFFFF) in (0x1F80, 0xBF80, 0x9F80):
            hw, why = True, f"lui 0x{w & 0xFFFF:04X}"
        if op == 0 and (w & 63) == 0x0C:
            hw, why = True, "syscall"
        if op == 9 and (w >> 21) & 31 == 0 and (w & 0xFFFF) in (0xA0, 0xB0, 0xC0):
            hw, why = True, f"BIOS 0x{w & 0xFFFF:X}"
        if op == 16:
            why = why or "cop0"
    info[name] = dict(addr=a, n=c, words=ws, calls=calls, hw=hw, why=why)
    return info[name]


# Close over the call graph, stopping at hand-written functions.
todo, seen, problems = [alias[n] for n in needed], set(), []
order = []
parents = {}
while todo:
    nm = todo.pop()
    if nm in seen:
        continue
    seen.add(nm)
    if nm in hand:
        continue
    d = analyse(nm)
    if d is None:
        problems.append(f"{nm}: not found in psyq.s")
        continue
    order.append(nm)
    if d["hw"]:
        path, p = [nm], nm
        while p in parents:
            p = parents[p]
            path.append(p)
        problems.append(f"{nm} touches hardware ({d['why']}), reached by {' <- '.join(path)}")
    for c in d["calls"]:
        if c not in seen:
            parents.setdefault(c, nm)
            todo.append(c)

if report:
    print("names: " + ", ".join(f"{n}={alias[n]}" for n in needed if alias[n] != n))
if report or problems:
    for nm in sorted(order):
        d = info[nm]
        print(f"  {nm:24s} @{d['addr']:08X} {d['n']:4d} ins  calls {sorted(d['calls'])}{'  HW ' + d['why'] if d['hw'] else ''}")
    print(f"{len(order)} functions to translate, {len(hand & seen)} hand written")
if problems:
    print("\n".join("ERROR " + p for p in problems))
    sys.exit(1)

out = ["/* generated by tools/psyq2c.py with rr-decomp's tools/recomp.py -- do not edit */",
       '#include "rt.h"', '#include "gte.h"', "u32 psx_dispatch(u32, u32, u32, u32, u32, u32);"]
for nm in sorted(hand & seen):
    out.append(f"u32 psx_{nm}(u32, u32, u32, u32);")
for nm in sorted(order):
    d = info[nm]
    try:
        body = recomp.translate("psx_" + nm, d["addr"], d["words"])
    except recomp.Unsupported as e:
        sys.exit(f"ERROR {nm}: {e}")
    out.append(f"\n/* {nm} @ {d['addr']:08X}, {d['n']} instructions */")
    out.append(body)
# Entry points with the game's names (translated or hand written: the game calls both the same way). HOOKS: the
# game's calls go to the port's function instead, which may call the translated one (rr_subdiv: port/psyq/gte_fast.c).
HOOKS = {"func_80044098": "rr_subdiv"}
for nm in needed:
    out.append(f"u32 {nm}(u32 a0, u32 a1, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6, u32 a7)\n{{\n"
               f"    u32 v; g_sp -= 32; SW(g_sp + 16, a4); SW(g_sp + 20, a5); SW(g_sp + 24, a6); SW(g_sp + 28, a7);\n"
               f"    v = {HOOKS.get(nm, 'psx_' + alias[nm])}(a0, a1, a2, a3); g_sp += 32; return v;\n}}")
# PsyQ code addresses held in data.
if ptrs_path:
    by_addr = {info[nm]["addr"]: "psx_" + nm for nm in order}
    for nm in hand & seen:
        if nm in listing:
            by_addr.setdefault(listing[nm][0], "psx_" + nm)
    rel, traps = [], set()
    for line in open(ptrs_path):
        off, addr, name = line.split()
        a = int(addr, 16)
        fn = by_addr.get(a)
        if fn is None:
            fn = f"psx_trap_{a:08X}"
            if a not in traps:
                traps.add(a)
                out.append(f"static u32 {fn}(u32 a0, u32 a1, u32 a2, u32 a3)\n{{\n"
                           f"    (void)a0; (void)a1; (void)a2; (void)a3; rt_bad(0x{a:08X}u, 2); /* {name} */\n"
                           f"    return 0;\n}}")
        rel.append(f"    {{{off}, (void *){fn}}},  /* {name} */")
    out.append("const struct { u32 off; void *fn; } psx_psyq_relocs[] = {\n" + "\n".join(rel) + "\n};")
    out.append(f"const u32 psx_psyq_relocs_n = {len(rel)};")
    print(f"psyq2c: {len(rel)} PsyQ pointers in data, {len(traps)} to functions the port does not have")
# Indirect calls (jalr) of the translated code: a PlayStation address of a translated function, or an SH-4
# function pointer stored by the port.
out.append("u32 psx_dispatch(u32 a, u32 a0, u32 a1, u32 a2, u32 a3, u32 t1)\n{\n    (void)t1;\n    switch (a) {")
for nm in sorted(order):
    out.append(f"    case 0x{info[nm]['addr']:08X}u: return psx_{nm}(a0, a1, a2, a3);")
out.append("    }\n    if ((a >> 24) == 0x8C || (a >> 24) == 0x8D)\n"
           "        return ((u32 (*)(u32, u32, u32, u32))(uintptr_t)a)(a0, a1, a2, a3);\n"
           "    rt_bad(a, 2);\n    return 0;\n}")
open(out_path, "w").write("\n".join(out) + "\n")
print(f"psyq2c: {len(order)} functions translated, {len(needed)} entry points")
