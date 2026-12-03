/*
 * rr_snd.c - libsnd's utility voices (SsUt*) on the AICA's own channels.
 *
 * The game plays its sound effects without sequences: SsVabOpenHead / SsVabTransBody load one bank (RR.VH, RR.VB:
 * 58 programs, 79 tones, 50 samples of PlayStation ADPCM), then SsUtKeyOn starts a tone of a program on a voice
 * (0-23, which the game keeps in a table of its own), SsUtChangePitch moves its note (the engines), SsUtSetVVol its
 * volume, SsUtKeyOff stops it.
 *
 * Here the samples are decoded to 16-bit PCM once, into the sound RAM above the 2 MB that KallistiOS manages (the
 * NAOMI has 8), and each voice is an AICA channel driven through KallistiOS's ARM driver: start (with the loop
 * points of the sample), stop, and updates of frequency, volume and pan. The bank's envelopes are flat (instant
 * attack and release, full sustain), like the driver's channels. Nothing of this takes the SH-4's time per frame
 * beyond a command for each call.
 *
 * Pitch: a tone plays at 44 100 Hz on its centre note and fine tune (VagAtr center, shift: the bank's samples are at
 * 8, 11.025, 16, 32 or 44.1 kHz); a note is 128 steps of fine tune, an octave 12 notes.
 */
#include <kos.h>
#include <math.h>
#include <dc/sound/sound.h>
#include <dc/sound/sfxmgr.h>
#include <dc/sound/aica_comm.h>
#include <dc/spu.h>
#include <dc/g2bus.h>
#include "rr.h"

typedef uint32_t u32;
extern u32 g_sp;

#define NVOICE 24
#define SND_BASE 0x200000           /* sound RAM offset of the decoded samples (above KallistiOS's 2 MB) */

typedef struct {                    /* VagAtr, 32 bytes */
    uint8_t prior, mode, vol, pan, center, shift, min, max;
    uint8_t vibw, vibt, porw, port, pbmin, pbmax, r1, r2;
    uint16_t adsr1, adsr2;
    int16_t prog, vag;
    int16_t r[4];
} vagatr_t;

typedef struct {                    /* a decoded sample in sound RAM */
    uint32_t addr, len, loop, loopstart;   /* addr: byte offset; len, loopstart: samples */
} smp_t;

static struct {
    int ok;
    uint8_t mvol;
    uint8_t ptones[128], pvol[128], ppan[128];
    const vagatr_t *tone[128];      /* the program's first tone (in the game's copy of RR.VH) */
    smp_t smp[256];
} bank;

static struct {
    int ch;                         /* AICA channel */
    int on, prog, tone;
    uint64_t end_ms;                /* a sample that does not loop has ended by then */
    int vol_l, vol_r;               /* SsUtKeyOn / SsUtSetVVol */
    int paused;                     /* moved to note 0 by the game's pause: silent */
} voice[NVOICE];

static int snd_ready;
int rr_snd_keyons, rr_snd_calls;    /* (for the log) */

static void *ptr(u32 a)
{
    return rr_ptr(a);
}

/* ---- PlayStation ADPCM ---- */
static const int filt[5][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };

/* Decodes n bytes of blocks into out (28 samples a block); the loop: the block with flag 4, if the last block's
 * flags say repeat (3). Returns the number of samples. */
static uint32_t vag_decode(const uint8_t *in, uint32_t n, int16_t *out, uint32_t *loop, uint32_t *loopstart)
{
    int s1 = 0, s2 = 0;
    uint32_t b, k = 0, ls = 0;
    *loop = 0;
    for (b = 0; b + 16 <= n; b += 16) {
        const uint8_t *p = in + b;
        int shift = p[0] & 15, f = (p[0] >> 4) % 5, i;
        if (p[1] & 4)
            ls = k;
        for (i = 0; i < 28; i++) {
            int nib = (p[2 + i / 2] >> ((i & 1) * 4)) & 15;
            int s = (int16_t) (nib << 12) >> shift;
            s += (s1 * filt[f][0] + s2 * filt[f][1] + 32) >> 6;
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            out[k++] = (int16_t) s;
            s2 = s1;
            s1 = s;
        }
        if (p[1] & 1) {
            *loop = (p[1] & 2) != 0;
            break;
        }
    }
    *loopstart = ls;
    return k;
}

