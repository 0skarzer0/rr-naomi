/* Memory for the PsyQ code translated by tools/psyq2c.py (rr-decomp's recomp.py), on the SH-4.
 *
 * The translated code sees two kinds of addresses, which never overlap:
 *  - the PlayStation's, from the constants of the original code (lui %hi(D_xxx)): RAM 0x80000000-0x801FFFFF (and
 *    its KUSEG/KSEG1 mirrors), the scratchpad 0x1F800000. They are mapped onto psx_ram and rr_spad.
 *  - the SH-4's own (0x8C000000-0x8DFFFFFF, or 0x0C/0xAC), passed by the game's compiled C: used as they are.
 * Anything else (the PlayStation's hardware registers) is logged once and reads as 0: the functions that drive
 * hardware are written by hand, so such an access is a bug to find.
 */
#ifndef RT_H
#define RT_H
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

extern u8 psx_ram[0x200000];
extern u8 rr_spad[1024];
extern u32 g_sp;              /* the PlayStation stack, inside psx_ram (see psx_rt.c) */
extern u32 COP0[32];
u32 psx_syscall(u32, u32, u32, u32);
u32 psx_dispatch(u32, u32, u32, u32, u32, u32);
void *rt_bad(u32 a, int write);

#define CYCLES(n) do { } while (0)

#ifndef RR_NOMMU
/* The MMU maps the PlayStation's RAM at 0, the SH-4's RAM at 0x0C000000 and the scratchpad at 0x1F800000 (U0 area,
 * psx_rt.c: rr_mmu_init): an address of either kind, masked, is the pointer. */
static inline void *HOST(u32 a, int write) { (void)write; return (void *)(uintptr_t)(a & 0x1FFFFFFF); }
#else
static inline void *HOST(u32 a, int write)
{
    /* Two comparisons for the two common cases (it is in every access of the translated code). The SH-4's RAM is
       0x0C000000-0x0DFFFFFF in any of its mirrors (0x0C, 0x8C, 0xAC...): those of the PlayStation's RAM and
       scratchpad, under the same mask, are far below. */
    u32 p = a & 0x1FFFFFFF;
    if (p < 0x200000) return psx_ram + p;
    if (p - 0x0C000000u < 0x02000000u) return (void *)(uintptr_t)a;
    if (p - 0x1F800000u < 0x400u) return rr_spad + (p & 0x3FF);
    return rt_bad(a, write);
}
#endif
/* lw/lh/sw/sh are always aligned on the PlayStation (a misaligned one is an exception there), and the translated
 * code has no lwl/lwr: plain SH-4 loads and stores. (Through memcpy, GCC made byte accesses of them, since the
 * pointer's alignment is unknown: four loads and shifts per word, a good part of a frame on the board.)
 * RR_ALIGNCHK=1 bash build_rr.sh logs any misaligned one instead (the SH-4 would stop on it). */
typedef u32 __attribute__((may_alias)) u32_a;
typedef u16 __attribute__((may_alias)) u16_a;
#ifdef RR_ALIGNCHK
#define ALIGNED(a, n, w) ((a) & ((n) - 1) ? (rt_bad(a, w), 0) : 1)
#else
#define ALIGNED(a, n, w) 1
#endif
static inline u32 LW(u32 a) { return ALIGNED(a, 4, 0) ? *(u32_a *)HOST(a, 0) : 0; }
static inline u32 LH(u32 a) { return ALIGNED(a, 2, 0) ? *(u16_a *)HOST(a, 0) : 0; }
static inline u32 LB(u32 a) { return *(u8 *)HOST(a, 0); }
static inline void SW(u32 a, u32 v) { if (ALIGNED(a, 4, 1)) *(u32_a *)HOST(a, 1) = v; }
static inline void SH(u32 a, u32 v) { if (ALIGNED(a, 2, 1)) *(u16_a *)HOST(a, 1) = (u16)v; }
static inline void SB(u32 a, u32 v) { *(u8 *)HOST(a, 1) = (u8)v; }

/* A PlayStation address (from a constant of the original code) as an SH-4 pointer; SH-4 addresses unchanged. */
static inline void *PTR(u32 a) { return HOST(a, 0); }
#endif
