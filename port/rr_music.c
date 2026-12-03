/*
 * rr_music.c - the CD audio, from MUSIC.BIN on the disc (tools/music.py: tracks 2-13 as IMA ADPCM, 22 050 Hz stereo,
 * one byte per frame).
 *
 * rr_cd.c passes on what the game asks of the CD drive: play a track from its start (CdlSeekP + CdlPlay), stop or
 * pause, and the volumes of CdMix (the game fades with it). In auto-pause mode the drive stops at the end of the
 * track and says so (CdlDataEnd): rr_music_ended() tells CdReady once, and the game decides what comes next.
 *
 * As in vr32x-naomi: a thread of its own reads the track ahead from the disc and fills a KallistiOS stream in direct
 * mode (the store queues write the sound RAM: the G2 DMA never ends on a NAOMI). The game's thread only leaves
 * requests; reading and decoding stay in the sound thread.
 */
#include <kos.h>
#include <dc/sound/stream.h>
#include <dc/spu.h>
#include "rr.h"

#define RATE 22050
#define RING 65536                  /* bytes of ADPCM read ahead (3 s), a power of 2 */
#define CHUNK 8192
#define STREAM_BYTES 8192           /* per channel: 4096 frames, 186 ms */

typedef struct { uint32_t track, off, frames, pad; } ent_t;
static ent_t tab[16];
static int ntab;
static file_t fd = -1;
static snd_stream_hnd_t stream = SND_STREAM_INVALID;

static volatile int req_track = -1, req_stop, ended, paused;
static volatile int gain[4] = { 128, 0, 128, 0 };   /* CdMix: L->L, L->R, R->R, R->L (128 = 1) */

static const ent_t *cur;            /* the rest belongs to the sound thread */
static uint8_t ring[RING];
static uint32_t rh, rt, rpos, dpos;
static int pl, il, pr, ir, reading;
int rr_music_underruns, rr_music_frames;

static const int16_t steps[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767 };
static const int8_t adj[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static inline int ima(int *pred, int *idx, int code)   /* the inverse of tools/adpcm.c */
{
    int step = steps[*idx], vp = step >> 3;
    if (code & 4) vp += step;
    if (code & 2) vp += step >> 1;
    if (code & 1) vp += step >> 2;
    *pred += code & 8 ? -vp : vp;
    if (*pred > 32767) *pred = 32767;
    if (*pred < -32768) *pred = -32768;
    *idx += adj[code];
    if (*idx < 0) *idx = 0;
    if (*idx > 88) *idx = 88;
    return *pred;
}

/* sound thread: requests, and reading ahead */
static void service(void)
{
    int t = req_track;
    if (req_stop) {
        req_stop = 0;
        cur = NULL;
    }
    if (t >= 0) {
        int i;
        req_track = -1;
        cur = NULL;
        for (i = 0; i < ntab; i++)
            if (tab[i].track == (uint32_t) t)
                cur = &tab[i];
        rh = rt = rpos = dpos = 0;
        pl = il = pr = ir = 0;
        reading = cur != NULL;
        if (!cur)
            rr_log("rr: music: no track %d in MUSIC.BIN\n", t);
    }
    while (cur && reading && RING - (rh - rt) >= CHUNK) {
        uint32_t n = cur->frames - rpos, at = rh & (RING - 1);
        if (n > CHUNK) n = CHUNK;
        if (n > RING - at) n = RING - at;
        if (fs_seek(fd, cur->off + rpos, SEEK_SET) < 0 || fs_read(fd, ring + at, n) != (ssize_t) n) {
            rr_log("rr: music: read error\n");
            reading = 0;
            break;
        }
        rh += n;
        rpos += n;
        if (rpos >= cur->frames)
            reading = 0;
    }
}

static size_t fill(snd_stream_hnd_t h, uintptr_t left, uintptr_t right, size_t req)
{
    static int16_t bl[4096] __attribute__((aligned(32))), br[4096] __attribute__((aligned(32)));
    unsigned n = req / 4, i;
    int gll = gain[0], glr = gain[1], grr = gain[2], grl = gain[3];
    int mix = !(gll == 128 && glr == 0 && grr == 128 && grl == 0);     /* CdMix other than straight through */
    (void) h;
    if (n > 4096)
        n = 4096;
    for (i = 0; i < n; i++) {
        int l = 0, r = 0, b;
        if (cur && dpos >= cur->frames) {
            cur = NULL;
            ended = 1;                  /* auto-pause: the drive stops at the end of the track */
        }
        if (paused) {
            /* CdlPause: silence, the place kept */
        } else if (cur && rh != rt) {
            b = ring[rt++ & (RING - 1)];
            dpos++;
            rr_music_frames++;
            l = ima(&pl, &il, b >> 4);
            r = ima(&pr, &ir, b & 15);
            if (mix) {
                int ol = (l * gll + r * grl) >> 7, or_ = (r * grr + l * glr) >> 7;
                l = ol > 32767 ? 32767 : ol < -32768 ? -32768 : ol;
                r = or_ > 32767 ? 32767 : or_ < -32768 ? -32768 : or_;
            }
        } else if (cur) {
            rr_music_underruns++;       /* the disc was late: silence, without losing the place */
        }
        bl[i] = (int16_t) l;
        br[i] = (int16_t) r;
    }
    spu_memload_sq(left & 0x1FFFFF, bl, n * 2);
    spu_memload_sq(right & 0x1FFFFF, br, n * 2);
    return n * 4;
}

static void *thread(void *p)
{
    (void) p;
    for (;;) {
        service();
        snd_stream_poll(stream);
        thd_sleep(10);
    }
    return NULL;
}

void rr_music_init(void)
{
    uint32_t hdr[2];
    fd = fs_open("/cd/MUSIC.BIN", O_RDONLY);
    if (fd < 0) {
        rr_log("rr: no MUSIC.BIN: no music\n");
        return;
    }
    if (fs_read(fd, hdr, 8) != 8 || hdr[0] != 0x554d5252 /* "RRMU" */ || hdr[1] > 16 ||
        fs_read(fd, tab, hdr[1] * sizeof(ent_t)) != (ssize_t) (hdr[1] * sizeof(ent_t))) {
        rr_log("rr: MUSIC.BIN is not valid: no music\n");
        fs_close(fd);
        fd = -1;
        return;
    }
    ntab = (int) hdr[1];
    if (snd_stream_init_ex(2, 0) < 0 || (stream = snd_stream_alloc(NULL, STREAM_BYTES)) == SND_STREAM_INVALID) {
        rr_log("rr: music: no sound stream\n");
        ntab = 0;
        return;
    }
    snd_stream_set_callback_direct(stream, fill);
    snd_stream_volume(stream, 255);
    snd_stream_start(stream, RATE, 1);
    thd_create(true, thread, NULL);
    rr_log("rr: music: %d tracks\n", ntab);
}

/* from the game's thread (rr_cd.c) */
void rr_music_play(int track)
{
    ended = 0;
    paused = 0;
    req_track = track;
}

void rr_music_pause(int on)
{
    paused = on;
}

void rr_music_stop(void)
{
    req_track = -1;
    paused = 0;
    req_stop = 1;
}

void rr_music_mix(int ll, int lr, int rr, int rl)
{
    /* CdMix: 0x80 is the full level */
    gain[0] = ll; gain[1] = lr; gain[2] = rr; gain[3] = rl;
}

int rr_music_ended(void)
{
    if (!ended)
        return 0;
    ended = 0;
    return 1;
}