/* SsVabOpenHead(addr, vabid): the header, programs and tones are read where the game keeps them. */
static int vab_open(u32 a)
{
    const uint8_t *h = ptr(a);
    int ps, i, blk = 0;
    if (h[0] != 'p' || h[1] != 'B' || h[2] != 'A' || h[3] != 'V') {
        rr_log("rr: SsVabOpenHead: not a VAB\n");
        return -1;
    }
    ps = h[18] | h[19] << 8;
    bank.mvol = h[24];
    for (i = 0; i < 128; i++) {
        const uint8_t *p = h + 32 + i * 16;
        bank.ptones[i] = p[0];
        bank.pvol[i] = p[1];
        bank.ppan[i] = p[4];
        bank.tone[i] = NULL;
        if (p[0]) {
            bank.tone[i] = (const vagatr_t *) (h + 32 + 128 * 16 + blk * 16 * 32);
            blk++;
        }
    }
    bank.ok = 0;
    rr_log("rr: VAB %d programs (%d with tones), mvol %d\n", ps, blk, bank.mvol);
    /* the sample sizes follow the tones: 256 halfwords, size / 8, the first unused */
    memcpy(&bank.smp[0], &(smp_t) { 0 }, sizeof(smp_t));
    {
        const uint8_t *t = h + 32 + 128 * 16 + blk * 16 * 32;
        for (i = 0; i < 256; i++)
            bank.smp[i].len = (u32) (t[i * 2] | t[i * 2 + 1] << 8) * 8;   /* bytes of ADPCM, for now */
    }
    return 0;
}

/* SsVabTransBody(addr, vabid): decodes every sample to sound RAM. */
static int vab_body(u32 a)
{
    const uint8_t *b = ptr(a);
    static int16_t buf[65536];
    u32 off = 0, dst = SND_BASE;
    int last = 0;
    int i;

    if (!snd_ready) {
        if (snd_init() < 0) {
            rr_log("rr: snd_init failed: no sound\n");
            return -1;
        }
        for (i = 0; i < NVOICE; i++) {
            voice[i].ch = snd_sfx_chn_alloc();
            voice[i].on = 0;
        }
        snd_ready = 1;
    }
    for (i = 1; i < 256; i++) {
        u32 raw = bank.smp[i].len, bytes = raw, n, loop, ls;
        if (bytes == 0)
            continue;
        if (bytes / 16 * 28 > 65536) {
            rr_log("rr: VAB sample %d too long (%lu bytes)\n", i, (unsigned long) bytes);
            bytes = 65536 / 28 * 16;
        }
        n = vag_decode(b + off, bytes, buf, &loop, &ls);
        spu_memload_sq(dst, buf, (n * 2 + 31) & ~31u);
        bank.smp[i].addr = dst;
        bank.smp[i].len = n;
        bank.smp[i].loop = loop;
        bank.smp[i].loopstart = ls;
        off += raw;
        dst += (n * 2 + 31) & ~31u;
        last = i;
    }
    bank.ok = 1;
    {   /* the last sample read back (still in buf): the NAOMI's sound RAM is 8 MB, where a Dreamcast's 2 MB would
         * mirror the driver at 0 */
        const smp_t *s = &bank.smp[last];
        volatile const uint32_t *r = (volatile const uint32_t *) (SPU_RAM_UNCACHED_BASE + s->addr);
        const uint32_t *w = (const uint32_t *) buf;
        u32 k, bad = 0;
        for (k = 0; k < s->len / 2; k++) {
            if ((k & 7) == 0)
                g2_fifo_wait();
            bad += r[k] != w[k];
        }
        rr_log("rr: VAB body %lu bytes -> %lu bytes of PCM at %06lX; read back, %lu words of %lu differ\n",
               (unsigned long) off, (unsigned long) (dst - SND_BASE), (unsigned long) SND_BASE, (unsigned long) bad,
               (unsigned long) (s->len / 2));
    }
    return 0;
}

