/*
 * rr_gpu.c - libgpu/libetc on the PowerVR: VRAM, the ordering table, primitives, VSync.
 *
 * The PlayStation GPU draws the primitives of an ordering table (OT) in list order, painter-style, into a 16-bit
 * VRAM of 1024x512 that also holds the textures and palettes (CLUTs). Here:
 *  - VRAM is an array; LoadImage/StoreImage copy into and out of it.
 *  - DrawOTag walks the OT and turns each primitive into PowerVR polygons. The painter's order becomes the depth:
 *    every primitive gets a larger z than the one before (depth test GEQUAL), across all three lists.
 *  - Textures: one PowerVR texture per texture page and depth (4/8/15 bits), rebuilt when VRAM under it changes.
 *    4- and 8-bit pages become paletted textures; each CLUT used in a frame gets a bank of the palette RAM (the
 *    two halves of the palette RAM alternate between frames, since the PVR reads it while drawing the previous
 *    one). Texel colour 0 is transparent, as on the PlayStation.
 *  - The PlayStation multiplies texels by the vertex colour / 128; the PVR by colour / 255: colours are doubled
 *    (clamped, so over-bright texels are lost).
 */
#include <kos.h>
#include <dc/fmath.h>
#include <dc/pvr.h>
#include <string.h>
#include "rr.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef int16_t s16;
#define ARGS u32 a0, u32 a1, u32 a2, u32 a3
#define UNUSED (void) a0; (void) a1; (void) a2; (void) a3

/* ------------------------------------------------------------------------------------------------------------ */
/* VRAM                                                                                                         */

static u16 vram[512][1024] __attribute__((aligned(32)));
static u32 page_version[2][16];          /* per 64-pixel-wide, 256-line VRAM column: bumped on every write */

static void vram_touched(int x, int y, int w, int h)
{
    int px, py;
    for (py = y >> 8; py <= ((y + h - 1) >> 8) && py < 2; py++)
        for (px = x >> 6; px <= ((x + w - 1) >> 6) && px < 16; px++)
            page_version[py][px]++;
}

/* LoadImage(RECT *r, u32 *p) */
u32 psx_func_80045854(ARGS)
{
    s16 *r = rr_ptr(a0);
    u16 *src = rr_ptr(a1);
    int x = r[0], y = r[1], w = r[2], h = r[3], j;
    UNUSED; rr_check("LoadImage");
    for (j = 0; j < h; j++)
        memcpy(&vram[(y + j) & 511][x], src + j * w, (size_t) (x + w <= 1024 ? w : 1024 - x) * 2);
    vram_touched(x, y, w, h);
    return 0;
}

