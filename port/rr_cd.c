/*
 * rr_cd.c - libcd on the data track held in RAM (DATA.ISO: 2048-byte sectors, ISO9660).
 *
 * The game looks its eight files up (CdSearchFile), seeks (CdControl CdlSetloc) and reads whole files
 * (CdRead + CdReadSync). Positions are minute/second/sector in BCD, 150 sectors after the start of the disc.
 * The music is CD audio: CdGetToc2, CdControlF(CdlSeekP, track), CdControlB(CdlPlay / CdlPause / CdlStop), CdMix,
 * and CdReady for the end of a track: played by rr_music.c.
 */
#include <kos.h>
#include <string.h>
#include <ctype.h>
#include "rr.h"

static uint8_t *iso;
static uint32_t iso_sectors;
static uint32_t cur_lba;          /* CdlSetloc */
static int mus_track = -1;        /* CdlSeekP / CdlPlay */
static int mus_seek;              /* a CdlSeekP since the last CdlPlay: play from the start, else resume */
int rr_music_track = -1, rr_music_playing;

/* The audio tracks of SLPS-00001 start after the data track: positions for CdGetToc2. Lengths are not needed
 * for seeking: the game only seeks to the start of a track. */
#define NTRACKS 13

static uint8_t bcd(int v) { return (uint8_t) (((v / 10) << 4) | (v % 10)); }
static int unbcd(uint8_t b) { return (b >> 4) * 10 + (b & 15); }

static void lba_to_pos(uint32_t lba, uint8_t *pos)
{
    lba += 150;
    pos[0] = bcd(lba / (60 * 75));
    pos[1] = bcd((lba / 75) % 60);
    pos[2] = bcd(lba % 75);
}

static uint32_t pos_to_lba(const uint8_t *pos)
{
    return (uint32_t) (unbcd(pos[0]) * 60 * 75 + unbcd(pos[1]) * 75 + unbcd(pos[2])) - 150;
}

int rr_cd_init(const char *path)
{
    file_t f = fs_open(path, O_RDONLY);
    uint32_t size;

    if (f < 0)
        return -1;
    size = (uint32_t) fs_total(f);
    iso = malloc(size);
    if (iso == NULL || fs_read(f, iso, size) != (ssize_t) size) {
        fs_close(f);
        return -2;
    }
    fs_close(f);
    iso_sectors = size / 2048;
    if (iso_sectors < 17 || memcmp(iso + 16 * 2048 + 1, "CD001", 5) != 0)
        return -3;
    rr_log("rr: DATA.ISO, %lu sectors\n", (unsigned long) iso_sectors);
    return 0;
}

/* CdSearchFile(CdlFILE *fp, char *name): "\\MAP.RRM;1" in the root directory. */
static uint32_t psx_CdSearchFile(uint32_t fp_a, uint32_t name_a)
{
    uint8_t *fp = rr_ptr(fp_a);
    const char *want = rr_ptr(name_a);
    const uint8_t *root = iso + 16 * 2048 + 156;
    uint32_t lba, size, p;
    char w[32];
    int i;

    while (*want == '\\' || *want == '/')
        want++;
    for (i = 0; want[i] && want[i] != ';' && i < 31; i++)
        w[i] = (char) toupper((unsigned char) want[i]);
    w[i] = 0;
    memcpy(&lba, root + 2, 4);
    memcpy(&size, root + 10, 4);
    for (p = 0; p < size;) {
        const uint8_t *d = iso + lba * 2048 + p;
        uint32_t ext, sz;
        int nl = d[32];

        if (d[0] == 0) {
            p = (p / 2048 + 1) * 2048;
            continue;
        }
        if (nl >= (int) strlen(w) && memcmp(d + 33, w, strlen(w)) == 0 && (d[33 + strlen(w)] == ';' || nl == (int) strlen(w))) {
            memcpy(&ext, d + 2, 4);
            memcpy(&sz, d + 10, 4);
            lba_to_pos(ext, fp);
            fp[3] = 0;
            memcpy(fp + 4, &sz, 4);
            memset(fp + 8, 0, 12);      /* CdlFILE: pos[4], size, name[12] - 20 bytes, often an array on the stack */
            memcpy(fp + 8, want, strlen(want) < 11 ? strlen(want) : 11);
            rr_log("rr: CdSearchFile %s -> sector %lu, %lu bytes\n", w, (unsigned long) ext, (unsigned long) sz);
            return fp_a;
        }
        p += d[0];
    }
    rr_log("rr: CdSearchFile %s: not found\n", w);
    return 0;
}

