/*
 * rr_save.c - what is unlocked, and the game's save in the VMU.
 *
 * Unlocked from the start (the user's wish, 2026-12-03), with the game's own variables (rr-decomp):
 * - the 8 extra cars, Galaxian's prize: the car select's count D_80173300, which func_8001F0FC sets to 12 when the
 *   Galaxian of the loading screen was cleared (D_801D35C8) and to 4 otherwise. A 4 becomes 12.
 * - the black car, the Time Trial's prize (func_8001483C): D_801D77D8 = 1. The car select goes from car
 *   -D_801D77D8 (the black one is -1) to D_80173300 - 1 (func_8001E470).
 * Written every frame (as a cheat code would: the game sets both again at boot and in the car select).
 *
 * The save: the PlayStation version writes 232 bytes to the memory card (records, best laps, courses won, options:
 * func_800314BC fills them, func_80031668 puts them back), from menus the port never shows (the card's BIOS calls are
 * stubs, rr_sys.c). Here the same 232 bytes go to RIDGERCR.SAV in the VMU (the one dc2naomi's resident emulates; on
 * the Raspberry, the game's .vmu): read at the first frame (main has already set the defaults, func_800121F4), and
 * written by a thread 2 s after they last changed.
 */
#include <kos.h>
#include <dc/vmufs.h>
#include <dc/vmu_pkg.h>
#include "rr.h"

#define SAVE_FILE "RIDGERCR.SAV"
#define SAVE_SIZE 232                     /* E3 e[6]; s32 a[2][2][4], b[2][2][4]; s16 h[16] */
#define H9 (200 + 9 * 2)                  /* offsets of h[9] and h[13] */
#define H13 (200 + 13 * 2)

void func_800314BC(void *sv);             /* the game's data -> the save */
void func_80031668(void *sv);             /* the save -> the game's data */

static uint32_t last[64], pend[64];       /* 256 bytes, aligned for the game's s32 */
static volatile int dirty, started;
static volatile uint64_t dirty_ms;
int rr_save_writes, rr_save_fails;

static maple_device_t *vmu_dev(void)
{
    return maple_enum_type(0, MAPLE_FUNC_MEMCARD);
}

static void icon(vmu_pkg_t *pkg, uint8_t *ic)
{
    int x, y;
    memset(pkg->icon_pal, 0, sizeof(pkg->icon_pal));
    pkg->icon_pal[0] = 0xF000;            /* black */
    pkg->icon_pal[1] = 0xFF22;            /* red */
    pkg->icon_pal[2] = 0xFFFF;            /* white */
    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x += 2) {
            int c[2], k;
            for (k = 0; k < 2; k++) {
                int px = x + k;
                /* a red stripe across, white checks under it: a racing flag */
                c[k] = (y >= 8 && y < 14) ? 1 : (y >= 18 && y < 30) ? (((px >> 2) ^ (y >> 2)) & 1) * 2 : 0;
            }
            ic[y * 16 + x / 2] = (uint8_t) (c[0] << 4 | c[1]);
        }
}

static void save_now(void)
{
    static uint32_t snap[64];
    static uint8_t ic[512];
    maple_device_t *dev = vmu_dev();
    vmu_pkg_t pkg;
    uint8_t *out = NULL;
    int outsize = 0, old;

    if (dev == NULL) {
        rr_save_fails++;
        return;
    }
    old = irq_disable();
    memcpy(snap, pend, SAVE_SIZE);
    irq_restore(old);
    memset(&pkg, 0, sizeof(pkg));
    strcpy(pkg.desc_short, "RIDGE RACER");
    strcpy(pkg.desc_long, "RIDGE RACER (NAOMI) RECORDS");
    strcpy(pkg.app_id, "rr-naomi");
    pkg.icon_cnt = 1;
    pkg.eyecatch_type = VMUPKG_EC_NONE;
    icon(&pkg, ic);
    pkg.icon_data = ic;
    pkg.data_len = SAVE_SIZE;
    pkg.data = (const uint8_t *) snap;
    if (vmu_pkg_build(&pkg, &out, &outsize) < 0 || out == NULL) {
        rr_save_fails++;
        return;
    }
    if (vmufs_write(dev, SAVE_FILE, out, outsize, VMUFS_OVERWRITE) < 0) {
        rr_save_fails++;
        rr_log("rr: save: VMU write failed (%d blocks free)\n", vmufs_free_blocks(dev));
    } else {
        rr_save_writes++;
        rr_log("rr: save: written to the VMU (%d bytes)\n", outsize);
    }
    free(out);
}

static void *thread(void *p)
{
    (void) p;
    for (;;) {
        thd_sleep(500);
        if (dirty && timer_ms_gettime64() - dirty_ms >= 2000) {
            dirty = 0;
            save_now();
        }
    }
    return NULL;
}

static void load(void)
{
    maple_device_t *dev = vmu_dev();
    void *data = NULL;
    int dsize = 0;

    if (dev != NULL && vmufs_read(dev, SAVE_FILE, &data, &dsize) == 0 && data != NULL) {
        vmu_pkg_t pkg;
        if (vmu_pkg_parse(data, (size_t) dsize, &pkg) == 0 && pkg.data_len == SAVE_SIZE) {
            memcpy(pend, pkg.data, SAVE_SIZE);
            func_80031668(pend);
            rr_log("rr: save: loaded from the VMU\n");
        } else
            rr_log("rr: save: " SAVE_FILE " in the VMU not understood: ignored\n");
        free(data);
    } else
        rr_log(dev ? "rr: save: none in the VMU yet\n" : "rr: save: no VMU: nothing will be kept\n");
    thd_create(true, thread, NULL);
}

/* once a frame, from DrawOTag */
void rr_save_frame(void)
{
    static uint32_t cur[64];
    int32_t *cars = rr_ptr(0x80173300);

    *(int16_t *) rr_ptr(0x801D77D8) = 1;  /* the black car */
    *(int16_t *) rr_ptr(0x801733C0) |= 0xF;   /* the 4 courses won: the 4 extra ones open (func_8001F0FC) */
#ifdef RR_TESTCAR
    *(int16_t *) rr_ptr(0x8007C25A) = RR_TESTCAR;         /* (test) the car chosen, always: -1 = the black one */
#endif
    if (*cars == 4)
        *cars = 12;                       /* Galaxian's 8 cars */
    if (!started) {
        started = 1;
        load();
        func_800314BC(last);
        return;
    }
    func_800314BC(cur);
    /* h[9]-h[12] (mirror, course, laps, car: what was last chosen) change with the attract demo too: kept with the
     * rest, but they do not start a write */
    if (memcmp(cur, last, H9) != 0 || memcmp((uint8_t *) cur + H13, (uint8_t *) last + H13, SAVE_SIZE - H13) != 0) {
        int old;
        memcpy(last, cur, SAVE_SIZE);
        old = irq_disable();
        memcpy(pend, cur, SAVE_SIZE);
        irq_restore(old);
        dirty_ms = timer_ms_gettime64();
        dirty = 1;
    }
}
