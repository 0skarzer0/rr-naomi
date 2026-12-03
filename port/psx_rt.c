/*
 * psx_rt.c - the PlayStation's memory on the SH-4.
 *
 * psx_ram imitates the PlayStation's 2 MB of RAM: every data symbol of the game (D_80xxxxxx) is placed in it by
 * the link (work/gen/psx_syms.ld, tools/psxsyms.py), and at start-up PSX.EXE's image (rodata, data) is copied to
 * 0x10000 and its pointers rebased (work/gen/psx_relocs.c). The game's code is the compiled C, not the MIPS bytes
 * that also land in the array.
 *
 * psx_ram must lie in the first 16 MB of the SH-4's RAM: the ordering tables link primitives by the low 24 bits
 * of their address, as on the PlayStation, and the GPU code rebuilds the pointer with 0x8C000000 (rr_gpu.c).
 */
#include <kos.h>
#include <stdint.h>
#include <string.h>
#include "rr.h"

/* Aligned for the MMU's pages (rr_mmu_init): psx_ram on 1 MB; rr_spad on 16 KB, so that its page at 0x1F800000 and
 * its own address use the same lines of the 16 KB operand cache (the cache is indexed by the virtual address). */
uint8_t psx_ram[0x200000] __attribute__((aligned(0x100000)));
uint8_t rr_spad[1024] __attribute__((aligned(0x4000)));
uint32_t g_sp = 0x801FFF00;     /* the stack of the translated PsyQ code, at the top of the PlayStation's RAM */
uint32_t COP0[32];

extern const uint32_t psx_text_size;
extern const uint32_t psx_ram_relocs_n, psx_ram_relocs[];
extern const uint32_t psx_func_relocs_n;
extern const struct { uint32_t off; void *fn; } psx_func_relocs[];
extern const uint32_t psx_psyq_relocs_n;
extern const struct { uint32_t off; void *fn; } psx_psyq_relocs[];

void *rt_bad(uint32_t a, int write)
{
    static uint32_t scratch[4];
    static int count;

    if (count < 32) {
        rr_log("rr: %s of a bad address 0x%08lX (from %p)\n", write == 2 ? "call" : write ? "write" : "read",
               (unsigned long) a, __builtin_return_address(0));
        count++;
    }
    return scratch;
}

#ifndef RR_NOMMU
/* The SH-4's MMU, so that HOST() in psyq/rt.h is a single mask (a & 0x1FFFFFFF): every load and store of the
 * translated code went through two comparisons and a call, a third of a frame on the board. Fixed entries of the
 * UTLB (KallistiOS's mmu_page_map_static; nothing is ever paged), in the U0 area that only HOST's results use (the
 * rest of the program runs and reads in P1, which the MMU leaves alone):
 *   0x00000000-0x001FFFFF  psx_ram           (the PlayStation's RAM and its KSEG0/KSEG1 mirrors, once masked)
 *   0x0C000000-0x0DFFFFFF  the SH-4's RAM    (pointers handed over by the game's C, 0x8C... masked)
 *   0x1F800000-0x1F8003FF  rr_spad           (the scratchpad)
 * 35 entries, plus the two KallistiOS keeps for the store queues (with the MMU on they are translated too; sq.c
 * knows). Any other address (the PlayStation's hardware registers: no access to them in the whole attract demo)
 * stops with a TLB miss, where it used to be logged by rt_bad. RR_NOMMU=1 bash build_rr.sh: the old way. */
void rr_mmu_init(void)
{
    uint32_t ram = (uint32_t) (uintptr_t) psx_ram & 0x1FFFFFFF, i;

    mmu_init_basic();
    if (mmu_page_map_static(0x00000000, ram, PAGE_SIZE_1M, MMU_KERNEL_RDWR, true) ||
        mmu_page_map_static(0x00100000, ram + 0x100000, PAGE_SIZE_1M, MMU_KERNEL_RDWR, true) ||
        mmu_page_map_static(0x1F800000, (uint32_t) (uintptr_t) rr_spad & 0x1FFFFFFF, PAGE_SIZE_1K, MMU_KERNEL_RDWR,
                            true))
        rr_fatal("rr: MMU mapping refused\n");
    for (i = 0; i < 32; i++)
        if (mmu_page_map_static(0x0C000000 + (i << 20), 0x0C000000 + (i << 20), PAGE_SIZE_1M, MMU_KERNEL_RDWR, true))
            rr_fatal("rr: MMU mapping refused\n");
    rr_log("rr: MMU on (psx_ram at %p)\n", (void *) psx_ram);
}
#else
void rr_mmu_init(void) { }
#endif

uint32_t psx_syscall(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    rr_log("rr: syscall %lu\n", (unsigned long) a0);
    (void) a1; (void) a2; (void) a3;
    return 0;
}

int psx_load_exe(const void *exe, uint32_t size)
{
    const uint8_t *e = exe;
    uint32_t i, t_addr, t_size;

    if (size < 0x800 || memcmp(e, "PS-X EXE", 8) != 0)
        return -1;
    memcpy(&t_addr, e + 0x18, 4);
    memcpy(&t_size, e + 0x1C, 4);
    if (t_addr != 0x80010000 || t_size != psx_text_size || 0x800 + t_size > size)
        return -2;
    memset(psx_ram, 0, sizeof(psx_ram));
    memcpy(psx_ram + 0x10000, e + 0x800, t_size);
    for (i = 0; i < psx_ram_relocs_n; i++) {
        uint32_t *w = (uint32_t *) (psx_ram + psx_ram_relocs[i]);
        *w = (uint32_t) (uintptr_t) (psx_ram + (*w & 0x1FFFFF));
    }
    for (i = 0; i < psx_func_relocs_n; i++)
        *(uint32_t *) (psx_ram + psx_func_relocs[i].off) = (uint32_t) (uintptr_t) psx_func_relocs[i].fn;
    for (i = 0; i < psx_psyq_relocs_n; i++)
        *(uint32_t *) (psx_ram + psx_psyq_relocs[i].off) = (uint32_t) (uintptr_t) psx_psyq_relocs[i].fn;
    rr_log("rr: PSX.EXE in psx_ram (%p): %lu bytes, %lu RAM pointers, %lu function pointers\n", (void *) psx_ram,
           (unsigned long) t_size, (unsigned long) psx_ram_relocs_n, (unsigned long) psx_func_relocs_n);
    return 0;
}

#ifdef RR_CHECK
/* Debugging aid: a sample of the program's own code, checked from the PsyQ entry points (rr_check): the first one
 * that finds it changed is logged, with the place before it. */

static uint32_t chk_snap[256];
static const char *chk_last = "start";
static int chk_state;           /* 0 not armed, 1 armed, 2 already reported */

void rr_check(const char *where)
{
    const uint32_t *t = (const uint32_t *) 0x8c010000;
    uint32_t n = ((uint32_t) (uintptr_t) &_etext - 0x8c010000) / 4, i, step = n / 256;

    if (chk_state == 0) {
        for (i = 0; i < 256; i++)
            chk_snap[i] = t[i * step];
        chk_state = 1;
    } else if (chk_state == 1) {
        for (i = 0; i < 256; i++)
            if (t[i * step] != chk_snap[i]) {
                rr_log("rr: CODE CHANGED at %p, seen in %s (before: %s)\n", (void *) &t[i * step], where, chk_last);
                chk_state = 2;
                break;
            }
    }
    chk_last = where;
}
#endif
