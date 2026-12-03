/* gte_fast.c - 32-bit paths for the two GTE operations that were most of a frame on the board: rtp (RTPS/RTPT, one
 * per vertex) and interp_far (the depth cue / fog of DPCS, DPCT, INTPL, DCPL, CDP...).
 *
 * rr-decomp's GTE does all of its sums in 64 bits, as the hardware's 44-bit accumulators require; the SH-4 has no
 * 64-bit arithmetic, and rtp came to 736 instructions. When the inputs are small enough that no sum can pass 31 bits,
 * the same results (values and FLAG bits) come out of 32-bit arithmetic: that is the case for the whole game in
 * practice (rotation matrices of 4.12 numbers, translations and far colours far from the limits). Anything else goes
 * to the original code, kept as rtp_exact / interp_far_exact.
 *
 * rtp and interp_far are noinline: one copy each, called from every RTPS/RTPT/DPCS... (inlined, each of those sites
 * grew by a kilobyte and a half, and the SH-4 of the NAOMI has 8 KB of instruction cache).
 *
 * Inserted by tools/gteinline.py into gte_impl.c before gte_command (it uses its helpers and the gte registers).
 */

#define FITS(v, lim) ((u32)((v) + (lim)) < 2u * (u32)(lim))   /* -lim <= v < lim */

/* gte_rt_small: 1 when every entry of the rotation matrix is within +-0x4000 (then each RT*V product is within 2^29
 * and the sum of three within 2^31); gte_rt_big has a bit per entry beyond that. gte_rtp_ok: that, and the
 * translation within 2^30 (rtp's 32-bit sums); gte_of_small: OFX and OFY within 2^25 (rtp's 32-bit SX, SY).
 * gte_write_ctrl keeps them: gte_rt_check with the RT register it wrote (two entries), gte_ok_update after TR or OF
 * (the only way the code sets them). */
static u32 gte_rt_big;
static int gte_rtp_ok, gte_of_small;
static u8 rtp_clz8[256];             /* leading zeros of a byte (of 1..255), for rtp_div */
static int rtp_ready;

static void rtp_init(void)
{
    int i;
    if (!unr_ready) unr_init();      /* rtp_div uses the same table as gte_divide, which fills it on first use */
    for (i = 1; i < 256; i++) {
        int z = 0;
        while (!((i << z) & 0x80)) z++;
        rtp_clz8[i] = (u8)z;
    }
    rtp_ready = 1;
}

static inline __attribute__((always_inline)) void gte_ok_update(void)
{
    gte_rtp_ok = gte_rt_small && FITS(gte.TRX, 0x40000000) && FITS(gte.TRY, 0x40000000) && FITS(gte.TRZ, 0x40000000);
    gte_of_small = FITS(gte.OFX, 0x2000000) && FITS(gte.OFY, 0x2000000);
}

static inline __attribute__((always_inline)) void gte_rt_check(int reg)
{
    int i = reg * 2;
    u32 m = gte_rt_big & ~(3u << i);
    if (!rtp_ready) rtp_init();
    if ((u32)(gte.RT[i] + 0x4000) > 0x8000u) m |= 1u << i;
    if (i + 1 < 9 && (u32)(gte.RT[i + 1] + 0x4000) > 0x8000u) m |= 2u << i;
    gte_rt_big = m;
    gte_rt_small = m == 0;
    gte_ok_update();
}

static void gte_rt_check_all(void)   /* (the test program, after setting RT, TR and OF by hand) */
{
    int r;
    for (r = 0; r < 5; r++)
        gte_rt_check(r);
}

/* gte_divide without its checks: h < 2 * sz (so sz > 0), the same table and steps. */
static inline __attribute__((always_inline)) u32 rtp_div(u32 h, u32 sz)
{
    u32 n, d, u, z;
    z = sz >> 8 ? rtp_clz8[sz >> 8] : 8 + rtp_clz8[sz];   /* leading zeros of sz as a 16-bit number */
    n = h << z;
    d = sz << z;
    u = unr_table[(d - 0x7FC0) >> 7] + 0x101;
    d = (0x2000080 - d * u) >> 8;
    d = (0x0000080 + d * u) >> 8;
    n = (u32)(((u64)n * d + 0x8000) >> 16);
    return n > 0x1FFFF ? 0x1FFFF : n;
}

#ifdef RR_PROF
u32 rr_gte_rtp_n, rr_gte_rtp_slow, rr_gte_why[6];   /* calls, and those that took the general path (shown by rr_gpu.c) */
#define RTP_COUNT(v) ((v)++)
#else
#define RTP_COUNT(v) ((void) 0)
#endif

