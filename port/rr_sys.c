/*
 * rr_sys.c - the rest of what PsyQ did with the hardware: pads (as a neGcon), memory card (none yet), the parts of
 * libsnd with nothing to do (the voices are in rr_snd.c), the BIOS's C library and critical sections.
 */
#include <kos.h>
#include <string.h>
#include <stdio.h>
#include "rr.h"

typedef uint32_t u32;
#define ARGS u32 a0, u32 a1, u32 a2, u32 a3
#define UNUSED (void) a0; (void) a1; (void) a2; (void) a3

/* ---- pads: InitPAD(buf1, len1, buf2, len2), read by the game in func_8002E778 ----
 *
 * The port answers as a neGcon (type 0x23), the game's analogue controller: twist = steering, I = accelerate,
 * II = brake, L = the third analogue (as the game reads it), buttons active low. From the Dreamcast pad that the
 * resident of dc2naomi makes of the cabinet: stick X = wheel, right trigger = accelerator, left = brake. */
static uint8_t *pad_buf[2];

#define PSX_START 0x0800
#define PSX_UP 0x1000
#define PSX_RIGHT 0x2000
#define PSX_DOWN 0x4000
#define PSX_LEFT 0x8000
#define PSX_L2 0x0001
#define PSX_R2 0x0002
#define PSX_L1 0x0004
#define PSX_R1 0x0008
#define PSX_TRI 0x0010
#define PSX_CIRCLE 0x0020
#define PSX_CROSS 0x0040
#define PSX_SQUARE 0x0080

void rr_pad_poll(void)
{
    maple_device_t *dev;
    cont_state_t *st;
    uint16_t b = 0;
    uint8_t *rx = pad_buf[0];

    if (rx == NULL)
        return;
    dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    if (dev == NULL || (st = (cont_state_t *) maple_dev_status(dev)) == NULL) {
        rx[0] = 0xFF;
        return;
    }
    if (st->buttons & CONT_START) b |= PSX_START;
    if (st->buttons & CONT_DPAD_UP) b |= PSX_UP;
    if (st->buttons & CONT_DPAD_DOWN) b |= PSX_DOWN;
    if (st->buttons & CONT_DPAD_LEFT) b |= PSX_LEFT;
    if (st->buttons & CONT_DPAD_RIGHT) b |= PSX_RIGHT;
    if (st->buttons & CONT_A) b |= PSX_CIRCLE;     /* neGcon A */
    if (st->buttons & CONT_B) b |= PSX_TRI;        /* neGcon B */
    if (st->buttons & CONT_X) b |= PSX_R1;         /* neGcon R */
    b = (uint16_t) ~b;
    rx[0] = 0;
    rx[1] = 0x23;
    rx[2] = (uint8_t) (b >> 8);
    rx[3] = (uint8_t) b;
    {
        /* The game turns as much as twist - 128 beyond its dead zone, up to the maximum of its sensitivity setting
         * (func_8002E778: D_800771CC[D_801733D0], 25 by default; dead zone D_80074358[D_8012D0B0][0]): a neGcon is
         * only twisted that far. The wheel's whole travel is spread over that, with a dead zone of its own (the
         * centre of a wheel, or of Flycast's keyboard, is a few units off). */
        int x = st->joyx, dz = 8;
        int max = *(int16_t *) rr_ptr(0x800771CC + 2 * (uint32_t) *(int16_t *) rr_ptr(0x801733D0));
        int gdz = *(uint16_t *) rr_ptr(0x80074358 + 4 * (uint32_t) *(int16_t *) rr_ptr(0x8012D0B0));
        int t = x > dz ? x - dz : x < -dz ? x + dz : 0;

        t = t * max / (127 - dz);
        if (t > 0)
            t += gdz;
        else if (t < 0)
            t -= gdz;
        if (x >= 120)                               /* full lock still selects in the menus (>= 0xA3, < 0x5E) */
            t = 127;
        else if (x <= -120)
            t = -128;
        rx[4] = (uint8_t) (128 + (t > 127 ? 127 : t < -128 ? -128 : t));
    }
    rx[5] = (uint8_t) st->rtrig;                    /* I */
    rx[6] = (uint8_t) st->ltrig;                    /* II */
    rx[7] = (st->buttons & CONT_Y) ? 0xFF : 0;      /* L */
    if (pad_buf[1])
        pad_buf[1][0] = 0xFF;                       /* no second pad */
}