/* frequency of a tone on a note (and fine tune, 0-127) */
static uint32_t tone_freq(const vagatr_t *t, int note, int fine)
{
    int d = (note - t->center) * 128 + (fine - t->shift);
    float f = 44100.0f * exp2f((float) d / 1536.0f);
    if (f < 172.0f) f = 172.0f;
    if (f > 88200.0f) f = 88200.0f;
    return (uint32_t) f;
}

/* the voice's volume (0-255) and pan (0 left, 128 centre, 255 right) from its left and right levels (0-127), the
 * tone's and the program's volume and pan, and the bank's */
static void voice_volpan(int v, uint32_t *vol, uint32_t *pan)
{
    const vagatr_t *t = &bank.tone[voice[v].prog][voice[v].tone];
    float g = (t->vol / 127.0f) * (bank.pvol[voice[v].prog] / 127.0f) * (bank.mvol / 127.0f);
    float l = voice[v].vol_l / 127.0f * g, r = voice[v].vol_r / 127.0f * g;
    int p = t->pan + bank.ppan[voice[v].prog] - 64;      /* 0-127, 64 centre */
    float m;
    if (p < 0) p = 0;
    if (p > 127) p = 127;
    if (p > 64) l *= (127 - p) / 63.0f;
    if (p < 64) r *= p / 64.0f;
    m = l > r ? l : r;
    if (voice[v].paused)
        m = 0;
    *vol = (uint32_t) (m * 255.0f + 0.5f);
    if (*vol > 255) *vol = 255;
    *pan = m > 0 ? (uint32_t) (128.0f + 127.0f * (r - l) / m) : 128;
    if (*pan > 255) *pan = 255;
}

static void chan_cmd(int v, uint32_t what, const smp_t *s, uint32_t freq)
{
    AICA_CMDSTR_CHANNEL(tmp, cmd, chan);
    uint32_t vol, pan;
    memset(tmp, 0, sizeof tmp);
    voice_volpan(v, &vol, &pan);
    cmd->cmd = AICA_CMD_CHAN;
    cmd->timestamp = 0;
    cmd->size = AICA_CMDSTR_CHANNEL_SIZE;
    cmd->cmd_id = voice[v].ch;
    chan->cmd = what;
    if (s) {
        chan->base = s->addr;
        chan->type = AICA_SM_16BIT;
        chan->length = s->len;
        chan->loop = s->loop;
        chan->loopstart = s->loopstart;
        chan->loopend = s->len;
    }
    chan->freq = freq;
    chan->vol = vol;
    chan->pan = pan;
    snd_sh4_to_aica(tmp, cmd->size);
}

static int voice_free(void)
{
    uint64_t now = timer_ms_gettime64();
    int i;
    for (i = 0; i < NVOICE; i++)
        if (!voice[i].on || (voice[i].end_ms && now >= voice[i].end_ms))
            return i;
    return -1;
}

