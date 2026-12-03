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

/* 1 when every entry of the rotation matrix is within +-0x4000: then each RT*V product is within 2^29 and the sum of
 * three within 2^31. Kept up to date by gte_write_ctrl (the only way the code sets RT). */
static void gte_rt_check(void)
{
    int i;
    gte_rt_small = 1;
    for (i = 0; i < 9; i++)
        if (gte.RT[i] > 0x4000 || gte.RT[i] < -0x4000)
            gte_rt_small = 0;
}

#define FITS(v, lim) ((u32)((v) + (lim)) < 2u * (u32)(lim))   /* -lim <= v < lim */

static __attribute__((noinline)) void rtp(s16 vx, s16 vy, s16 vz, int sf, int lm, int last)
{
    s32 m1, m2, m3;
    u32 h_sz3;
    s64 sx, sy;

    /* sf = 1 (results >> 12), small matrix, translations within 2^30: the 44-bit sums stay below 2^43 (no MAC
     * flag), and TR * 0x1000 + S >> 12 is exactly TR + (S >> 12). */
    if (!sf || !gte_rt_small || !FITS(gte.TRX, 0x40000000) || !FITS(gte.TRY, 0x40000000) ||
        !FITS(gte.TRZ, 0x40000000)) {
        rtp_exact(vx, vy, vz, sf, lm, last);
        return;
    }
    m1 = gte.TRX + ((gte.RT[0] * vx + gte.RT[1] * vy + gte.RT[2] * vz) >> 12);
    m2 = gte.TRY + ((gte.RT[3] * vx + gte.RT[4] * vy + gte.RT[5] * vz) >> 12);
    m3 = gte.TRZ + ((gte.RT[6] * vx + gte.RT[7] * vy + gte.RT[8] * vz) >> 12);
    gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
    gte.IR1 = sat_ir(1, m1, lm);
    gte.IR2 = sat_ir(2, m2, lm);
    /* IR3: the flag on the unshifted value (the same as m3 when sf = 1), the value as in rtp_exact. */
    if (m3 < -0x8000 || m3 > 0x7FFF) gte.FLAG |= F_IR3;
    gte.IR3 = (s16)(m3 > 0x7FFF ? 0x7FFF : (m3 < (lm ? 0 : -0x8000) ? (lm ? 0 : -0x8000) : m3));
    push_sz(sat_sz3(m3));
    h_sz3 = gte_divide(gte.H, gte.SZ3);
    /* h_sz3 <= 0x1FFFF: one 32 x 32 -> 64 multiply (dmuls.l) each. */
    sx = (s64)(s32)h_sz3 * gte.IR1 + gte.OFX;
    sy = (s64)(s32)h_sz3 * gte.IR2 + gte.OFY;
    gte.MAC0 = mac0(sx);
    push_sxy(sat_sxy(0, (s32)(sx >> 16)), sat_sxy(1, (s32)(sy >> 16)));
    gte.MAC0 = mac0(sy);
    if (last) {
        s64 dq = (s64)(s32)h_sz3 * gte.DQA + gte.DQB;
        gte.MAC0 = mac0(dq);
        gte.IR0 = sat_ir0((s32)(dq >> 12));
    }
}

static __attribute__((noinline)) void interp_far(int sf, int lm, s32 r, s32 g, s32 b)
{
    s32 i1, i2, i3, m1, m2, m3;

    /* sf = 1, far colour within 2^18 (FC << 12 within 2^30), inputs within 2^30 (DPCS: colour << 16; INTPL: IR << 12;
     * DCPL, CDP: colour x IR << 4): every difference and IR x IR0 + in stays within 2^31, so no MAC flag either. */
    if (!sf || !FITS(gte.RFC, 0x40000) || !FITS(gte.GFC, 0x40000) || !FITS(gte.BFC, 0x40000) ||
        !FITS(r, 0x40000000) || !FITS(g, 0x40000000) || !FITS(b, 0x40000000)) {
        interp_far_exact(sf, lm, r, g, b);
        return;
    }
    i1 = sat_ir(1, ((gte.RFC << 12) - r) >> 12, 0);
    i2 = sat_ir(2, ((gte.GFC << 12) - g) >> 12, 0);
    i3 = sat_ir(3, ((gte.BFC << 12) - b) >> 12, 0);
    m1 = (i1 * gte.IR0 + r) >> 12;
    m2 = (i2 * gte.IR0 + g) >> 12;
    m3 = (i3 * gte.IR0 + b) >> 12;
    gte.MAC1 = m1; gte.MAC2 = m2; gte.MAC3 = m3;
    gte.IR1 = sat_ir(1, m1, lm);
    gte.IR2 = sat_ir(2, m2, lm);
    gte.IR3 = sat_ir(3, m3, lm);
    push_rgb(sat_col(1, m1 >> 4), sat_col(2, m2 >> 4), sat_col(3, m3 >> 4));
}
#undef FITS