/* The end of a vertex with DQ (RTPS, the last of RTPT): the depth cue. 32-bit when DQA and DQB are small enough for
 * N * DQA + DQB to stay within 31 bits (no MAC0 flag then). */
static inline __attribute__((always_inline)) void rtp_dq(u32 n)
{
    s32 a = gte.DQA, b = gte.DQB, d;
    if ((u32)(a + 0x3F00) < 0x7E00u && (u32)(b + 0x2000000) < 0x4000000u) {
        d = (s32)n * a + b;
        gte.MAC0 = d;
        d >>= 12;
    } else {
        s64 dq = (s64)(s32)n * a + b;
        gte.MAC0 = mac0(dq);
        d = (s32)(dq >> 12);
    }
    gte.IR0 = sat_ir0(d);
}

/* The common case of a vertex, in 32 bits: lm = 0, IR1-2 within 16 bits, 0 <= Z <= 0x7FFF, H < 2 * SZ3, OFX and OFY
 * within 2^25 and RTP_32 (then N * IR + OF stays within 31 bits), SX and SY on screen: nothing saturates, no FLAG
 * bit changes. The callers check sf, gte_rtp_ok, gte_of_small and lm. */
/* a[0] * b[0] + a[1] * b[1] + a[2] * b[2] of two rows of three s16 (a row of RT and a vertex). On the SH-4, three
 * mac.w, which read both operands from memory and accumulate the products: no loads into registers, one instruction
 * per product (the sum is within 2^31 when gte_rtp_ok: in 32-bit saturation mode or not, the same MACL). */
static inline __attribute__((always_inline)) s32 dot3(const s16 *a, const s16 *b)
{
#ifdef __sh__
    s32 r;
    __asm__("clrmac" "\n\t" "mac.w @%1+,@%2+" "\n\t" "mac.w @%1+,@%2+" "\n\t" "mac.w @%1+,@%2+" "\n\t" "sts macl,%0"
            : "=r"(r), "+r"(a), "+r"(b)
            : "m"(*(const s16 (*)[3])a), "m"(*(const s16 (*)[3])b)
            : "mach", "macl");
    return r;
#else
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
#endif
}

#define RTP_MAC(v)                       \
    m1 = gte.TRX + (dot3(&gte.RT[0], (v)) >> 12); \
    m2 = gte.TRY + (dot3(&gte.RT[3], (v)) >> 12); \
    m3 = gte.TRZ + (dot3(&gte.RT[6], (v)) >> 12)
#define RTP_COMMON(h) \
    (((u32)(m1 + 0x8000) | (u32)(m2 + 0x8000)) < 0x10000u && (u32)m3 < 0x8000u && (h) < (u32)m3 * 2)
/* N * IR + OF within 31 bits: N below 0xFC00 (the vertex farther than H) with IR within 16 bits, or IR within
 * +-0x3F00 whatever N (N <= 0x1FFFF); OF within 2^25 */
#define RTP_32(n, a, b) ((n) < 0xFC00u || ((u32)((a) + 0x3F00) | (u32)((b) + 0x3F00)) < 0x7E00u)

/* sf = 1 (results >> 12), small matrix, translations within 2^30 (gte_rtp_ok): the 44-bit sums stay below 2^43 (no
 * MAC flag), and TR * 0x1000 + S >> 12 is exactly TR + (S >> 12). Then, in registers, the common case above, or the
 * general one with the flags gathered in a register and stored once. Anything else (sf = 0, a large matrix or
 * translation) goes to rr-decomp's code, rtp_exact. */
