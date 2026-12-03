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

static inline void *HOST(u32 a, int write)
{
    u32 top = a >> 24;
    if (top == 0x8C || top == 0x8D || top == 0x0C || top == 0x0D || top == 0xAC || top == 0xAD)
        return (void *)(uintptr_t)a;
    {
        u32 p = a & 0x1FFFFFFF;
        if (p < 0x200000) return psx_ram + p;
        if (p >= 0x1F800000 && p < 0x1F800400) return rr_spad + (p & 0x3FF);
    }
    return rt_bad(a, write);
}
static inline u32 LW(u32 a) { u32 v; __builtin_memcpy(&v, HOST(a, 0), 4); return v; }
static inline u32 LH(u32 a) { u16 v; __builtin_memcpy(&v, HOST(a, 0), 2); return v; }
static inline u32 LB(u32 a) { return *(u8 *)HOST(a, 0); }
static inline void SW(u32 a, u32 v) { __builtin_memcpy(HOST(a, 1), &v, 4); }
static inline void SH(u32 a, u32 v) { u16 h = (u16)v; __builtin_memcpy(HOST(a, 1), &h, 2); }
static inline void SB(u32 a, u32 v) { *(u8 *)HOST(a, 1) = (u8)v; }

/* A PlayStation address (from a constant of the original code) as an SH-4 pointer; SH-4 addresses unchanged. */
static inline void *PTR(u32 a) { return HOST(a, 0); }
#endif