static uint32_t cd_command(uint32_t com, uint32_t param_a)
{
    uint8_t *param = param_a ? rr_ptr(param_a) : NULL;

    switch (com) {
    case 0x02:                  /* CdlSetloc */
        if (param)
            cur_lba = pos_to_lba(param);
        break;
    case 0x16:                  /* CdlSeekP: the music track whose position the game took from CdGetToc2 */
        if (param) {
            uint32_t lba = pos_to_lba(param);
            mus_track = param[3] ? param[3] : -1;
            mus_seek = 1;
            rr_log("rr: CD seek audio %lu (track %d)\n", (unsigned long) lba, mus_track);
        }
        break;
    case 0x03:                  /* CdlPlay */
        if (mus_seek || !rr_music_playing) {
            rr_music_play(mus_track);
            rr_log("rr: CD play track %d\n", mus_track);
        } else {
            rr_music_pause(0);
        }
        mus_seek = 0;
        rr_music_track = mus_track;
        rr_music_playing = 1;
        break;
    case 0x08:                  /* CdlStop */
        rr_music_stop();
        rr_music_playing = 0;
        break;
    case 0x09:                  /* CdlPause */
        rr_music_pause(1);
        break;
    default:
        break;
    }
    return 1;
}

uint32_t psx_func_80053788(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a2; (void) a3; return psx_CdSearchFile(a0, a1); }
uint32_t psx_func_800534D8(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a0; (void) a1; (void) a2; (void) a3; return 1; } /* CdInit */
uint32_t psx_func_80051E30(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a2; (void) a3; return cd_command(a0 & 0xFF, a1); } /* CdControl */
uint32_t psx_func_80051EF0(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a2; (void) a3; return cd_command(a0 & 0xFF, a1); } /* CdControlB */
uint32_t psx_func_80051E94(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a2; (void) a3; return cd_command(a0 & 0xFF, a1); } /* CdControlF */
/* CdMix(CdlATV *vol): CD left to left, left to right, right to right, right to left (0x80 = full) */
uint32_t psx_func_800520CC(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    const uint8_t *v = rr_ptr(a0);
    (void) a1; (void) a2; (void) a3;
    rr_music_mix(v[0], v[1], v[2], v[3]);
    return 1;
}
uint32_t psx_func_80051C6C(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a0; (void) a1; (void) a2; (void) a3; return 2; } /* CdSync: CdlComplete */
/* CdReady(mode, result): CdlDataEnd (4) once when a track has ended (auto-pause), else no interrupt */
uint32_t psx_func_80051C8C(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    (void) a0; (void) a1; (void) a2; (void) a3;
    return rr_music_ended() ? 4 : 0;
}

/* CdRead(sectors, buf, mode): the whole read at once; CdReadSync then says 0 sectors left. */
uint32_t psx_func_80051F8C(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint32_t n = a0;
    (void) a2; (void) a3;
    rr_check("CdRead");
    if (cur_lba + n > iso_sectors) {
        rr_log("rr: CdRead past the end (%lu + %lu)\n", (unsigned long) cur_lba, (unsigned long) n);
        return 0;
    }
    memcpy(rr_ptr(a1), iso + cur_lba * 2048, n * 2048);
    rr_log("rr: CdRead %lu sectors from %lu to %08lX\n", (unsigned long) n, (unsigned long) cur_lba, (unsigned long) a1);
    rr_check("CdRead end");
    cur_lba += n;
    return 1;
}
uint32_t psx_func_80051CAC(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void) a0; (void) a1; (void) a2; (void) a3; return 0; } /* CdReadSync */

/* CdGetToc2(sess, CdlLOC *loc): one position per track. Only the starting track number matters to the game: the
 * port keeps it in the fourth byte (CdlLOC.track) so that CdlSeekP knows which track it is. */
uint32_t psx_func_80054264(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint8_t *loc = rr_ptr(a1);
    int t;
    (void) a0; (void) a2; (void) a3;
    for (t = 1; t <= NTRACKS; t++) {
        lba_to_pos(iso_sectors + 150 * (uint32_t) t + 10000 * (uint32_t) (t - 1), loc + 4 * t);
        loc[4 * t + 3] = (uint8_t) t;
    }
    memset(loc, 0, 4);
    return NTRACKS;
}