static __attribute__((noinline)) void rtp(const s16 *v, int sf, int lm, int last)
{
    s32 m1, m2, m3, x, y, lo, ir1, ir2, ir3;
    u32 h, n, sz, f;
    s64 sx, sy;

    RTP_COUNT(rr_gte_rtp_n);
    if (!sf || !gte_rtp_ok) {
        rtp_exact(v[0], v[1], v[2], sf, lm, last);
        return;
    }
    RTP_MAC(v);
    h = gte.H;
    if (!lm && gte_of_small && RTP_COMMON(h)) {
        n = rtp_div(h, (u32)m3);
        x = (s32)n * m1 + gte.OFX;
        y = (s32)n * m2 + gte.OFY;
        if (RTP_32(n, m1, m2) && (((u32)((x >> 16) + 0x400)) | ((u32)((y >> 16) + 0x400))) < 0x800u) {
            gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
            gte.IR1 = (s16)m1; gte.IR2 = (s16)m2; gte.IR3 = (s16)m3;
            push_sz((u16)m3);
            push_sxy((s16)(x >> 16), (s16)(y >> 16));
            gte.MAC0 = y;
            if (last)
                rtp_dq(n);
            return;
        }
    }
    RTP_COUNT(rr_gte_rtp_slow);
#ifdef RR_PROF
    rr_gte_why[lm ? 0 : !gte_of_small ? 1 : ((u32)(m1 + 0x3F00) | (u32)(m2 + 0x3F00)) >= 0x7E00u ? 2 :
               (u32)m3 >= 0x8000u ? 3 : h >= (u32)m3 * 2 ? 4 : 5]++;
#endif
    f = 0;
    lo = lm ? 0 : -0x8000;
    ir1 = m1; if (m1 > 0x7FFF) { ir1 = 0x7FFF; f |= F_IR1; } else if (m1 < lo) { ir1 = lo; f |= F_IR1; }
    ir2 = m2; if (m2 > 0x7FFF) { ir2 = 0x7FFF; f |= F_IR2; } else if (m2 < lo) { ir2 = lo; f |= F_IR2; }
    /* IR3: the flag on the unshifted value (the same as m3 when sf = 1), the value as in rtp_exact. */
    if (m3 < -0x8000 || m3 > 0x7FFF) f |= F_IR3;
    ir3 = m3 > 0x7FFF ? 0x7FFF : m3 < lo ? lo : m3;
    sz = (u32)m3;
    if (m3 > 0xFFFF) { sz = 0xFFFF; f |= F_SZ3; } else if (m3 < 0) { sz = 0; f |= F_SZ3; }
    if (h >= sz * 2) { n = 0x1FFFF; f |= F_DIV; } else n = rtp_div(h, sz);
    if (gte_of_small && RTP_32(n, ir1, ir2)) {
        /* (the usual case here: a vertex off the screen's sides, or beyond Z 0x7FFF) no MAC0 flag */
        x = (s32)n * ir1 + gte.OFX;
        y = (s32)n * ir2 + gte.OFY;
        sy = y;
        x >>= 16;
        y >>= 16;
    } else {
        /* n <= 0x1FFFF: one 32 x 32 -> 64 multiply (dmuls.l) each. */
        sx = (s64)(s32)n * ir1 + gte.OFX;
        sy = (s64)(s32)n * ir2 + gte.OFY;
        if (sx > (s64)0x7FFFFFFF || sy > (s64)0x7FFFFFFF) f |= F_MAC0_POS;
        if (sx < -(s64)0x80000000 || sy < -(s64)0x80000000) f |= F_MAC0_NEG;
        x = (s32)(sx >> 16);
        y = (s32)(sy >> 16);
    }
    if (x > 0x3FF) { x = 0x3FF; f |= F_SX2; } else if (x < -0x400) { x = -0x400; f |= F_SX2; }
    if (y > 0x3FF) { y = 0x3FF; f |= F_SY2; } else if (y < -0x400) { y = -0x400; f |= F_SY2; }
    gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
    gte.IR1 = (s16)ir1; gte.IR2 = (s16)ir2; gte.IR3 = (s16)ir3;
    push_sz((u16)sz);
    push_sxy((s16)x, (s16)y);
    gte.MAC0 = (s32)sy;
    gte.FLAG |= f;
    if (last)
        rtp_dq(n);
}

/* RTPT: while the vertices are the common case, worked out in registers; when all three are, the stacks are written
 * once (SZ0 = the old SZ3, SZ1-3, SXY0-2) with MAC1-3, IR1-3 and MAC0 of the last, as three rtp calls leave them.
 * From the first vertex that is not on, rtp itself, after pushing the ones before as rtp would have (they changed
 * no flag, and each rtp sets MAC, IR and MAC0 again). */