/* StoreImage(RECT *r, u32 *p) */
u32 psx_func_800458B8(ARGS)
{
    s16 *r = rr_ptr(a0);
    u16 *dst = rr_ptr(a1);
    int x = r[0], y = r[1], w = r[2], h = r[3], j;
    UNUSED; rr_check("StoreImage");
    for (j = 0; j < h; j++)
        memcpy(dst + j * w, &vram[(y + j) & 511][x], (size_t) w * 2);
    return 0;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* textures                                                                                                     */

typedef struct {
    pvr_ptr_t mem;
    u32 version;
    int valid;
} tex_t;

static tex_t texcache[2][16][3];          /* [page y][page x][depth 4/8/15] */
static uint8_t conv[256 * 256 * 2] __attribute__((aligned(32)));

static u32 page_ver(int py, int px, int d)
{
    int cols = d == 0 ? 1 : d == 1 ? 2 : 4, i;
    u32 v = 0;
    for (i = 0; i < cols && px + i < 16; i++)
        v += page_version[py][px + i] * (u32) (i + 1);
    return v;
}

static pvr_ptr_t get_texture(int tpage, int *fmt)
{
    int px = tpage & 15, py = (tpage >> 4) & 1, d = (tpage >> 7) & 3;
    tex_t *t;
    int x, y;

    if (d == 3)
        d = 2;
    t = &texcache[py][px][d];
    if (!t->valid || t->version != page_ver(py, px, d)) {
        if (t->mem == NULL)
            t->mem = pvr_mem_malloc(d == 0 ? 32768 : d == 1 ? 65536 : 131072);
        if (t->mem == NULL)
            return NULL;
        for (y = 0; y < 256; y++) {
            const u16 *row = &vram[py * 256 + y][px * 64];
            if (d == 0)
                memcpy(conv + y * 128, row, 128);
            else if (d == 1)
                memcpy(conv + y * 256, row, 256);
            else {
                u16 *o = (u16 *) conv + y * 256;
                for (x = 0; x < 256; x++) {
                    u16 c = (px * 64 + x < 1024) ? row[x] : 0;
                    /* PlayStation 0BBBBBGGGGGRRRRR (bit 15 = semi-transparency flag) -> ARGB1555, 0 transparent */
                    o[x] = c == 0 ? 0 : (u16) (0x8000 | ((c & 0x1F) << 10) | (c & 0x3E0) | ((c >> 10) & 0x1F));
                }
            }
        }
        pvr_txr_load_ex(conv, t->mem, 256, 256, d == 0 ? PVR_TXRLOAD_4BPP : d == 1 ? PVR_TXRLOAD_8BPP : PVR_TXRLOAD_16BPP);
        t->version = page_ver(py, px, d);
        t->valid = 1;
    }
    *fmt = d == 0 ? PVR_TXRFMT_PAL4BPP : d == 1 ? PVR_TXRFMT_PAL8BPP : PVR_TXRFMT_ARGB1555;
    return t->mem;
}

/* Palette banks: all 1024 entries of the palette RAM (64 banks of 16), filled again every frame. DrawOTag waits for
 * the previous frame's render to finish before writing them (pvr_wait_render_done). */
#define NBANK 64
static u16 pal_clut[NBANK];               /* CLUT word of each 16-entry bank in use */
static uint8_t pal_kind[NBANK];           /* 0 free, 4 = 4-bit, 8 = start of an 8-bit block, 9 = rest of it */
static int pal_overflow;
static u32 stat_conv, stat_clut4, stat_clut8, stat_direct;

/* CLUT -> bank + 1 of the frame (0 unknown), [0] 4-bit, [1] 8-bit: a hint before the search of the 64 banks, which
 * every textured polygon made (a tenth of the walk of the OT). */
static uint8_t pal_hint[2][256];
#define PAL_HASH(clut) (((clut) ^ ((clut) >> 8)) & 255)

static void pal_reset(void)
{
    memset(pal_clut, 0xFF, sizeof(pal_clut));
    memset(pal_kind, 0, sizeof(pal_kind));
    memset(pal_hint, 0, sizeof(pal_hint));
}

static void pal_load(int bank, u16 clut, int n)
{
    int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 511, i;
    u32 base = (u32) (bank * 16);
    for (i = 0; i < n; i++) {
        u16 c = vram[cy][(cx + i) & 1023];
        pvr_set_pal_entry(base + (u32) i, c == 0 ? 0 : (u32) (0x8000 | ((c & 0x1F) << 10) | (c & 0x3E0) | ((c >> 10) & 0x1F)));
    }
}

/* -> texture format bits selecting the palette, or -1 when they are used up */
static int pal_get(u16 clut, int depth)
{
    int b;
    uint8_t *hint = &pal_hint[depth != 0][PAL_HASH(clut)];

    if (*hint) {
        b = *hint - 1;
        if (pal_clut[b] == clut && pal_kind[b] == (depth == 0 ? 4 : 8))
            return depth == 0 ? PVR_TXRFMT_4BPP_PAL(b) : PVR_TXRFMT_8BPP_PAL(b / 16);
    }
    if (depth == 0) {
        for (b = 0; b < NBANK; b++)
            if (pal_kind[b] == 4 && pal_clut[b] == clut) {
                *hint = (uint8_t) (b + 1);
                return PVR_TXRFMT_4BPP_PAL(b);
            }
        for (b = 0; b < NBANK; b++)
            if (pal_kind[b] == 0) {
                pal_kind[b] = 4;
                pal_clut[b] = clut;
                stat_clut4++;
                pal_load(b, clut, 16);
                *hint = (uint8_t) (b + 1);
                return PVR_TXRFMT_4BPP_PAL(b);
            }
    } else {
        for (b = 0; b < NBANK; b += 16)
            if (pal_kind[b] == 8 && pal_clut[b] == clut) {
                *hint = (uint8_t) (b + 1);
                return PVR_TXRFMT_8BPP_PAL(b / 16);
            }
        for (b = NBANK - 16; b >= 0; b -= 16) {     /* 8-bit blocks from the top, 4-bit banks from the bottom */
            int i, free = 1;
            for (i = 0; i < 16; i++)
                free &= pal_kind[b + i] == 0;
            if (free) {
                pal_kind[b] = 8;
                stat_clut8++;
                for (i = 1; i < 16; i++)
                    pal_kind[b + i] = 9;
                pal_clut[b] = clut;
                pal_load(b, clut, 256);
                return PVR_TXRFMT_8BPP_PAL(b / 16);
            }
        }
    }
    pal_overflow++;
    return -1;
}

/* When the frame's palettes are used up: the page with that CLUT applied, as a 16-bit texture (a small cache,
 * least recently used out). */
#define NDIRECT 24
static struct { pvr_ptr_t mem; int tpage; u16 clut; u32 version; u32 used; int valid; } direct[NDIRECT];
static u32 direct_clock;


static pvr_ptr_t get_direct(int tpage, u16 clut)
{
    int px = tpage & 15, py = (tpage >> 4) & 1, d = (tpage >> 7) & 3, i, best = 0, x, y;
    int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 511;
    u32 ver = page_ver(py, px, d) * 31 + page_version[cy >> 8][cx >> 6];
    u16 pal[256];

    direct_clock++;
    for (i = 0; i < NDIRECT; i++) {
        if (direct[i].valid && direct[i].tpage == (tpage & 0x19F) && direct[i].clut == clut) {
            best = i;
            if (direct[i].version == ver) {
                direct[i].used = direct_clock;
                return direct[i].mem;
            }
            goto load;
        }
        if (direct[i].used < direct[best].used)
            best = i;
    }
load:
    i = best;
    stat_conv++;
    if (direct[i].mem == NULL && (direct[i].mem = pvr_mem_malloc(131072)) == NULL)
        return NULL;
    for (x = 0; x < (d == 0 ? 16 : 256); x++) {
        u16 c = vram[cy][(cx + x) & 1023];
        pal[x] = c == 0 ? 0 : (u16) (0x8000 | ((c & 0x1F) << 10) | (c & 0x3E0) | ((c >> 10) & 0x1F));
    }
    for (y = 0; y < 256; y++) {
        const u16 *row = &vram[py * 256 + y][px * 64];
        u16 *o = (u16 *) conv + y * 256;
        for (x = 0; x < 256; x++)
            o[x] = d == 0 ? pal[(((const uint8_t *) row)[x >> 1] >> ((x & 1) * 4)) & 15] : pal[((const uint8_t *) row)[x]];
    }
    pvr_txr_load_ex(conv, direct[i].mem, 256, 256, PVR_TXRLOAD_16BPP);
    direct[i].tpage = tpage & 0x19F;
    direct[i].clut = clut;
    direct[i].version = ver;
    direct[i].used = direct_clock;
    direct[i].valid = 1;
    return direct[i].mem;
}

/* The texture window (GP0 E2): u' = (u & ~mask) | (offset & mask), and the same for v. The game repeats a tile of a
 * page across a large polygon with it (the stands, the buildings' windows). The tile, CLUT applied, becomes a
 * texture of its own, as large as the tile (a power of 2: the mask is the high bits), that the PowerVR repeats: the
 * polygon's u and v are divided by the tile's size instead of 256. */
#define NWIN 32
static struct { pvr_ptr_t mem; int tpage, w, h, size; u16 clut; u32 tw, version, used; int valid; } win[NWIN];
static u32 draw_tw;                       /* E2's 20 bits: 0, no window */
static int win_w, win_h;                  /* the size of the texture get_window returned */

static int tile_size(int mask)            /* mask in 8-pixel units -> the tile's size in pixels */
{
    int m = (mask & 31) << 3;             /* the masked bits, from the top: 0x10 -> 128, 0x1C -> 32 */
    return m ? m & -m : 256;
}

static pvr_ptr_t get_window(int tpage, u16 clut, u32 tw)
{
    int px = tpage & 15, py = (tpage >> 4) & 1, d = (tpage >> 7) & 3, i, best = 0, x, y;
    int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 511;
    int mx = (int) (tw & 31), my = (int) ((tw >> 5) & 31), ox = (int) ((tw >> 10) & 31), oy = (int) ((tw >> 15) & 31);
    int w = tile_size(mx), h = tile_size(my), x0 = (ox & mx) << 3, y0 = (oy & my) << 3;
    u32 ver = page_ver(py, px, d == 3 ? 2 : d) * 31 + (d < 2 ? page_version[cy >> 8][cx >> 6] : 0);
    u16 pal[256];

    if (d == 3)
        d = 2;
    win_w = w;
    win_h = h;
    direct_clock++;
    for (i = 0; i < NWIN; i++) {
        if (win[i].valid && win[i].tpage == (tpage & 0x19F) && win[i].tw == tw && (d == 2 || win[i].clut == clut)) {
            best = i;
            if (win[i].version == ver) {
                win[i].used = direct_clock;
                return win[i].mem;
            }
            goto load;
        }
        if (win[i].used < win[best].used)
            best = i;
    }
load:
    i = best;
    stat_conv++;
    if (win[i].mem && win[i].size < w * h * 2) {
        pvr_mem_free(win[i].mem);
        win[i].mem = NULL;
    }
    if (win[i].mem == NULL) {
        if ((win[i].mem = pvr_mem_malloc((size_t) (w * h * 2))) == NULL)
            return NULL;
        win[i].size = w * h * 2;
    }
    if (d < 2)
        for (x = 0; x < (d == 0 ? 16 : 256); x++) {
            u16 c = vram[cy][(cx + x) & 1023];
            pal[x] = c == 0 ? 0 : (u16) (0x8000 | ((c & 0x1F) << 10) | (c & 0x3E0) | ((c >> 10) & 0x1F));
        }
    for (y = 0; y < h; y++) {
        const u16 *row = &vram[py * 256 + ((y0 + y) & 255)][px * 64];
        u16 *o = (u16 *) conv + y * w;
        for (x = 0; x < w; x++) {
            int u = (x0 + x) & 255;
            u16 c;
            if (d == 0)
                c = pal[(((const uint8_t *) row)[u >> 1] >> ((u & 1) * 4)) & 15];
            else if (d == 1)
                c = pal[((const uint8_t *) row)[u]];
            else {
                c = px * 64 + u < 1024 ? row[u] : 0;
                c = c == 0 ? 0 : (u16) (0x8000 | ((c & 0x1F) << 10) | (c & 0x3E0) | ((c >> 10) & 0x1F));
            }
            o[x] = c;
        }
    }
    pvr_txr_load_ex(conv, win[i].mem, (uint32_t) w, (uint32_t) h, PVR_TXRLOAD_16BPP);
    win[i].tpage = tpage & 0x19F;
    win[i].clut = clut;
    win[i].tw = tw;
    win[i].w = w;
    win[i].h = h;
    win[i].version = ver;
    win[i].used = direct_clock;
    win[i].valid = 1;
    return win[i].mem;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* polygon queues, one per PVR list                                                                             */

/* Every polygon goes to the translucent list, straight to the TA through the store queues as the OT is walked
 * (pvr_dr_target/commit, the list open in DrawOTag), and is drawn in that order (the list is presorted: KallistiOS's
 * autosort off) with no depth test: the PlayStation's painter's order, exactly. The depth (z) is then free for the
 * perspective of the faces that rr_subdiv (port/psyq/gte_fast.c) leaves whole: 1/SZ at each corner, so the PowerVR
 * maps their textures with perspective, where the PlayStation cut them into pieces; every other polygon has one z
 * (affine, as on the PlayStation). Opaque ones are drawn with their alpha of 255. (Until 2026-12-03 the opaque
 * polygons went to the opaque list, queued here, and the order came from a z that grew polygon after polygon.) */
typedef struct { uint32_t w[8]; } __attribute__((aligned(32))) item_t;
#define QMAX 4096
static item_t q_op[QMAX];
static int n_op, n_tr, q_full;
static struct { int valid; pvr_ptr_t tex; int fmt; int semi; int size; } last_op, last_tr;
static float cur_z;

typedef struct { float x, y, u, v; u32 argb; } vtx_t;

/* port/psyq/gte_fast.c: the faces drawn whole, and the depths of their corners */
extern struct rr_quad { u32 key; uint16_t sz[4]; } rr_quads[];
extern int rr_nquads;
extern u32 rr_sub_quads, rr_sub_orig;

static void push_hdr(int tr, pvr_ptr_t tex, int fmt, int semi, int tw, int th)
{
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t *h;
    item_t hdr;
    pvr_list_t list = tr ? PVR_LIST_TR_POLY : PVR_LIST_OP_POLY;

    if (!tr && n_op >= QMAX - 8) {
        q_full++;
        return;
    }
    if (tex)
        pvr_poly_cxt_txr(&cxt, list, fmt | PVR_TXRFMT_TWIDDLED, tw, th, tex, PVR_FILTER_NONE);
    else
        pvr_poly_cxt_col(&cxt, list);
    cxt.gen.shading = PVR_SHADE_GOURAUD;
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = tr ? PVR_DEPTHCMP_ALWAYS : PVR_DEPTHCMP_GEQUAL;
    cxt.depth.write = PVR_DEPTHWRITE_ENABLE;
    if (tex) {
        cxt.txr.env = PVR_TXRENV_MODULATEALPHA;
        cxt.txr.alpha = PVR_TXRALPHA_ENABLE;
        cxt.txr.uv_clamp = PVR_UVCLAMP_NONE;
    }
    if (tr) {
        cxt.gen.alpha = PVR_ALPHA_ENABLE;
        switch (semi) {
        case 1: cxt.blend.src = PVR_BLEND_SRCALPHA; cxt.blend.dst = PVR_BLEND_ONE; break;           /* B + F */
        case 2: cxt.blend.src = PVR_BLEND_ZERO; cxt.blend.dst = PVR_BLEND_INVDESTCOLOR; break;  /* B*(1-F): B - F, roughly (as dst, "DESTCOLOR" is the other colour) */
        case 3: cxt.blend.src = PVR_BLEND_SRCALPHA; cxt.blend.dst = PVR_BLEND_ONE; break;           /* B + F/4 */
        default: cxt.blend.src = PVR_BLEND_SRCALPHA; cxt.blend.dst = PVR_BLEND_INVSRCALPHA; break;  /* B/2 + F/2, or opaque */
        }
        cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
    }
    h = (pvr_poly_hdr_t *) &hdr;
    pvr_poly_compile(h, &cxt);
    if (tr) {
        uint32_t *d = pvr_dr_target();      /* store queue: written whole, never read */
        int i;
        for (i = 0; i < 8; i++)
            d[i] = hdr.w[i];
        pvr_dr_commit(d);
        n_tr++;
    } else
        q_op[n_op++] = hdr;
}

/* One primitive as a strip of 3 or 4 vertices (PlayStation quad order 0,1,2,3 is already a strip). zq: each
 * vertex's z (1/w, a face of rr_subdiv's), or NULL. */
static int clip_check(void);

static void emit(const vtx_t *v, int n, int textured, int tpage, u16 clut, int semi, const float *zq)
{
    pvr_ptr_t tex = NULL;
    int fmt = 0, tr, i, depth = (tpage >> 7) & 3, tw = 256, th = 256;
    float us = 1.0f, vs = 1.0f;

    {
        /* Wholly off the screen: not sent. The game leaves many polygons far above it (y down to -2000) and to the
         * sides; the PowerVR's tile lists of the top row filled up with them on the board (a band of garbage tiles
         * across the top of the sky). Flycast has no such limit. */
        float x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
        for (i = 1; i < n; i++) {
            if (v[i].x < x0) x0 = v[i].x;
            if (v[i].x > x1) x1 = v[i].x;
            if (v[i].y < y0) y0 = v[i].y;
            if (v[i].y > y1) y1 = v[i].y;
        }
        if (x1 < 0.0f || y1 < 0.0f || x0 >= 640.0f || y0 >= 480.0f)
            return;
    }
    if (!clip_check())
        return;

    if (textured && draw_tw) {
        if ((tex = get_window(tpage, clut, draw_tw)) == NULL)
            textured = 0;
        else {
            fmt = PVR_TXRFMT_ARGB1555;
            tw = win_w;
            th = win_h;
            us = 256.0f / (float) tw;
            vs = 256.0f / (float) th;
        }
    } else if (textured) {
        tex = get_texture(tpage, &fmt);
        if (tex == NULL)
            textured = 0;
        else if (depth < 2) {
            int pf = pal_get(clut, depth);
            if (pf >= 0)
                fmt |= pf;
            else if (stat_direct++, (tex = get_direct(tpage, clut)) != NULL)
                fmt = PVR_TXRFMT_ARGB1555;
            else
                textured = 0;
        }
    }
    tr = 1;                     /* all in the translucent list, in order (above) */
    {
        __typeof__(last_op) *l = tr ? &last_tr : &last_op;
        if (!l->valid || l->tex != tex || l->fmt != fmt || l->semi != semi || l->size != tw + th * 4096) {
            push_hdr(tr, tex, fmt, semi, tw, th);
            l->valid = 1;
            l->tex = tex;
            l->fmt = fmt;
            l->semi = semi;
            l->size = tw + th * 4096;
        }
    }
    if (!tr && n_op + n > QMAX) {
        q_full++;
        return;
    }
    cur_z += 1.0f;
    for (i = 0; i < n; i++) {
        pvr_vertex_t *pv = tr ? (pvr_vertex_t *) pvr_dr_target() : (pvr_vertex_t *) &q_op[n_op++];
        pv->flags = (i == n - 1) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        pv->x = v[i].x;
        pv->y = v[i].y;
        pv->z = zq ? zq[i] : cur_z;
        pv->u = v[i].u * us;
        pv->v = v[i].v * vs;
        pv->argb = v[i].argb;
        pv->oargb = 0;
        if (tr) {
            pvr_dr_commit(pv);
            n_tr++;
        }
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* GPU state and the OT walk                                                                                    */

/* The frame's place in VRAM (DrawEnv's clip rectangle: the screen) and its drawing offset. E3/E4 inside the OT only
 * narrow the clip (clip_*, in VRAM coordinates): the letterbox of the start of a race. */
static int area_x, area_y, area_w = 320, area_h = 240, ofs_x, ofs_y;
static int clip_x0, clip_y0, clip_x1 = 319, clip_y1 = 239;
static int bar_on, bar_x0, bar_y0, bar_x1, bar_y1, in_bars;
static int draw_tpage;                    /* from E1, for sprites */
static float sx = 2.0f, sy = 2.0f;
static u32 stat_prims, stat_frames;

/* Where a frame's time goes, in microseconds summed over 128 frames and logged as an average: the game's own work
 * (from DrawOTag back to its first VSync(1)), its wait for the line count (VSync(1)), the vertical blank (VSync(0)),
 * and in DrawOTag the wait for the previous render, the walk of the OT, pvr_wait_ready and the submission. */
enum { T_GAME, T_VS1, T_VS0, T_RDONE, T_CONV, T_READY, T_SUB, T_N };
static uint64_t t_acc[T_N], t_mark;
static int t_in_vs1;
static inline uint64_t t_now(void) { return timer_us_gettime64(); }
static inline void t_lap(int which) { uint64_t n = t_now(); t_acc[which] += n - t_mark; t_mark = n; }

static inline int sext11(int v) { return (v << 21) >> 21; }

#ifdef RR_GPULOG
/* (debugging) each new combination of drawing state, once, with the frame it first shows up in */
static u32 glog_seen[256];
static int glog_n;
static int glog_new(u32 sig)
{
    int i;
    for (i = 0; i < glog_n; i++)
        if (glog_seen[i] == sig)
            return 0;
    if (glog_n < 256)
        glog_seen[glog_n++] = sig;
    return glog_n < 256;
}
#define GLOG(sig, ...) do { if (glog_new(sig)) rr_log(__VA_ARGS__); } while (0)
#else
#define GLOG(sig, ...) do { } while (0)
#endif

static u32 color(u32 c, int textured, int raw, int semi)
{
    u32 r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF, a = 255;
    if (textured) {
        if (raw)
            r = g = b = 255;
        else {
            r = r * 2 > 255 ? 255 : r * 2;
            g = g * 2 > 255 ? 255 : g * 2;
            b = b * 2 > 255 ? 255 : b * 2;
        }
    }
    if (semi == 0) a = 128;
    else if (semi == 3) a = 64;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static void vxy(vtx_t *v, u32 xy)
{
    v->x = (float) (sext11((int) (xy & 0xFFFF)) + ofs_x - area_x) * sx;
    v->y = (float) (sext11((int) (xy >> 16)) + ofs_y - area_y) * sy;
}

static void do_poly(const u32 *w, int len)
{
    u32 cmd = w[0] >> 24;
    int nv = (cmd & 8) ? 4 : 3, gour = cmd & 0x10, tex = cmd & 4, semi = (cmd & 2) ? -2 : -1, raw = cmd & 1;
    int need = 1 + nv + (tex ? nv : 0) + (gour ? nv - 1 : 0), i, k = 1, tpage = draw_tpage;
    u16 clut = 0;
    vtx_t v[4];
    u32 col[4], uv[4], xy[4];
    float zq[4];
    const float *z = NULL;

    if (len < need)
        return;
    for (i = 0; i < nv; i++) {
        col[i] = (i > 0 && gour) ? w[k++] : w[0];
        xy[i] = w[k];
        vxy(&v[i], w[k++]);
        if (tex)
            uv[i] = w[k++];
    }
    if (nv == 4 && ((xy[2] >> 11) & 31) == 0x15) {
        /* a face of rr_subdiv's: its record, from the bits above X and Y (port/psyq/gte_fast.c) */
        u32 q = ((xy[0] >> 11) & 31) | ((xy[0] >> 27) << 5) | (((xy[1] >> 11) & 31) << 10) | ((xy[1] >> 27) << 15);
        if (q < (u32) rr_nquads && rr_quads[q].key == (((u32) (uintptr_t) w - 4) & 0xFFFFFF)) {
            for (i = 0; i < 4; i++)
                zq[i] = 1024.0f / (float) rr_quads[q].sz[i];
            z = zq;
        }
    }
    if (tex) {
        clut = (u16) (uv[0] >> 16);
        tpage = (int) (uv[1] >> 16);
        draw_tpage = (draw_tpage & ~0x9FF) | (tpage & 0x9FF);
    }
    if (semi == -2)
        semi = (tpage >> 5) & 3;
    {
        /* The PlayStation's GPU drops a triangle more than 1023 pixels wide or 511 high (a quad is two: 0-1-2 and
         * 1-2-3). The game counts on it: a face with a corner far off to the side or behind the camera is not drawn
         * there (on the board it was a grey and green rectangle wandering in the sky). Not rr_subdiv's whole faces: the
     * PlayStation got those in small pieces. */
        int sx_[4], sy_[4], bad[2] = { 0, 0 }, t;
        for (i = 0; i < nv; i++) {
            sx_[i] = sext11((int) (xy[i] & 0xFFFF));
            sy_[i] = sext11((int) (xy[i] >> 16));
        }
        for (t = 0; !z && t < nv - 2; t++) {
            int x0 = sx_[t], x1 = sx_[t], y0 = sy_[t], y1 = sy_[t], j;
            for (j = t + 1; j < t + 3; j++) {
                if (sx_[j] < x0) x0 = sx_[j];
                if (sx_[j] > x1) x1 = sx_[j];
                if (sy_[j] < y0) y0 = sy_[j];
                if (sy_[j] > y1) y1 = sy_[j];
            }
            bad[t] = x1 - x0 > 1023 || y1 - y0 > 511;
        }
        if (bad[0] && (nv == 3 || bad[1]))
            return;
        if (nv == 4 && (bad[0] || bad[1])) {
            int from = bad[0] ? 1 : 0;         /* only the good triangle */
            for (i = 0; i < 3; i++) {
                v[i] = v[from + i];
                col[i] = col[from + i];
                uv[i] = uv[from + i];
                xy[i] = xy[from + i];
            }
            nv = 3;
            z = NULL;
        }
    }
    {
        /* Drawn at twice the PlayStation's resolution, a crack thinner than one of its pixels between two polygons
         * shows (blue lines across the road, the sky behind it, on the board). Opaque polygons get one screen pixel
         * more on every side: under the painter's order the overlap is not seen. */
        float cx = 0, cy = 0;
        for (i = 0; i < nv; i++) {
            cx += v[i].x;
            cy += v[i].y;
        }
        cx /= (float) nv;
        cy /= (float) nv;
        for (i = 0; semi == -1 && i < nv; i++) {
            float dx = v[i].x - cx, dy = v[i].y - cy, d2 = dx * dx + dy * dy;
            if (d2 > 1.0f) {
                float k = frsqrt(d2);         /* fsrra */
                v[i].x += dx * k;
                v[i].y += dy * k;
            }
        }
    }
    for (i = 0; i < nv; i++) {
        v[i].argb = color(col[i], tex, raw, semi);
        v[i].u = tex ? ((float) (uv[i] & 0xFF) + 0.0f) / 256.0f : 0;
        v[i].v = tex ? ((float) ((uv[i] >> 8) & 0xFF) + 0.0f) / 256.0f : 0;
    }
#ifdef RR_GPULOG
    if (stat_frames > 1100 && (v[0].y < 60 || v[1].y < 60 || v[2].y < 60) && cmd != 0x2C + 0) {
        GLOG(0x30000000u ^ (u32) cmd << 20 ^ (u32) tpage << 8 ^ clut ^ draw_tw * 7,
             "rr: gl top f%lu cmd %02lx nv %d tp %03x clut %04x tw %05lx z %d semi %d xy %d,%d %d,%d %d,%d %d,%d uv %02lx %02lx %02lx %02lx\n",
             (unsigned long) stat_frames, (unsigned long) cmd, nv, tpage, clut, (unsigned long) draw_tw, z != NULL, semi,
             (int) v[0].x, (int) v[0].y, (int) v[1].x, (int) v[1].y, (int) v[2].x, (int) v[2].y,
             nv > 3 ? (int) v[3].x : 0, nv > 3 ? (int) v[3].y : 0, (unsigned long) (uv[0] & 0xFFFF),
             (unsigned long) (uv[1] & 0xFFFF), (unsigned long) (uv[2] & 0xFFFF), (unsigned long) (nv > 3 ? uv[3] & 0xFFFF : 0));
    }
#endif
    emit(v, nv, tex != 0, tpage, clut, semi, z);
}

static void do_rect(const u32 *w, int len)
{
    u32 cmd = w[0] >> 24;
    int tex = cmd & 4, semi = (cmd & 2) ? (draw_tpage >> 5) & 3 : -1, raw = cmd & 1, size = (cmd >> 3) & 3;
    int need = 2 + (tex ? 1 : 0) + (size == 0 ? 1 : 0), k = 2, wd, ht;
    float x0, y0, u0 = 0, v0 = 0;
    u16 clut = 0;
    vtx_t v[4];
    u32 c;
    int i;

    if (len < need)
        return;
    if (tex) {
        clut = (u16) (w[k] >> 16);
        u0 = (float) (w[k] & 0xFF);
        v0 = (float) ((w[k] >> 8) & 0xFF);
        k++;
    }
    if (size == 0) {
        wd = (int) (w[k] & 0x3FF);
        ht = (int) ((w[k] >> 16) & 0x1FF);
    } else
        wd = ht = size == 1 ? 1 : size == 2 ? 8 : 16;
    vxy(&v[0], w[1]);
    x0 = v[0].x;
    y0 = v[0].y;
    c = color(w[0], tex, raw, semi);
    for (i = 0; i < 4; i++) {
        v[i].x = x0 + ((i & 1) ? wd * sx : 0);
        v[i].y = y0 + ((i & 2) ? ht * sy : 0);
        v[i].u = (u0 + ((i & 1) ? wd : 0)) / 256.0f;
        v[i].v = (v0 + ((i & 2) ? ht : 0)) / 256.0f;
        v[i].argb = c;
    }
    emit(v, 4, tex != 0, draw_tpage, clut, semi, NULL);
}

static void do_line(const u32 *w, int len)
{
    u32 cmd = w[0] >> 24;
    int gour = cmd & 0x10, semi = (cmd & 2) ? (draw_tpage >> 5) & 3 : -1;
    vtx_t a, b, v[4];
    float dx, dy;
    int i;

    if (len < (gour ? 4 : 3) || (cmd & 8))
        return;                     /* polylines: not used by the game */
    vxy(&a, w[1]);
    vxy(&b, gour ? w[3] : w[2]);
    a.argb = color(w[0], 0, 0, semi);
    b.argb = color(gour ? w[2] : w[0], 0, 0, semi);
    dx = b.x - a.x;
    dy = b.y - a.y;
    /* a quad one PlayStation pixel thick, across the main direction */
    if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy)) { dx = 0; dy = sy; } else { dx = sx; dy = 0; }
    v[0] = a; v[1] = b; v[2] = a; v[3] = b;
    v[2].x += dx; v[2].y += dy; v[3].x += dx; v[3].y += dy;
    for (i = 0; i < 4; i++)
        v[i].u = v[i].v = 0;
    emit(v, 4, 0, 0, 0, semi, NULL);
}

static void do_fill(const u32 *w, int len)
{
    vtx_t v[4];
    int x, y, wd, ht, i;
    if (len < 3)
        return;
    x = (int) (w[1] & 0x3F0);
    y = (int) ((w[1] >> 16) & 0x1FF);
    wd = (int) (((w[2] & 0x3FF) + 15) & ~15);
    ht = (int) ((w[2] >> 16) & 0x1FF);
    for (i = 0; i < 4; i++) {
        v[i].x = (float) (x - area_x + ((i & 1) ? wd : 0)) * sx;
        v[i].y = (float) (y - area_y + ((i & 2) ? ht : 0)) * sy;
        v[i].u = v[i].v = 0;
        v[i].argb = color(w[0], 0, 0, -1);
    }
    emit(v, 4, 0, 0, 0, -1, NULL);
}

/* PowerVR has no clip rectangle to the pixel: what is drawn under a narrowed clip is covered afterwards, outside the
 * clip, with black (the cleared background the PlayStation leaves there), once the clip changes or the OT ends. */
static void bar(int x0, int y0, int x1, int y1)
{
    vtx_t v[4];
    int i;
    if (x1 <= x0 || y1 <= y0)
        return;
    for (i = 0; i < 4; i++) {
        v[i].x = (float) ((i & 1) ? x1 : x0) * sx;
        v[i].y = (float) ((i & 2) ? y1 : y0) * sy;
        v[i].u = v[i].v = 0;
        v[i].argb = 0xFF000000;
    }
    emit(v, 4, 0, 0, 0, -1, NULL);
}

static void bars_flush(void)
{
    if (!bar_on)
        return;
    bar_on = 0;
    in_bars = 1;
    bar(0, 0, area_w, bar_y0);
    bar(0, bar_y1 + 1, area_w, area_h);
    bar(0, bar_y0, bar_x0, bar_y1 + 1);
    bar(bar_x1 + 1, bar_y0, area_w, bar_y1 + 1);
    in_bars = 0;
}

/* -> 0 when nothing may be drawn (an empty clip) */
static int clip_check(void)
{
    int x0 = clip_x0 - area_x, y0 = clip_y0 - area_y, x1 = clip_x1 - area_x, y1 = clip_y1 - area_y;
    if (in_bars)
        return 1;
    if (x1 < x0 || y1 < y0)
        return 0;
    if (bar_on && (bar_x0 != x0 || bar_y0 != y0 || bar_x1 != x1 || bar_y1 != y1))
        bars_flush();
    if (!bar_on && (x0 > 0 || y0 > 0 || x1 < area_w - 1 || y1 < area_h - 1)) {
        bar_on = 1;
        bar_x0 = x0; bar_y0 = y0; bar_x1 = x1; bar_y1 = y1;
    }
    return 1;
}

static void gp0(const u32 *w, int len)
{
    while (len > 0) {
        u32 cmd = w[0] >> 24;
        int used = 1;

        if (cmd >= 0x20 && cmd < 0x40) {
            int nv = (cmd & 8) ? 4 : 3;
            used = 1 + nv + ((cmd & 4) ? nv : 0) + ((cmd & 0x10) ? nv - 1 : 0);
            do_poly(w, len);
            stat_prims++;
        } else if (cmd >= 0x40 && cmd < 0x60) {
            used = (cmd & 0x10) ? 4 : 3;
            do_line(w, len);
            stat_prims++;
        } else if (cmd >= 0x60 && cmd < 0x80) {
            used = 2 + ((cmd & 4) ? 1 : 0) + (((cmd >> 3) & 3) == 0 ? 1 : 0);
            do_rect(w, len);
            stat_prims++;
        } else if (cmd == 0x02) {
            used = 3;
            GLOG(0x02000000u ^ (len > 2 ? w[1] * 31 + w[2] : 0), "rr: gl fill %08lx %08lx %08lx area %d,%d f%lu\n",
                 (unsigned long) w[0], (unsigned long) (len > 1 ? w[1] : 0), (unsigned long) (len > 2 ? w[2] : 0),
                 area_x, area_y, (unsigned long) stat_frames);
            do_fill(w, len);
        } else if (cmd == 0xE1) {
            draw_tpage = (int) (w[0] & 0xFFF);
        } else if (cmd == 0xE3) {
            clip_x0 = (int) (w[0] & 0x3FF);
            clip_y0 = (int) ((w[0] >> 10) & 0x1FF);
            GLOG(w[0], "rr: gl E3 %d,%d\n", clip_x0, clip_y0);
        } else if (cmd == 0xE4) {
            clip_x1 = (int) (w[0] & 0x3FF);
            clip_y1 = (int) ((w[0] >> 10) & 0x1FF);
            GLOG(w[0], "rr: gl E4 %d,%d\n", (int) (w[0] & 0x3FF), (int) ((w[0] >> 10) & 0x1FF));
        } else if (cmd == 0xE5) {
            ofs_x = sext11((int) (w[0] & 0x7FF));
            ofs_y = sext11((int) ((w[0] >> 11) & 0x7FF));
            GLOG(w[0], "rr: gl E5 %d,%d\n", ofs_x, ofs_y);
        } else if (cmd == 0xA0) {
            used = len;             /* image upload inside the OT: not used by the game */
            GLOG(0xA0000000u, "rr: gl A0 in OT\n");
        } else if (cmd == 0xE2) {
            draw_tw = w[0] & 0xFFFFF;
            GLOG(w[0], "rr: gl E2 %06lx f%lu\n", (unsigned long) (w[0] & 0xFFFFFF), (unsigned long) stat_frames);
        } else if (cmd != 0 && cmd != 0xE6) {
            GLOG(cmd << 24, "rr: gl cmd %02lx %08lx %08lx %08lx len %d\n", (unsigned long) cmd, (unsigned long) w[0],
                 (unsigned long) (len > 1 ? w[1] : 0), (unsigned long) (len > 2 ? w[2] : 0), len);
        }
        w += used;
        len -= used;
    }
}

#ifndef RR_FPS
#define RR_FPS 1
#endif
#if RR_FPS
/* Frames per second at the top right, as in F-Zero X and Virtua Racing (RR_FPS=0 leaves it out): the game's frames
 * (DrawOTag calls) per second, measured every half second. Green at 29 or more (the game's full speed is 30),
 * yellow from 20, red below. Sent last in the translucent list: drawn over everything. */
static void fps_rect(float x0, float y0, float x1, float y1, float z, uint32_t argb)
{
    int i;
    for (i = 0; i < 4; i++) {
        pvr_vertex_t *v = (pvr_vertex_t *) pvr_dr_target();
        v->flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        v->x = (i & 1) ? x1 : x0;
        v->y = (i & 2) ? y1 : y0;
        v->z = z;
        v->u = v->v = 0;
        v->argb = argb;
        v->oargb = 0;
        pvr_dr_commit(v);
    }
}

static void fps_draw(void)
{
    static const unsigned char seg[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
    static uint64_t last;
    static uint32_t frames, shown = 30;
    const float W = 12, H = 22, T = 3, GAP = 5, y = 12, zb = cur_z + 10.0f, z = cur_z + 20.0f;
    uint64_t now = timer_us_gettime64();
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    int digits[3], nd = 0, n, d;
    float x;
    uint32_t col;

    frames++;
    if (last == 0)
        last = now;
    else if (now - last >= 500000) {
        shown = (uint32_t) ((frames * 1000000ull + (now - last) / 2) / (now - last));
        frames = 0;
        last = now;
    }
    col = shown >= 29 ? 0xFF20FF20 : shown >= 20 ? 0xFFFFFF20 : 0xFFFF3030;
    pvr_poly_cxt_col(&cxt, PVR_LIST_TR_POLY);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
    pvr_poly_compile(&hdr, &cxt);
    {
        uint32_t *d = pvr_dr_target(), *h = (uint32_t *) &hdr;
        for (n = 0; n < 8; n++)
            d[n] = h[n];
        pvr_dr_commit(d);
    }
    n = shown > 999 ? 999 : (int) shown;
    do {
        digits[nd++] = n % 10;
        n /= 10;
    } while (n > 0);
    x = 640 - 12 - nd * (W + GAP) + GAP;
    fps_rect(x - 4, y - 4, 640 - 8, y + H + 4, zb, 0xFF202020);
    for (d = nd - 1; d >= 0; d--, x += W + GAP) {
        unsigned m = seg[digits[d]];
        if (m & 0x01) fps_rect(x, y, x + W, y + T, z, col);
        if (m & 0x02) fps_rect(x + W - T, y, x + W, y + H / 2, z, col);
        if (m & 0x04) fps_rect(x + W - T, y + H / 2, x + W, y + H, z, col);
        if (m & 0x08) fps_rect(x, y + H - T, x + W, y + H, z, col);
        if (m & 0x10) fps_rect(x, y + H / 2, x + T, y + H, z, col);
        if (m & 0x20) fps_rect(x, y, x + T, y + H / 2, z, col);
        if (m & 0x40) fps_rect(x, y + (H - T) / 2, x + W, y + (H + T) / 2, z, col);
    }
}
#endif

/* After the walk of the OT: the translucent list, sent as it went, is closed; then the opaque list's queue. */
static void submit(void)
{
    int i;

#if RR_FPS
    fps_draw();
#endif
    pvr_list_finish();
    pvr_list_begin(PVR_LIST_OP_POLY);
    for (i = 0; i < n_op; i++)
        pvr_prim(&q_op[i], 32);
    pvr_list_finish();
    pvr_scene_finish();
    t_lap(T_SUB);
}

/* DrawOTag(u32 *ot): the OT and its primitives, linked by the low 24 bits of their addresses. */
u32 psx_DrawOTag(ARGS)
{
    u32 *p = rr_ptr(a0);
    int guard = 0;
    UNUSED; rr_check("DrawOTag");
    rr_save_frame();

    n_op = n_tr = 0;
    last_op.valid = last_tr.valid = 0;
    cur_z = 1.0f;
    t_lap(T_VS0);               /* the pad, PutDrawEnv... after VSync(0): counted with it */
    pvr_wait_render_done();     /* the palettes and textures of the frame before are no longer in use */
    t_lap(T_RDONE);
    pal_reset();
    pvr_wait_ready();
    t_lap(T_READY);
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_TR_POLY);
    RR_PROF_CONV_ON(1);
    while (p && guard++ < 200000) {
        u32 tag = *p, len = tag >> 24, next = tag & 0xFFFFFF;
        if (len)
            gp0(p + 1, (int) len);
        if (next == 0xFFFFFF)
            break;
        p = (u32 *) (uintptr_t) (0x8C000000u | next);
    }
    bars_flush();
    RR_PROF_CONV_ON(0);
    t_lap(T_CONV);
    submit();
    t_in_vs1 = 0;
    RR_PROF_ON(1);              /* the game's own work starts */
    if ((stat_frames & 127) == 127) {
        rr_log("rr: us/frame game %lu vs1 %lu vs0 %lu rdone %lu conv %lu ready %lu sub %lu\n",
               (unsigned long) (t_acc[T_GAME] / 128), (unsigned long) (t_acc[T_VS1] / 128),
               (unsigned long) (t_acc[T_VS0] / 128), (unsigned long) (t_acc[T_RDONE] / 128),
               (unsigned long) (t_acc[T_CONV] / 128), (unsigned long) (t_acc[T_READY] / 128),
               (unsigned long) (t_acc[T_SUB] / 128));
#ifdef RR_PROF
        {
            extern uint32_t rr_gte_rtp_n, rr_gte_rtp_slow;
            rr_log("rr: rtp per frame %lu (slow %lu)\n", (unsigned long) (rr_gte_rtp_n / 128),
                   (unsigned long) (rr_gte_rtp_slow / 128));
            extern uint32_t rr_gte_why[6];
            rr_log("rr: rtp slow: lm %lu of %lu m12 %lu m3 %lu h %lu screen %lu\n", (unsigned long) rr_gte_why[0] / 128,
                   (unsigned long) rr_gte_why[1] / 128, (unsigned long) rr_gte_why[2] / 128,
                   (unsigned long) rr_gte_why[3] / 128, (unsigned long) rr_gte_why[4] / 128,
                   (unsigned long) rr_gte_why[5] / 128);
            memset(rr_gte_why, 0, sizeof rr_gte_why);
            rr_gte_rtp_n = rr_gte_rtp_slow = 0;
            rr_prof_report(128);
        }
#endif
        memset(t_acc, 0, sizeof t_acc);
    }
    if ((++stat_frames & 255) == 1) {
        extern int rr_snd_keyons, rr_snd_calls, rr_music_underruns, rr_music_frames;
        rr_log("rr: frame %lu: %lu prims, op %d tr %d, %d queue overflows, %d palette overflows, key-ons %d of %d, "
               "music %d frames, %d underruns\n", (unsigned long) stat_frames, (unsigned long) stat_prims, n_op, n_tr,
               q_full, pal_overflow, rr_snd_keyons, rr_snd_calls, rr_music_frames, rr_music_underruns);
    }
    if ((stat_frames & 255) == 1)
        rr_log("rr: f%lu clut4 %lu clut8 %lu direct prims %lu, conversions %lu\n", (unsigned long) stat_frames,
               (unsigned long) stat_clut4, (unsigned long) stat_clut8, (unsigned long) stat_direct, (unsigned long) stat_conv);
    if ((stat_frames & 255) == 1) {
        rr_log("rr: f%lu faces whole %lu, subdivided %lu\n", (unsigned long) stat_frames,
               (unsigned long) rr_sub_quads, (unsigned long) rr_sub_orig);
        rr_sub_quads = rr_sub_orig = 0;
    }
    rr_nquads = 0;              /* the OT's packets are drawn: the next one's records start again */
    stat_clut4 = stat_clut8 = stat_direct = stat_conv = 0;
    stat_prims = 0;
    return 0;
}

/* ClearOTagR (forward in this game): ot[i] -> ot[i + 1], the last one ends the list. Returns the last entry. */
u32 psx_ClearOTagR(ARGS)
{
    u32 *ot = rr_ptr(a0), n = a1, i;
    UNUSED; rr_check("ClearOTagR");
    if (n == 0)
        return a0;
    for (i = 0; i + 1 < n; i++)
        ot[i] = ((u32) (uintptr_t) &ot[i + 1]) & 0xFFFFFF;
    ot[n - 1] = 0xFFFFFF;
    return (u32) (uintptr_t) &ot[n - 1];
}

/* PutDrawEnv(DRAWENV *env): clip RECT at +0, offset at +8, texture window +0xC, tpage +0x14, dtd/dfe/isbg +0x16..,
 * background colour +0x19. */
u32 psx_PutDrawEnv(ARGS)
{
    uint8_t *e = rr_ptr(a0);
    s16 *r = (s16 *) e;
    UNUSED; rr_check("PutDrawEnv");
    area_x = r[0];
    area_y = r[1];
    if (r[2] > 0) area_w = r[2];
    if (r[3] > 0) area_h = r[3];
    clip_x0 = area_x;
    clip_y0 = area_y;
    clip_x1 = area_x + area_w - 1;
    clip_y1 = area_y + area_h - 1;
    ofs_x = r[4];
    ofs_y = r[5];
    draw_tpage = *(u16 *) (e + 0x14);
    {   /* the texture window, RECT at +0xC in pixels -> E2's form */
        int twx = r[6], twy = r[7], tww = r[8], twh = r[9];
        u32 mx = tww > 0 && tww < 256 ? (u32) ((256 - tww) >> 3) & 31 : 0, my = twh > 0 && twh < 256 ? (u32) ((256 - twh) >> 3) & 31 : 0;
        draw_tw = mx | my << 5 | (u32) ((twx >> 3) & 31) << 10 | (u32) ((twy >> 3) & 31) << 15;
        if (!mx && !my)
            draw_tw = 0;
    }
    GLOG(0x10000000u ^ (u32) (r[0] | r[1] << 10 | r[3] << 20) ^ (u32) (r[2] << 7) ^ (u32) (r[4] * 977 + r[5] * 31337),
         "rr: gl f%lu DrawEnv clip %d,%d %dx%d ofs %d,%d isbg %d %02x%02x%02x dtd %d dfe %d\n",
         (unsigned long) stat_frames, r[0], r[1], r[2], r[3], r[4], r[5], e[0x18], e[0x19], e[0x1A], e[0x1B], e[0x16], e[0x17]);
    sx = 640.0f / (float) area_w;
    sy = 480.0f / (float) area_h;
    if (e[0x18])
        pvr_set_bg_color(e[0x19] / 255.0f, e[0x1A] / 255.0f, e[0x1B] / 255.0f);
    return a0;
}

u32 psx_PutDispEnv(ARGS)
{
#ifdef RR_GPULOG
    s16 *r = rr_ptr(a0);
    GLOG(0x20000000u ^ (u32) (r[0] | r[1] << 10 | r[3] << 20) ^ (u32) (r[4] * 977 + r[5] * 31337 + r[6] * 7 + r[7] * 101),
         "rr: gl f%lu DispEnv disp %d,%d %dx%d screen %d,%d %dx%d\n", (unsigned long) stat_frames, r[0], r[1], r[2], r[3],
         r[4], r[5], r[6], r[7]);
#endif
    UNUSED;
    return a0;
}
u32 psx_SetVideoMode(ARGS) { UNUSED; return 0; }          /* ResetGraph(3) in main */
u32 psx_func_80045750(ARGS) { UNUSED; return 0; }        /* SetDispMask */
u32 psx_func_80045790(ARGS) { UNUSED; return 0; }        /* DrawSync */

/* ------------------------------------------------------------------------------------------------------------ */
/* VSync                                                                                                        */

volatile uint32_t rr_vblank_count;
static uint64_t last_vsync_ns;

static void vblank(uint32_t code, void *data)
{
    (void) code;
    (void) data;
    rr_vblank_count++;
    thd_schedule(true);
}

/* VSync(0): wait for the next vertical blank. VSync(1): horizontal blanks since the last VSync(0) (263 a frame):
 * the game's main loop waits with it for its cadence (0x80 -> 120 lines, one frame; 0x180 -> two frames). */
u32 psx_VSync(ARGS)
{
    int mode = (int) a0;
    UNUSED; rr_check("VSync");
    if (mode == 1 && !t_in_vs1) {
        t_lap(T_GAME);
        t_in_vs1 = 1;
        RR_PROF_ON(0);
    }
    if (mode == 0)
        t_lap(t_in_vs1 ? T_VS1 : T_GAME);
    if (mode == 0)
        RR_PROF_ON(0);
    if (mode == 1)
        return (u32) ((timer_ns_gettime64() - last_vsync_ns) * 263 * 60 / 1000000000ull);
    if (mode == 0) {
        uint32_t v = rr_vblank_count;
        while (rr_vblank_count == v)
            thd_pass();
        rr_pad_poll();
        last_vsync_ns = timer_ns_gettime64();
        return rr_vblank_count;
    }
    return rr_vblank_count;
}

void rr_gpu_init(void)
{
    pvr_init_params_t params = {
        /* Everything goes to the translucent list: its object lists per 32x32 tile large (with 16 and 3 spare
         * blocks, busy places such as the suspension bridge ran out: rectangles of garbage in the sky, on the board
         * only; Flycast has no such limit). The opaque list stays empty. */
        .opb_sizes = { PVR_BINSIZE_8, PVR_BINSIZE_0, PVR_BINSIZE_32, PVR_BINSIZE_0, PVR_BINSIZE_0 },
        .vertex_buf_size = 1024 * 1024,
        .opb_overflow_count = 8,
        .autosort_disabled = 1,        /* the translucent list in the order sent: the OT's (emit) */
    };
    pvr_init(&params);
    pvr_set_pal_format(PVR_PAL_ARGB1555);
    pvr_set_bg_color(0, 0, 0);
    vblank_handler_add(vblank, NULL);
    last_vsync_ns = timer_ns_gettime64();
}