static int key_on(int prog, int tone, int note, int fine, int voll, int volr)
{
    const vagatr_t *t;
    const smp_t *s;
    uint32_t f;
    int v;
    rr_snd_calls++;
    if (!bank.ok || (unsigned) prog >= 128 || !bank.tone[prog] || (unsigned) tone >= bank.ptones[prog])
        return -1;
    t = &bank.tone[prog][tone];
    if ((unsigned) t->vag >= 256 || !bank.smp[t->vag].len)
        return -1;
    s = &bank.smp[t->vag];
    if ((v = voice_free()) < 0)
        return -1;
    f = tone_freq(t, note, fine);
    voice[v].on = 1;
    voice[v].prog = prog;
    voice[v].tone = tone;
    voice[v].vol_l = voll;
    voice[v].vol_r = volr;
    voice[v].paused = 0;
    voice[v].end_ms = s->loop ? 0 : timer_ms_gettime64() + (uint64_t) s->len * 1000 / f + 1;
    chan_cmd(v, AICA_CH_CMD_START, s, f);
    rr_snd_keyons++;
    return v;
}

static void key_off(int v)
{
    if ((unsigned) v >= NVOICE || !voice[v].on)
        return;
    chan_cmd(v, AICA_CH_CMD_STOP, NULL, 44100);
    voice[v].on = 0;
}

/* SsVabOpenHead(addr, vabid) */
u32 psx_func_8004BA7C(u32 a0, u32 a1, u32 a2, u32 a3) { (void) a1; (void) a2; (void) a3; return vab_open(a0) < 0 ? (u32) -1 : 0; }
/* SsVabTransBody(addr, vabid) */
u32 psx_func_8004BE7C(u32 a0, u32 a1, u32 a2, u32 a3) { (void) a2; (void) a3; return vab_body(a0) < 0 ? (u32) -1 : a1; }

/* SsUtKeyOn(vab, prog, tone, note, fine, voll, volr): the voice, or -1 */
u32 psx_func_8004C380(u32 a0, u32 a1, u32 a2, u32 a3)
{
    const u32 *st = ptr(g_sp + 16);
    (void) a0;
    return (u32) key_on((int16_t) a1, (int16_t) a2, (int16_t) a3, (int16_t) st[0], (int16_t) st[1], (int16_t) st[2]);
}

/* SsUtKeyOff(voice, vab, prog, tone, note) */
u32 psx_func_8004C74C(u32 a0, u32 a1, u32 a2, u32 a3) { (void) a1; (void) a2; (void) a3; key_off((int16_t) a0); return 0; }

/* SsUtChangePitch(voice, vab, prog, old_note, old_fine, new_note, new_fine) */
u32 psx_func_8004C8AC(u32 a0, u32 a1, u32 a2, u32 a3)
{
    const u32 *st = ptr(g_sp + 16);
    int v = (int16_t) a0;
    (void) a1; (void) a2; (void) a3;
    int note = (int16_t) st[1], fine = (int16_t) st[2], p;
    if ((unsigned) v >= NVOICE || !voice[v].on)
        return 0;
    /* the pause (func_8003AF8C) moves every voice to note 0, inaudible on the SPU; the AICA's lowest pitch is not */
    p = note == 0 && fine == 0;
    if (p != voice[v].paused) {
        voice[v].paused = p;
        chan_cmd(v, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_VOL, NULL, 0);
    }
    if (!p)
        chan_cmd(v, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_FREQ, NULL,
                 tone_freq(&bank.tone[voice[v].prog][voice[v].tone], note, fine));
    return 0;
}

/* SsUtSetVVol(voice, voll, volr) */
u32 psx_func_8004D328(u32 a0, u32 a1, u32 a2, u32 a3)
{
    int v = (int16_t) a0;
    (void) a3;
    if ((unsigned) v >= NVOICE || !voice[v].on)
        return 0;
    voice[v].vol_l = (int16_t) a1;
    voice[v].vol_r = (int16_t) a2;
    chan_cmd(v, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_VOL | AICA_CH_UPDATE_SET_PAN, NULL, 0);
    return 0;
}

/* the SPU's reset (every voice register): every voice off */
u32 psx_func_8004D8C4(u32 a0, u32 a1, u32 a2, u32 a3)
{
    int i;
    (void) a0; (void) a1; (void) a2; (void) a3;
    for (i = 0; i < NVOICE; i++)
        key_off(i);
    return 0;
}