static __attribute__((noinline)) void rtpt(int sf, int lm)
{
    s32 m1 = 0, m2 = 0, m3 = 0, x, y = 0, sx[3], sy[3], sz[3];
    u32 h = gte.H, n = 0;
    int j = 0, k;
    const s16 *v = &gte.VX0;

    if (sf && !lm && gte_rtp_ok && gte_of_small) {
        for (; j < 3; j++) {
            RTP_MAC(v + j * 3);
            if (!RTP_COMMON(h))
                break;
            n = rtp_div(h, (u32)m3);
            x = (s32)n * m1 + gte.OFX;
            y = (s32)n * m2 + gte.OFY;
            sx[j] = x >> 16;
            sy[j] = y >> 16;
            if (!RTP_32(n, m1, m2) || ((u32)(sx[j] + 0x400) | (u32)(sy[j] + 0x400)) >= 0x800u)
                break;
            sz[j] = m3;
        }
        if (j == 3) {
#ifdef RR_PROF
            rr_gte_rtp_n += 3;
#endif
            gte.SZ0 = gte.SZ3; gte.SZ1 = (u16)sz[0]; gte.SZ2 = (u16)sz[1]; gte.SZ3 = (u16)sz[2];
            gte.SX0 = (s16)sx[0]; gte.SY0 = (s16)sy[0];
            gte.SX1 = (s16)sx[1]; gte.SY1 = (s16)sy[1];
            gte.SX2 = (s16)sx[2]; gte.SY2 = (s16)sy[2];
            gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
            gte.IR1 = (s16)m1; gte.IR2 = (s16)m2; gte.IR3 = (s16)m3;
            gte.MAC0 = y;
            rtp_dq(n);
            return;
        }
        for (k = 0; k < j; k++) {
#ifdef RR_PROF
            rr_gte_rtp_n++;
#endif
            push_sz((u16)sz[k]);
            push_sxy((s16)sx[k], (s16)sy[k]);
        }
    }
    for (; j < 3; j++)
        rtp(v + j * 3, sf, lm, j == 2);
}
#undef RTP_MAC
#undef RTP_COMMON
#undef RTP_32

/* mat_vec (MVMVA, and the lighting's two products): as rtp, sf = 1, a matrix with every entry within +-0x4000
 * (gte_rt_small, gte_llm_small, gte_lcm_small) and the added vector within 2^30: the sums fit 32 bits, no MAC flag,
 * and T * 0x1000 + S >> 12 is T + (S >> 12). The IR flags gathered in a register. Anything else: mat_vec_exact. */
static int gte_llm_small, gte_lcm_small;

static void gte_m_check(void)   /* after a write to LLM or LCM */
{
    int i;
    u32 a = 0, b = 0;
    for (i = 0; i < 9; i++) {
        a |= (u32)(gte.LLM[i] + 0x4000) > 0x8000u;
        b |= (u32)(gte.LCM[i] + 0x4000) > 0x8000u;
    }
    gte_llm_small = !a;
    gte_lcm_small = !b;
}

static __attribute__((noinline)) void mat_vec(const s16 *m, s16 vx, s16 vy, s16 vz, s32 t0, s32 t1, s32 t2, int sf,
                                              int lm)
{
    s32 x, y, z, lo;
    u32 f = 0;
    int small = m == gte.RT ? gte_rt_small : m == gte.LLM ? gte_llm_small : gte_lcm_small;

    if (!sf || !small || !FITS(t0, 0x40000000) || !FITS(t1, 0x40000000) || !FITS(t2, 0x40000000)) {
        mat_vec_exact(m, vx, vy, vz, t0, t1, t2, sf, lm);
        return;
    }
    x = t0 + ((m[0] * vx + m[1] * vy + m[2] * vz) >> 12);
    y = t1 + ((m[3] * vx + m[4] * vy + m[5] * vz) >> 12);
    z = t2 + ((m[6] * vx + m[7] * vy + m[8] * vz) >> 12);
    gte.MAC1 = x; gte.MAC2 = y; gte.MAC3 = z;
    lo = lm ? 0 : -0x8000;
    if (x > 0x7FFF) { x = 0x7FFF; f |= F_IR1; } else if (x < lo) { x = lo; f |= F_IR1; }
    if (y > 0x7FFF) { y = 0x7FFF; f |= F_IR2; } else if (y < lo) { y = lo; f |= F_IR2; }
    if (z > 0x7FFF) { z = 0x7FFF; f |= F_IR3; } else if (z < lo) { z = lo; f |= F_IR3; }
    gte.IR1 = (s16)x; gte.IR2 = (s16)y; gte.IR3 = (s16)z;
    gte.FLAG |= f;
}

/* interp_far (the depth cue / fog of DPCS, DPCT, INTPL, DCPL, CDP...), as rtp: sf = 1, far colour within 2^18
 * (FC << 12 within 2^30), inputs within 2^30 (DPCS: colour << 16; INTPL: IR << 12; DCPL, CDP: colour x IR << 4):
 * every difference and IR x IR0 + in stays within 2^31, so no MAC flag. Then in registers: the common case (no
 * clamp: the differences within 16 bits, each result within 0..0xFFF, whatever lm) changes no FLAG bit; the general
 * one gathers the flags in a register. Anything else goes to rr-decomp's code, interp_far_exact. */