u32 psx_InitPAD2(ARGS) { pad_buf[0] = rr_ptr(a0); pad_buf[1] = rr_ptr(a2); memset(pad_buf[0], 0xFF, a1); memset(pad_buf[1], 0xFF, a3); return 1; }
u32 psx_StartPAD2(ARGS) { UNUSED; return 1; }

/* ---- memory card: none for now (open fails, as with no card inserted) ---- */
u32 psx_InitCARD2(ARGS) { UNUSED; return 1; }
u32 psx_StartCARD2(ARGS) { UNUSED; return 1; }
u32 psx__bu_init(ARGS) { UNUSED; return 1; }
u32 psx_bios_open(ARGS) { UNUSED; return (u32) -1; }
u32 psx_bios_read(ARGS) { UNUSED; return (u32) -1; }
u32 psx_bios_write(ARGS) { UNUSED; return (u32) -1; }
u32 psx_bios_close(ARGS) { UNUSED; return (u32) -1; }
u32 psx_bios_rename(ARGS) { UNUSED; return 0; }
u32 psx_bios_format(ARGS) { UNUSED; return 0; }
u32 psx_firstfile2(ARGS) { UNUSED; return 0; }
u32 psx_nextfile(ARGS) { UNUSED; return 0; }
u32 psx_bios_exit(ARGS) { UNUSED; rr_fatal("rr: exit()\n"); }
u32 psx_SetMem(ARGS) { UNUSED; return 0; }
u32 psx_EnterCriticalSection(ARGS) { UNUSED; return 1; }
u32 psx_ExitCriticalSection(ARGS) { UNUSED; return 1; }

/* ---- sound (libsnd / libspu): the rest ---- */
#define SND(name) u32 psx_##name(ARGS) { UNUSED; return 0; }
/* SsSetMVol, SsSetSerialAttr, SsSetSerialVol, SsUtReverbOff/On, SsUtSetReverbDepth/Type, SsSetTableSize,
 * SsSetTickMode, SsStart, SsSeqCalledTbyT: nothing to do (the voices are in rr_snd.c) */
SND(func_8004DF6C) SND(func_80051B24) SND(func_8004DFC4) SND(func_8004D3E0) SND(func_8004D3C0)
SND(func_8004D470) SND(func_8004D400) SND(func_8004D9B4) SND(func_8004DB58) SND(func_8004DC34) SND(func_8004E178)
u32 psx_func_8004C0B8(ARGS) { UNUSED; return 1; }   /* SsVabTransCompleted: done */

/* ---- the BIOS's C library, for the translated code (addresses through rr_ptr) ---- */
static uint32_t rand_next = 0x24040001;
u32 psx_rand(ARGS) { UNUSED; rand_next = rand_next * 0x41C64E6D + 0x3039; return (rand_next >> 16) & 0x7FFF; }
u32 psx_strcmp(ARGS) { UNUSED; return (u32) strcmp(rr_ptr(a0), rr_ptr(a1)); }
u32 psx_strncmp(ARGS) { UNUSED; return (u32) strncmp(rr_ptr(a0), rr_ptr(a1), a2); }
u32 psx_strcpy(ARGS) { UNUSED; strcpy(rr_ptr(a0), rr_ptr(a1)); return a0; }
u32 psx_strlen(ARGS) { UNUSED; return (u32) strlen(rr_ptr(a0)); }
u32 psx_memmove(ARGS) { UNUSED; memmove(rr_ptr(a0), rr_ptr(a1), a2); return a0; }
u32 psx_memchr(ARGS)
{
    uint8_t *p = rr_ptr(a0), *q;
    UNUSED;
    q = memchr(p, (int) a1, a2);
    return q ? a0 + (u32) (q - p) : 0;
}
u32 psx_printf(ARGS) { UNUSED; rr_log("rr: (PsyQ printf) %s", (const char *) rr_ptr(a0)); return 0; }
u32 psx_putchar(ARGS) { UNUSED; return a0; }
