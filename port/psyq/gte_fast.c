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

/* gte_rt_small: 1 when every entry of the rotation matrix is within +-0x4000 (then each RT*V product is within 2^29
 * and the sum of three within 2^31); gte_rt_big has a bit per entry beyond that. gte_write_ctrl calls gte_rt_check
 * with the register it wrote (two entries of RT; the only way the code sets RT). */
static u32 gte_rt_big;

static inline __attribute__((always_inline)) void gte_rt_check(int reg)
{
    int i = reg * 2;
    u32 m = gte_rt_big & ~(3u << i);
    if (!unr_ready) unr_init();   /* for rtp's own division, which does not check */
    if ((u32)(gte.RT[i] + 0x4000) > 0x8000u) m |= 1u << i;
    if (i + 1 < 9 && (u32)(gte.RT[i + 1] + 0x4000) > 0x8000u) m |= 2u << i;
    gte_rt_big = m;
    gte_rt_small = m == 0;
}

static void gte_rt_check_all(void)   /* (the test program, after setting RT by hand) */
{
    int r;
    for (r = 0; r < 5; r++)
        gte_rt_check(r);
}

#define FITS(v, lim) ((u32)((v) + (lim)) < 2u * (u32)(lim))   /* -lim <= v < lim */

/* gte_divide without its checks: h < 2 * sz (so sz > 0), the same table and steps. */
static inline __attribute__((always_inline)) u32 rtp_div(u32 h, u32 sz)
{
    u32 n, d, u, z = 0, t = sz;
    if (t < 0x100) { z += 8; t <<= 8; }
    if (t < 0x1000) { z += 4; t <<= 4; }
    if (t < 0x4000) { z += 2; t <<= 2; }
    if (t < 0x8000) z += 1;
    n = h << z;
    d = sz << z;
    u = unr_table[(d - 0x7FC0) >> 7] + 0x101;
    d = (0x2000080 - d * u) >> 8;
    d = (0x0000080 + d * u) >> 8;
    n = (u32)(((u64)n * d + 0x8000) >> 16);
    return n > 0x1FFFF ? 0x1FFFF : n;
}

#ifdef RR_PROF
u32 rr_gte_rtp_n, rr_gte_rtp_slow;   /* calls, and those that took the general path (shown by rr_gpu.c) */
#define RTP_COUNT(v) ((v)++)
#else
#define RTP_COUNT(v) ((void) 0)
#endif

/* sf = 1 (results >> 12), small matrix, translations within 2^30: the 44-bit sums stay below 2^43 (no MAC flag), and
 * TR * 0x1000 + S >> 12 is exactly TR + (S >> 12). Then, in registers:
 *  - the common case (lm = 0, nothing saturates or overflows: IR1-3 within 16 bits, 0 <= Z <= 0x7FFF, H < 2 * SZ3,
 *    SX and SY on screen): no FLAG bit changes, and MAC0 needs no check;
 *  - otherwise the general case, with the flags gathered in a register and stored once.
 * Anything else (sf = 0, a large matrix or translation) goes to rr-decomp's code, rtp_exact. */
static __attribute__((noinline)) void rtp(s16 vx, s16 vy, s16 vz, int sf, int lm, int last)
{
    s32 m1, m2, m3, x, y, lo, ir1, ir2, ir3;
    u32 h, n, sz, f;
    s64 sx, sy;

    RTP_COUNT(rr_gte_rtp_n);
    if (!sf || !gte_rt_small || !FITS(gte.TRX, 0x40000000) || !FITS(gte.TRY, 0x40000000) ||
        !FITS(gte.TRZ, 0x40000000)) {
        rtp_exact(vx, vy, vz, sf, lm, last);
        return;
    }
    m1 = gte.TRX + ((gte.RT[0] * vx + gte.RT[1] * vy + gte.RT[2] * vz) >> 12);
    m2 = gte.TRY + ((gte.RT[3] * vx + gte.RT[4] * vy + gte.RT[5] * vz) >> 12);
    m3 = gte.TRZ + ((gte.RT[6] * vx + gte.RT[7] * vy + gte.RT[8] * vz) >> 12);
    h = gte.H;
    if (!lm && ((u32)(m1 + 0x8000) | (u32)(m2 + 0x8000)) < 0x10000u && (u32)m3 < 0x8000u && h < (u32)m3 * 2) {
        n = rtp_div(h, (u32)m3);
        sx = (s64)(s32)n * m1 + gte.OFX;
        sy = (s64)(s32)n * m2 + gte.OFY;
        x = (s32)(sx >> 16);
        y = (s32)(sy >> 16);
        if (((u32)(x + 0x400) | (u32)(y + 0x400)) < 0x800u) {
            gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
            gte.IR1 = (s16)m1; gte.IR2 = (s16)m2; gte.IR3 = (s16)m3;
            push_sz((u16)m3);
            push_sxy((s16)x, (s16)y);
            gte.MAC0 = (s32)sy;              /* within 2^26: SY is on screen */
            if (last) {
                s64 dq = (s64)(s32)n * gte.DQA + gte.DQB;
                gte.MAC0 = mac0(dq);
                gte.IR0 = sat_ir0((s32)(dq >> 12));
            }
            return;
        }
    }
    RTP_COUNT(rr_gte_rtp_slow);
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
    /* n <= 0x1FFFF: one 32 x 32 -> 64 multiply (dmuls.l) each. */
    sx = (s64)(s32)n * ir1 + gte.OFX;
    sy = (s64)(s32)n * ir2 + gte.OFY;
    if (sx > (s64)0x7FFFFFFF || sy > (s64)0x7FFFFFFF) f |= F_MAC0_POS;
    if (sx < -(s64)0x80000000 || sy < -(s64)0x80000000) f |= F_MAC0_NEG;
    x = (s32)(sx >> 16); if (x > 0x3FF) { x = 0x3FF; f |= F_SX2; } else if (x < -0x400) { x = -0x400; f |= F_SX2; }
    y = (s32)(sy >> 16); if (y > 0x3FF) { y = 0x3FF; f |= F_SY2; } else if (y < -0x400) { y = -0x400; f |= F_SY2; }
    gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
    gte.IR1 = (s16)ir1; gte.IR2 = (s16)ir2; gte.IR3 = (s16)ir3;
    push_sz((u16)sz);
    push_sxy((s16)x, (s16)y);
    gte.MAC0 = (s32)sy;
    gte.FLAG |= f;
    if (last) {
        s64 dq = (s64)(s32)n * gte.DQA + gte.DQB;
        gte.MAC0 = mac0(dq);
        gte.IR0 = sat_ir0((s32)(dq >> 12));
    }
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
#undef FITS