static __attribute__((noinline)) void interp_far(int sf, int lm, s32 r, s32 g, s32 b)
{
    s32 i1, i2, i3, m1, m2, m3, lo, c1, c2, c3;
    u32 f;

    if (!sf || !FITS(gte.RFC, 0x40000) || !FITS(gte.GFC, 0x40000) || !FITS(gte.BFC, 0x40000) ||
        !FITS(r, 0x40000000) || !FITS(g, 0x40000000) || !FITS(b, 0x40000000)) {
        interp_far_exact(sf, lm, r, g, b);
        return;
    }
    i1 = ((gte.RFC << 12) - r) >> 12;
    i2 = ((gte.GFC << 12) - g) >> 12;
    i3 = ((gte.BFC << 12) - b) >> 12;
    f = 0;
    if (((u32)(i1 + 0x8000) | (u32)(i2 + 0x8000) | (u32)(i3 + 0x8000)) >= 0x10000u) {
        if (i1 > 0x7FFF) { i1 = 0x7FFF; f |= F_IR1; } else if (i1 < -0x8000) { i1 = -0x8000; f |= F_IR1; }
        if (i2 > 0x7FFF) { i2 = 0x7FFF; f |= F_IR2; } else if (i2 < -0x8000) { i2 = -0x8000; f |= F_IR2; }
        if (i3 > 0x7FFF) { i3 = 0x7FFF; f |= F_IR3; } else if (i3 < -0x8000) { i3 = -0x8000; f |= F_IR3; }
    }
    m1 = (i1 * gte.IR0 + r) >> 12;
    m2 = (i2 * gte.IR0 + g) >> 12;
    m3 = (i3 * gte.IR0 + b) >> 12;
    gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
    if (((u32)m1 | (u32)m2 | (u32)m3) < 0x1000u) {
        gte.IR1 = (s16)m1; gte.IR2 = (s16)m2; gte.IR3 = (s16)m3;
        push_rgb((u8)(m1 >> 4), (u8)(m2 >> 4), (u8)(m3 >> 4));
    } else {
        lo = lm ? 0 : -0x8000;
        gte.IR1 = (s16)(m1 > 0x7FFF ? (f |= F_IR1, 0x7FFF) : m1 < lo ? (f |= F_IR1, lo) : m1);
        gte.IR2 = (s16)(m2 > 0x7FFF ? (f |= F_IR2, 0x7FFF) : m2 < lo ? (f |= F_IR2, lo) : m2);
        gte.IR3 = (s16)(m3 > 0x7FFF ? (f |= F_IR3, 0x7FFF) : m3 < lo ? (f |= F_IR3, lo) : m3);
        c1 = m1 >> 4; if (c1 > 0xFF) { c1 = 0xFF; f |= F_R; } else if (c1 < 0) { c1 = 0; f |= F_R; }
        c2 = m2 >> 4; if (c2 > 0xFF) { c2 = 0xFF; f |= F_G; } else if (c2 < 0) { c2 = 0; f |= F_G; }
        c3 = m3 >> 4; if (c3 > 0xFF) { c3 = 0xFF; f |= F_B; } else if (c3 < 0) { c3 = 0; f |= F_B; }
        push_rgb((u8)c1, (u8)c2, (u8)c3);
    }
    gte.FLAG |= f;
}
#ifdef RR_PROF
/* rr_prof.c times this at start-up: n calls of rtpt on typical vertices, the code and data in the caches (what one
 * costs by itself, against its share of the profile). */
void rr_gte_bench(int n)
{
    int i;
    GTE save = gte;
    for (i = 0; i < 9; i++) gte.RT[i] = (s16)((i % 4) ? 0x123 : 0xF00);
    gte_rt_check_all();
    gte.TRX = 100; gte.TRY = -50; gte.TRZ = 3000; gte.H = 0x140; gte.OFX = 160 << 16; gte.OFY = 120 << 16;
    for (i = 0; i < n; i++) {
        gte.VX0 = (s16)(i & 0x3FF); gte.VY0 = (s16)(0x100 - (i & 0xFF)); gte.VZ0 = 0x200;
        gte.VX1 = (s16)(i & 0x1FF); gte.VY1 = 0x80; gte.VZ1 = (s16)(0x100 + (i & 0xFF));
        gte.VX2 = -0x40; gte.VY2 = (s16)(i & 0x7F); gte.VZ2 = 0x300;
        rtpt(1, 0);
    }
    gte = save;
}
#endif
#undef FITS
