#include <3ds.h>
#include <libpress.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef TEST_AUTO_FMV
u64 gProfMdecTicks = 0;
u64 gProfMdecWaitTicks = 0;
u64 gProfMdecWorkerTicks = 0;
u32 gProfMdecMbs = 0;
u32 gProfMdecBlocks = 0;
u32 gProfMdecDcBlocks = 0;
#endif

/* -------------------------------------------------------------------------
 * PS1 MDEC Quantization & Zigzag Tables
 * ------------------------------------------------------------------------- */
static const u8 kZagZig[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

/* Standard PS1 MDEC default quantization matrix (8x8 row-major). */
static const u8 kDefaultIqRaster[64] = {
     2, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83
};

/* Active MDEC quantization tables in zigzag order (matching MDEC CMD2). */
static u8 sIqY[64];
static u8 sIqC[64];
static bool sTablesInited = false;

/* 6 KiB YUV->BGR555 clamp & shift LUTs: index = clamp_input + 256 in [0..1023]. */
static u16 sYuvLutR[1024];
static u16 sYuvLutG[1024];
static u16 sYuvLutB[1024];
static bool sYuvLutInited = false;

static inline u8 clamp_u8(s32 v)
{
    if ((u32)v > 255U) {
        return (v < 0) ? 0 : 255;
    }
    return (u8)v;
}

static void init_yuv_luts(void)
{
    if (sYuvLutInited) {
        return;
    }
    for (int i = 0; i < 1024; i++) {
        u32 c = (u32)clamp_u8(i - 256) >> 3;
        sYuvLutR[i] = (u16)c;
        sYuvLutG[i] = (u16)(c << 5);
        sYuvLutB[i] = (u16)(c << 10);
    }
    sYuvLutInited = true;
}

static void reset_quant_tables(void)
{
    for (int k = 0; k < 64; k++) {
        u8 v = kDefaultIqRaster[kZagZig[k]];
        sIqY[k] = v;
        sIqC[k] = v;
    }
    init_yuv_luts();
    sTablesInited = true;
}

/* -------------------------------------------------------------------------
 * Fixed-Point 32-bit Integer 8x8 Scaled AAN IDCT (5 multiplies per 1D pass)
 *
 * Input coefficients are pre-scaled by 8 * aanscale[r] * aanscale[c] (Q3),
 * where aanscale[0] = 1 and aanscale[k] = sqrt(2) * cos(k * pi / 16) for k > 0.
 * 2D AAN produces 8 * 8 * orthonormal_2D_IDCT, divided by 64 (>> 6) on output.
 * ------------------------------------------------------------------------- */
#define AAN_FIX_1_082 1108 /* round(1.082392200 * 1024) */
#define AAN_FIX_1_414 1448 /* round(1.414213562 * 1024) */
#define AAN_FIX_1_848 1892 /* round(1.847759065 * 1024) */
#define AAN_FIX_2_613 2676 /* round(2.613125930 * 1024) */

static const u16 kAanScale2D_Q12[64] = {
    4096, 5681, 5352, 4816, 4096, 3218, 2217, 1130,
    5681, 7880, 7423, 6681, 5681, 4464, 3075, 1567,
    5352, 7423, 6992, 6293, 5352, 4205, 2896, 1477,
    4816, 6681, 6293, 5663, 4816, 3784, 2607, 1329,
    4096, 5681, 5352, 4816, 4096, 3218, 2217, 1130,
    3218, 4464, 4205, 3784, 3218, 2529, 1742,  888,
    2217, 3075, 2896, 2607, 2217, 1742, 1200,  612,
    1130, 1567, 1477, 1329, 1130,  888,  612,  312,
};

static inline s32 clamp_i32(s32 v, s32 lo, s32 hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline void aan_idct_1d(s32 d0, s32 d1, s32 d2, s32 d3,
                               s32 d4, s32 d5, s32 d6, s32 d7,
                               s32 out[8])
{
    s32 t10 = d0 + d4;
    s32 t11 = d0 - d4;
    s32 t13 = d2 + d6;
    s32 t12 = (((d2 - d6) * AAN_FIX_1_414 + 512) >> 10) - t13;

    s32 t0 = t10 + t13;
    s32 t3 = t10 - t13;
    s32 t1 = t11 + t12;
    s32 t2 = t11 - t12;

    s32 z13 = d5 + d3;
    s32 z10 = d5 - d3;
    s32 z11 = d1 + d7;
    s32 z12 = d1 - d7;

    s32 t7    = z11 + z13;
    s32 t11_o = ((z11 - z13) * AAN_FIX_1_414 + 512) >> 10;
    s32 z5    = ((z10 + z12) * AAN_FIX_1_848 + 512) >> 10;
    s32 t10_o = z5 - ((z12 * AAN_FIX_1_082 + 512) >> 10);
    s32 t12_o = z5 - ((z10 * AAN_FIX_2_613 + 512) >> 10);

    s32 t6 = t12_o - t7;
    s32 t5 = t11_o - t6;
    s32 t4 = t10_o - t5;

    out[0] = t0 + t7;
    out[7] = t0 - t7;
    out[1] = t1 + t6;
    out[6] = t1 - t6;
    out[2] = t2 + t5;
    out[5] = t2 - t5;
    out[3] = t3 + t4;
    out[4] = t3 - t4;
}

static inline void aan_idct_1d_top4(s32 d0, s32 d1, s32 d2, s32 d3, s32 out[8])
{
    s32 t13 = d2;
    s32 t12 = ((d2 * AAN_FIX_1_414 + 512) >> 10) - t13;

    s32 t0 = d0 + t13;
    s32 t3 = d0 - t13;
    s32 t1 = d0 + t12;
    s32 t2 = d0 - t12;

    s32 t7    = d1 + d3;
    s32 t11_o = ((d1 - d3) * AAN_FIX_1_414 + 512) >> 10;
    s32 z5    = ((d1 - d3) * AAN_FIX_1_848 + 512) >> 10;
    s32 t10_o = z5 - ((d1 * AAN_FIX_1_082 + 512) >> 10);
    s32 t12_o = z5 - (((-d3) * AAN_FIX_2_613 + 512) >> 10);

    s32 t6 = t12_o - t7;
    s32 t5 = t11_o - t6;
    s32 t4 = t10_o - t5;

    out[0] = t0 + t7;
    out[7] = t0 - t7;
    out[1] = t1 + t6;
    out[6] = t1 - t6;
    out[2] = t2 + t5;
    out[5] = t2 - t5;
    out[3] = t3 + t4;
    out[4] = t3 - t4;
}

static void idct_8x8(const s16 in[64], s8 out[64], u8 nz_rows)
{
    if (nz_rows == 1U) {
        s32 r0 = in[0], r1 = in[1], r2 = in[2], r3 = in[3];
        s32 r4 = in[4], r5 = in[5], r6 = in[6], r7 = in[7];
        if ((r1 | r2 | r3 | r4 | r5 | r6 | r7) == 0) {
            memset(out, (u8)(s8)clamp_i32((r0 + 32) >> 6, -128, 127), 64);
            return;
        }
        s32 r_out[8];
        if ((r4 | r5 | r6 | r7) == 0) {
            aan_idct_1d_top4(r0, r1, r2, r3, r_out);
        } else {
            aan_idct_1d(r0, r1, r2, r3, r4, r5, r6, r7, r_out);
        }
        for (int c = 0; c < 8; c++) {
            s8 dc = (s8)clamp_i32((r_out[c] + 32) >> 6, -128, 127);
            out[c +  0] = dc; out[c +  8] = dc; out[c + 16] = dc; out[c + 24] = dc;
            out[c + 32] = dc; out[c + 40] = dc; out[c + 48] = dc; out[c + 56] = dc;
        }
        return;
    }

    s32 tmp[64];

    if ((nz_rows & 0xF0U) == 0U) {
        /* Sparse fast path: only rows 0..3 have non-zero coefficients. */
        for (int r = 0; r < 4; r++) {
            s32 *dst = &tmp[r * 8];
            if (!(nz_rows & (1U << r))) {
                dst[0] = 0; dst[1] = 0; dst[2] = 0; dst[3] = 0;
                dst[4] = 0; dst[5] = 0; dst[6] = 0; dst[7] = 0;
                continue;
            }
            const s16 *row = &in[r * 8];
            s32 r0 = row[0], r1 = row[1], r2 = row[2], r3 = row[3];
            s32 r4 = row[4], r5 = row[5], r6 = row[6], r7 = row[7];

            if ((r1 | r2 | r3 | r4 | r5 | r6 | r7) == 0) {
                dst[0] = r0; dst[1] = r0; dst[2] = r0; dst[3] = r0;
                dst[4] = r0; dst[5] = r0; dst[6] = r0; dst[7] = r0;
            } else if ((r4 | r5 | r6 | r7) == 0) {
                aan_idct_1d_top4(r0, r1, r2, r3, dst);
            } else {
                aan_idct_1d(r0, r1, r2, r3, r4, r5, r6, r7, dst);
            }
        }

        for (int c = 0; c < 8; c++) {
            s32 c0 = tmp[c + 0], c1 = tmp[c + 8], c2 = tmp[c + 16], c3 = tmp[c + 24];
            if ((c1 | c2 | c3) == 0) {
                s8 dc = (s8)clamp_i32((c0 + 32) >> 6, -128, 127);
                out[c +  0] = dc; out[c +  8] = dc; out[c + 16] = dc; out[c + 24] = dc;
                out[c + 32] = dc; out[c + 40] = dc; out[c + 48] = dc; out[c + 56] = dc;
                continue;
            }
            s32 col_out[8];
            aan_idct_1d_top4(c0, c1, c2, c3, col_out);

            out[c +  0] = (s8)clamp_i32((col_out[0] + 32) >> 6, -128, 127);
            out[c +  8] = (s8)clamp_i32((col_out[1] + 32) >> 6, -128, 127);
            out[c + 16] = (s8)clamp_i32((col_out[2] + 32) >> 6, -128, 127);
            out[c + 24] = (s8)clamp_i32((col_out[3] + 32) >> 6, -128, 127);
            out[c + 32] = (s8)clamp_i32((col_out[4] + 32) >> 6, -128, 127);
            out[c + 40] = (s8)clamp_i32((col_out[5] + 32) >> 6, -128, 127);
            out[c + 48] = (s8)clamp_i32((col_out[6] + 32) >> 6, -128, 127);
            out[c + 56] = (s8)clamp_i32((col_out[7] + 32) >> 6, -128, 127);
        }
        return;
    }

    /* Pass 1: 1D AAN IDCT on rows (keeps Q3 scale + 2*sqrt(2) factor). */
    for (int r = 0; r < 8; r++) {
        s32 *dst = &tmp[r * 8];

        if (!(nz_rows & (1U << r))) {
            dst[0] = 0; dst[1] = 0; dst[2] = 0; dst[3] = 0;
            dst[4] = 0; dst[5] = 0; dst[6] = 0; dst[7] = 0;
            continue;
        }

        const s16 *row = &in[r * 8];
        s32 r0 = row[0], r1 = row[1], r2 = row[2], r3 = row[3];
        s32 r4 = row[4], r5 = row[5], r6 = row[6], r7 = row[7];

        if ((r1 | r2 | r3 | r4 | r5 | r6 | r7) == 0) {
            dst[0] = r0; dst[1] = r0; dst[2] = r0; dst[3] = r0;
            dst[4] = r0; dst[5] = r0; dst[6] = r0; dst[7] = r0;
            continue;
        }

        if ((r4 | r5 | r6 | r7) == 0) {
            aan_idct_1d_top4(r0, r1, r2, r3, dst);
        } else {
            aan_idct_1d(r0, r1, r2, r3, r4, r5, r6, r7, dst);
        }
    }

    /* Pass 2: 1D AAN IDCT on columns, dividing out 8 * 8 = 64 (>> 6). */
    for (int c = 0; c < 8; c++) {
        s32 c0 = tmp[c +  0], c1 = tmp[c +  8], c2 = tmp[c + 16], c3 = tmp[c + 24];
        s32 c4 = tmp[c + 32], c5 = tmp[c + 40], c6 = tmp[c + 48], c7 = tmp[c + 56];

        if ((c1 | c2 | c3 | c4 | c5 | c6 | c7) == 0) {
            s8 dc = (s8)clamp_i32((c0 + 32) >> 6, -128, 127);
            out[c +  0] = dc; out[c +  8] = dc; out[c + 16] = dc; out[c + 24] = dc;
            out[c + 32] = dc; out[c + 40] = dc; out[c + 48] = dc; out[c + 56] = dc;
            continue;
        }

        s32 col_out[8];
        aan_idct_1d(c0, c1, c2, c3, c4, c5, c6, c7, col_out);

        out[c +  0] = (s8)clamp_i32((col_out[0] + 32) >> 6, -128, 127);
        out[c +  8] = (s8)clamp_i32((col_out[1] + 32) >> 6, -128, 127);
        out[c + 16] = (s8)clamp_i32((col_out[2] + 32) >> 6, -128, 127);
        out[c + 24] = (s8)clamp_i32((col_out[3] + 32) >> 6, -128, 127);
        out[c + 32] = (s8)clamp_i32((col_out[4] + 32) >> 6, -128, 127);
        out[c + 40] = (s8)clamp_i32((col_out[5] + 32) >> 6, -128, 127);
        out[c + 48] = (s8)clamp_i32((col_out[6] + 32) >> 6, -128, 127);
        out[c + 56] = (s8)clamp_i32((col_out[7] + 32) >> 6, -128, 127);
    }
}

/* -------------------------------------------------------------------------
 * MDEC RLC Block & Macroblock Decoder
 * ------------------------------------------------------------------------- */
static inline s32 sign_extend_10(u16 v)
{
    return (s32)((s16)(v << 6)) >> 6;
}

static bool decode_rlc_block(const u16 **ptr_io, const u16 *end, const u8 qt[64], s8 spatial[64])
{
#ifdef TEST_AUTO_FMV
    gProfMdecBlocks++;
#endif
    const u16 *p = *ptr_io;
    if (p >= end) {
        memset(spatial, 0, 64);
        return false;
    }

    u16 first = *p++;
    u32 qscale = (first >> 10) & 0x3FU;
    s32 dc = sign_extend_10(first);
    s32 coeffs0 = clamp_i32((qscale == 0) ? (dc * 2) : (dc * (s32)qt[0]), -1024, 1023);

    /* Fast path: DC-only block (immediate EOB or end of stream). */
    if (p >= end || *p == 0xFE00U) {
#ifdef TEST_AUTO_FMV
        gProfMdecDcBlocks++;
#endif
        if (p < end) {
            p++;
        }
        *ptr_io = p;
        s32 dc2 = clamp_i32((coeffs0 + 4) >> 3, -128, 127);
        memset(spatial, (u8)(s8)dc2, 64);
        return true;
    }

    s16 coeffs[64];
    memset(coeffs, 0, sizeof(coeffs));
    coeffs[0] = (s16)(coeffs0 << 3);
    u8 nz_rows = (coeffs0 != 0) ? 1U : 0U;

    u32 k = 0;
    while (p < end) {
        u16 w = *p++;
        if (w == 0xFE00U) {
            break;
        }
        u32 run = (w >> 10) & 0x3FU;
        s32 level = sign_extend_10(w);
        k += run + 1U;
        if (k >= 64U) {
            /* Clamp / drain until EOB if a malformed block overflows 64 coeffs. */
            continue;
        }
        u32 dst_idx;
        s32 val;
        if (qscale == 0) {
            dst_idx = k;
            val = clamp_i32(level * 2, -1024, 1023);
        } else {
            dst_idx = kZagZig[k];
            s32 prod = level * (s32)qt[k] * (s32)qscale;
            s32 qval = (prod >= 0) ? ((prod + 4) >> 3) : -((-prod + 4) >> 3);
            val = clamp_i32(qval, -1024, 1023);
        }
        if (val != 0) {
            coeffs[dst_idx] = (s16)((val * (s32)kAanScale2D_Q12[dst_idx] + 256) >> 9);
            nz_rows |= (u8)(1U << (dst_idx >> 3));
        }
    }

    *ptr_io = p;
    if (nz_rows == 0U) {
        memset(spatial, 0, 64);
        return true;
    }
    idct_8x8(coeffs, spatial, nz_rows);
    return true;
}

static inline void yuv_quad_16bit(const s8 *y_top, const s8 *y_bot,
                                  s32 cr_v, s32 cb_v,
                                  u32 *dst_top, u32 *dst_bot, u32 stp_bit)
{
    s32 r_base = ((5743 * cr_v + 2048) >> 12) + 384;
    s32 g_base = ((-1408 * cb_v - 2926 * cr_v + 2048) >> 12) + 384;
    s32 b_base = ((7258 * cb_v + 2048) >> 12) + 384;

    const u16 *lr = &sYuvLutR[r_base];
    const u16 *lg = &sYuvLutG[g_base];
    const u16 *lb = &sYuvLutB[b_base];

    s32 yt0 = y_top[0], yt1 = y_top[1];
    u32 p0 = (u32)(lr[yt0] | lg[yt0] | lb[yt0]) | stp_bit;
    u32 p1 = (u32)(lr[yt1] | lg[yt1] | lb[yt1]) | stp_bit;
    *dst_top = p0 | (p1 << 16);

    s32 yb0 = y_bot[0], yb1 = y_bot[1];
    u32 p2 = (u32)(lr[yb0] | lg[yb0] | lb[yb0]) | stp_bit;
    u32 p3 = (u32)(lr[yb1] | lg[yb1] | lb[yb1]) | stp_bit;
    *dst_bot = p2 | (p3 << 16);
}

static inline void yuv_half_16bit(const s8 *yl, const s8 *yr,
                                  const s8 *cr_half, const s8 *cb_half,
                                  u32 *out_half, u32 stp_bit)
{
    for (int qy = 0; qy < 4; qy++) {
        u32 *dst_top = out_half + qy * 16;
        u32 *dst_bot = dst_top + 8;
        const s8 *cr_row = cr_half + qy * 8;
        const s8 *cb_row = cb_half + qy * 8;
        const s8 *yl_row = yl + qy * 16;
        const s8 *yr_row = yr + qy * 16;

        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yl_row + qx * 2;
            yuv_quad_16bit(y_top, y_top + 8, cr_row[qx], cb_row[qx],
                           &dst_top[qx], &dst_bot[qx], stp_bit);
        }
        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yr_row + qx * 2;
            yuv_quad_16bit(y_top, y_top + 8, cr_row[4 + qx], cb_row[4 + qx],
                           &dst_top[4 + qx], &dst_bot[4 + qx], stp_bit);
        }
    }
}

static inline void yuv_quad_24bit(const s8 *y_top, const s8 *y_bot,
                                  s32 cr_v, s32 cb_v,
                                  u8 *dst_top, u8 *dst_bot)
{
    s32 r_base = ((5743 * cr_v + 2048) >> 12) + 128;
    s32 g_base = ((-1408 * cb_v - 2926 * cr_v + 2048) >> 12) + 128;
    s32 b_base = ((7258 * cb_v + 2048) >> 12) + 128;

    s32 y00 = y_top[0];
    dst_top[0] = clamp_u8(y00 + r_base);
    dst_top[1] = clamp_u8(y00 + g_base);
    dst_top[2] = clamp_u8(y00 + b_base);

    s32 y01 = y_top[1];
    dst_top[3] = clamp_u8(y01 + r_base);
    dst_top[4] = clamp_u8(y01 + g_base);
    dst_top[5] = clamp_u8(y01 + b_base);

    s32 y10 = y_bot[0];
    dst_bot[0] = clamp_u8(y10 + r_base);
    dst_bot[1] = clamp_u8(y10 + g_base);
    dst_bot[2] = clamp_u8(y10 + b_base);

    s32 y11 = y_bot[1];
    dst_bot[3] = clamp_u8(y11 + r_base);
    dst_bot[4] = clamp_u8(y11 + g_base);
    dst_bot[5] = clamp_u8(y11 + b_base);
}

static inline void yuv_half_24bit(const s8 *yl, const s8 *yr,
                                  const s8 *cr_half, const s8 *cb_half,
                                  u8 *out8_half)
{
    for (int qy = 0; qy < 4; qy++) {
        u8 *dst_top = out8_half + qy * 96;
        u8 *dst_bot = dst_top + 48;
        const s8 *cr_row = cr_half + qy * 8;
        const s8 *cb_row = cb_half + qy * 8;
        const s8 *yl_row = yl + qy * 16;
        const s8 *yr_row = yr + qy * 16;

        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yl_row + qx * 2;
            yuv_quad_24bit(y_top, y_top + 8, cr_row[qx], cb_row[qx],
                           dst_top + qx * 6, dst_bot + qx * 6);
        }
        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yr_row + qx * 2;
            yuv_quad_24bit(y_top, y_top + 8, cr_row[4 + qx], cb_row[4 + qx],
                           dst_top + 24 + qx * 6, dst_bot + 24 + qx * 6);
        }
    }
}

/* Decode one 16x16 macroblock (Cr, Cb, Y0, Y1, Y2, Y3) into out_words. */
static void decode_macroblock(const u16 **ptr_io, const u16 *end, int mode, u32 *out_words)
{
    s8 cr[64], cb[64], y0[64], y1[64], y2[64], y3[64];

    decode_rlc_block(ptr_io, end, sIqC, cr);
    decode_rlc_block(ptr_io, end, sIqC, cb);
    decode_rlc_block(ptr_io, end, sIqY, y0);
    decode_rlc_block(ptr_io, end, sIqY, y1);
    decode_rlc_block(ptr_io, end, sIqY, y2);
    decode_rlc_block(ptr_io, end, sIqY, y3);

    if (mode & 1) {
        u8 *out8 = (u8 *)out_words;
        yuv_half_24bit(y0, y1, cr, cb, out8);
        yuv_half_24bit(y2, y3, cr + 32, cb + 32, out8 + 384);
    } else {
        u32 stp_bit = (mode & 2) ? 0x8000U : 0x0000U;
        yuv_half_16bit(y0, y1, cr, cb, out_words, stp_bit);
        yuv_half_16bit(y2, y3, cr + 32, cb + 32, out_words + 64, stp_bit);
    }
}

/* -------------------------------------------------------------------------
 * Worker Thread & Macroblock Ring Buffer
 * ------------------------------------------------------------------------- */
#define MB_RING_CAP       256U
#define MB_MAX_WORDS      192U
#define WORKER_STACK_SIZE (16 * 1024)

static u32 sMbRing[MB_RING_CAP][MB_MAX_WORDS];
static u32 sRingHead = 0;
static u32 sRingTail = 0;

static LightEvent sWorkerJobEvent;
static LightEvent sWorkerIdleEvent;
static LightEvent sRingDataEvent;
static LightEvent sRingSpaceEvent;

static Thread sWorkerThread = NULL;
static bool sThreadInitAttempted = false;

static volatile u32 sWorkerBusy      = 0;
static volatile u32 sWorkerCancel    = 0;
static volatile u32 sStreamDone      = 1;
static volatile u32 sWaitingForData  = 0;
static volatile u32 sWaitingForSpace = 0;

static const u16 * volatile sRlcPtr = NULL;
static const u16 * volatile sRlcEnd = NULL;
static volatile int sDecodeMode = 0;

static void (*sInCallback)(void)  = NULL;
static void (*sOutCallback)(void) = NULL;

/* Consumer partial-MB state (only touched on calling/main thread) */
static u32 sCurMbWordPos = 0;
static u32 sFallbackMb[MB_MAX_WORDS];
static bool sFallbackMbValid = false;

/* Async DecDCTout state (when sOutCallback == NULL, e.g. src/clip.c) */
static u32 *sAsyncOutBuf     = NULL;
static u32  sAsyncOutWords   = 0;
static u32  sAsyncOutOffset  = 0;
static bool sAsyncOutPending = false;

/* Iterative callback pump state (when sOutCallback != NULL, e.g. src/media_player.c) */
static u32 *sNextOutBuf     = NULL;
static u32  sNextOutWords   = 0;
static bool sNextOutPending = false;
static bool sInOutCallback  = false;

static volatile int sWorkerQuit = 0;

static void mdec_worker_thread(void *arg)
{
    (void)arg;
    for (;;) {
        LightEvent_Wait(&sWorkerJobEvent);
        if (__atomic_load_n(&sWorkerQuit, __ATOMIC_ACQUIRE)) {
            break;
        }

        const u16 *ptr = sRlcPtr;
        const u16 *end = sRlcEnd;
        int mode = sDecodeMode;
        u32 produced_since_sig = 0;
#ifdef TEST_AUTO_FMV
        u64 job_t0 = svcGetSystemTick();
#endif

        while (!__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
            if (ptr >= end) {
                __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (__atomic_load_n(&sWaitingForData, __ATOMIC_RELAXED) || produced_since_sig > 0) {
                    LightEvent_Signal(&sRingDataEvent);
                }
                break;
            }

            u32 head = __atomic_load_n(&sRingHead, __ATOMIC_RELAXED);
            u32 tail = __atomic_load_n(&sRingTail, __ATOMIC_ACQUIRE);
            if ((head - tail) >= MB_RING_CAP) {
                for (;;) {
                    if (__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
                        break;
                    }
                    __atomic_store_n(&sWaitingForSpace, 1, __ATOMIC_RELAXED);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    tail = __atomic_load_n(&sRingTail, __ATOMIC_ACQUIRE);
                    if ((head - tail) < MB_RING_CAP ||
                        __atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
                        __atomic_store_n(&sWaitingForSpace, 0, __ATOMIC_RELAXED);
                        break;
                    }
                    LightEvent_Wait(&sRingSpaceEvent);
                    __atomic_store_n(&sWaitingForSpace, 0, __ATOMIC_RELAXED);
                }
            }

            if (__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
                break;
            }

            decode_macroblock(&ptr, end, mode, sMbRing[head & (MB_RING_CAP - 1)]);
#ifdef TEST_AUTO_FMV
            gProfMdecMbs++;
#endif

            __atomic_store_n(&sRingHead, head + 1U, __ATOMIC_RELEASE);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            produced_since_sig++;
            if (produced_since_sig >= 16U ||
                __atomic_load_n(&sWaitingForData, __ATOMIC_RELAXED)) {
                produced_since_sig = 0;
                LightEvent_Signal(&sRingDataEvent);
            }
        }
#ifdef TEST_AUTO_FMV
        gProfMdecWorkerTicks += (svcGetSystemTick() - job_t0);
#endif

        __atomic_store_n(&sWorkerBusy, 0, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&sWaitingForData, __ATOMIC_RELAXED)) {
            LightEvent_Signal(&sRingDataEvent);
        }
        LightEvent_Signal(&sWorkerIdleEvent);
    }
}

static void ensure_mdec_init(void)
{
    if (!sTablesInited) {
        reset_quant_tables();
    }
    if (sThreadInitAttempted) {
        return;
    }
    sThreadInitAttempted = true;

    LightEvent_Init(&sWorkerJobEvent, RESET_ONESHOT);
    LightEvent_Init(&sWorkerIdleEvent, RESET_ONESHOT);
    LightEvent_Init(&sRingDataEvent, RESET_ONESHOT);
    LightEvent_Init(&sRingSpaceEvent, RESET_ONESHOT);

    s32 main_prio = 0x30;
    svcGetThreadPriority(&main_prio, CUR_THREAD_HANDLE);
    int worker_prio = (int)main_prio - 1;
    if (worker_prio < 0x18) worker_prio = 0x18;
    if (worker_prio > 0x3F) worker_prio = 0x3F;

    /* Only create worker thread on New 3DS core 2. Falling back to Core 1 with
     * APT_SetAppCpuTimeLimit(30) throttles the worker to 30% CPU; on Old 3DS or
     * non-New3DS Citra, synchronous Core 0 decoding runs at 100% CPU without
     * LightEvent context-switch overhead. */
    sWorkerThread = threadCreate(mdec_worker_thread, NULL, WORKER_STACK_SIZE, worker_prio, 2, false);
}

void pal_mdec_shutdown(void)
{
    if (!sWorkerThread) return;
    __atomic_store_n(&sWorkerCancel, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&sWorkerQuit, 1, __ATOMIC_RELEASE);
    LightEvent_Signal(&sRingSpaceEvent);
    LightEvent_Signal(&sWorkerJobEvent);
    threadJoin(sWorkerThread, U64_MAX);
    threadFree(sWorkerThread);
    sWorkerThread = NULL;
}

/* -------------------------------------------------------------------------
 * Decoded Clip Frame Cache (64x2 = 128-slot 2-way LRU, sOutCallback == NULL)
 * ------------------------------------------------------------------------- */
#define MDEC_CACHE_SETS      64
#define MDEC_CACHE_WAYS      2
#define MDEC_CACHE_MAX_WORDS 16384U

typedef struct {
    bool valid;
    u64  hash;
    u32  rlc_bytes;
    int  mode;
    u8   iq_y[64];
    u8   iq_c[64];
    u32  last_use;
    u8  *rlc_copy;
    u32  rlc_cap;
    u32 *pix_buf;
    u32  pix_words;
    u32  pix_cap;
} MdecCacheSlot;

static MdecCacheSlot sMdecCache[MDEC_CACHE_SETS][MDEC_CACHE_WAYS];
static u32 sMdecCacheTick = 0;

static bool           sCachedHitActive = false;
static MdecCacheSlot *sCachedSlot      = NULL;
static u32            sCachedWordPos   = 0;

static MdecCacheSlot *sFillSlot        = NULL;
static u32            sFillWordPos     = 0;

static inline u64 mdec_hash_words(const u32 *w, u32 word_count)
{
    u32 h0 = 0x811C9DC5U ^ word_count;
    u32 h1 = 0x9E3779B9U;
    if (word_count <= 16U) {
        for (u32 i = 0; i < word_count; i++) {
            u32 v = w[i];
            h0 = (h0 ^ v) * 0x01000193U;
            h1 = ((h1 << 7) | (h1 >> 25)) ^ (v * 0x85EBCA77U);
        }
    } else {
        for (u32 i = 0; i < 16U; i++) {
            u32 v = w[(i * word_count) >> 4];
            h0 = (h0 ^ v) * 0x01000193U;
            h1 = ((h1 << 7) | (h1 >> 25)) ^ (v * 0x85EBCA77U);
        }
    }
    h0 ^= h0 >> 16;
    h0 ^= h0 >> 6;
    return ((u64)h1 << 32) | (u64)h0;
}

static void mdec_finalize_fill_slot(bool complete)
{
    if (sFillSlot) {
        if (complete && !sAsyncOutPending && sFillWordPos > 0U) {
            sFillSlot->pix_words = sFillWordPos;
            sFillSlot->valid = true;
        } else {
            sFillSlot->valid = false;
        }
        sFillSlot = NULL;
        sFillWordPos = 0;
    }
}

static void mdec_append_fill_words(const u32 *words, u32 count)
{
    if (!sFillSlot || count == 0U) {
        return;
    }
    MdecCacheSlot *slot = sFillSlot;
    u32 needed = sFillWordPos + count;
    if (needed > slot->pix_cap) {
        u32 new_cap = (needed + 1023U) & ~1023U;
        u32 *nb = (u32 *)realloc(slot->pix_buf, (size_t)new_cap * sizeof(u32));
        if (!nb) {
            slot->valid = false;
            sFillSlot = NULL;
            sFillWordPos = 0;
            return;
        }
        slot->pix_buf = nb;
        slot->pix_cap = new_cap;
    }
    memcpy(slot->pix_buf + sFillWordPos, words, (size_t)count * sizeof(u32));
    sFillWordPos = needed;
}

static void stop_worker_job(void)
{
    if (!sWorkerThread) {
        return;
    }
    if (__atomic_load_n(&sWorkerBusy, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&sWorkerCancel, 1, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        LightEvent_Signal(&sRingSpaceEvent);
        LightEvent_Signal(&sWorkerJobEvent);
        while (__atomic_load_n(&sWorkerBusy, __ATOMIC_ACQUIRE)) {
            LightEvent_Wait(&sWorkerIdleEvent);
        }
        sFillSlot = NULL;
        sFillWordPos = 0;
    }
}

/* Drain up to *io_offset -> total_words from the macroblock stream.
 * Returns true when total_words have been written, false only if !blocking and waiting. */
static bool drain_words(u32 *dst, u32 total_words, u32 *io_offset, bool blocking)
{
    const u32 mb_words = (sDecodeMode & 1) ? 192U : 128U;
    u32 off = *io_offset;

    while (off < total_words) {
        if (sWorkerThread) {
            u32 tail = __atomic_load_n(&sRingTail, __ATOMIC_RELAXED);
            u32 head = __atomic_load_n(&sRingHead, __ATOMIC_ACQUIRE);

            if (head == tail) {
                if (__atomic_load_n(&sStreamDone, __ATOMIC_ACQUIRE)) {
                    memset(dst + off, 0, (size_t)(total_words - off) * sizeof(u32));
                    off = total_words;
                    break;
                }
                if (!blocking) {
                    *io_offset = off;
                    return false;
                }
#ifdef TEST_AUTO_FMV
                u64 wt0 = svcGetSystemTick();
#endif
                __atomic_store_n(&sWaitingForData, 1, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                head = __atomic_load_n(&sRingHead, __ATOMIC_ACQUIRE);
                if (head == tail && !__atomic_load_n(&sStreamDone, __ATOMIC_ACQUIRE)) {
                    LightEvent_Wait(&sRingDataEvent);
                }
                __atomic_store_n(&sWaitingForData, 0, __ATOMIC_RELAXED);
#ifdef TEST_AUTO_FMV
                gProfMdecWaitTicks += (svcGetSystemTick() - wt0);
#endif
                continue;
            }

            const u32 *mb = sMbRing[tail & (MB_RING_CAP - 1)];
            u32 avail = mb_words - sCurMbWordPos;
            u32 need = total_words - off;
            u32 take = (avail < need) ? avail : need;

            memcpy(dst + off, mb + sCurMbWordPos, (size_t)take * sizeof(u32));
            off += take;
            sCurMbWordPos += take;

            if (sCurMbWordPos >= mb_words) {
                sCurMbWordPos = 0;
                __atomic_store_n(&sRingTail, tail + 1U, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (__atomic_load_n(&sWaitingForSpace, __ATOMIC_RELAXED)) {
                    LightEvent_Signal(&sRingSpaceEvent);
                }
            }
        } else {
            /* Synchronous fallback on Core 0 when New 3DS core 2 is unavailable. */
            if (!sFallbackMbValid) {
                if (sRlcPtr >= sRlcEnd) {
                    __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
                    memset(dst + off, 0, (size_t)(total_words - off) * sizeof(u32));
                    off = total_words;
                    break;
                }
                const u16 *p = sRlcPtr;
                if ((total_words - off) >= mb_words) {
#ifdef TEST_AUTO_FMV
                    u64 wt0 = svcGetSystemTick();
#endif
                    decode_macroblock(&p, sRlcEnd, sDecodeMode, dst + off);
#ifdef TEST_AUTO_FMV
                    gProfMdecWorkerTicks += (svcGetSystemTick() - wt0);
                    gProfMdecMbs++;
#endif
                    sRlcPtr = p;
                    off += mb_words;
                    continue;
                }
#ifdef TEST_AUTO_FMV
                u64 wt0 = svcGetSystemTick();
#endif
                decode_macroblock(&p, sRlcEnd, sDecodeMode, sFallbackMb);
#ifdef TEST_AUTO_FMV
                gProfMdecWorkerTicks += (svcGetSystemTick() - wt0);
                gProfMdecMbs++;
#endif
                sRlcPtr = p;
                sCurMbWordPos = 0;
                sFallbackMbValid = true;
            }

            u32 avail = mb_words - sCurMbWordPos;
            u32 need = total_words - off;
            u32 take = (avail < need) ? avail : need;

            memcpy(dst + off, sFallbackMb + sCurMbWordPos, (size_t)take * sizeof(u32));
            off += take;
            sCurMbWordPos += take;

            if (sCurMbWordPos >= mb_words) {
                sCurMbWordPos = 0;
                sFallbackMbValid = false;
            }
        }
    }

    *io_offset = off;
    return true;
}

/* -------------------------------------------------------------------------
 * Standard PS1 BS v1/v2/v3 VLC Decoder (DecDCTvlc / DecDCTvlc2)
 * ------------------------------------------------------------------------- */
typedef struct {
    u16 code;
    u8  len;
    u16 rl; /* (run << 10) | abs_level */
} BsVlcEntry;

/* Standard MPEG-1 Annex B Table B.14 AC VLC codes (excluding sign bit). */
static const BsVlcEntry kMpeg1AcVlc[] = {
    { 0x0003,  2, 0x0001 }, { 0x0003,  3, 0x0002 }, { 0x0004,  4, 0x0401 }, { 0x0005,  4, 0x0003 },
    { 0x0005,  5, 0x0801 }, { 0x0006,  5, 0x0402 }, { 0x0007,  5, 0x0004 },
    { 0x0004,  6, 0x0C01 }, { 0x0005,  6, 0x1001 }, { 0x0006,  6, 0x0005 }, { 0x0007,  6, 0x0006 },
    { 0x0004,  7, 0x1C01 }, { 0x0005,  7, 0x1801 }, { 0x0006,  7, 0x0403 }, { 0x0007,  7, 0x1401 },
    { 0x0020,  8, 0x0007 }, { 0x0021,  8, 0x2401 }, { 0x0022,  8, 0x2001 }, { 0x0023,  8, 0x0C02 },
    { 0x0024,  8, 0x0404 }, { 0x0025,  8, 0x0009 }, { 0x0026,  8, 0x0008 }, { 0x0027,  8, 0x0802 },
    { 0x0008, 10, 0x000B }, { 0x0009, 10, 0x000A }, { 0x000A, 10, 0x3401 }, { 0x000B, 10, 0x3001 },
    { 0x000C, 10, 0x2C01 }, { 0x000D, 10, 0x2801 }, { 0x000E, 10, 0x0405 }, { 0x000F, 10, 0x1002 },
    { 0x0010, 12, 0x0407 }, { 0x0011, 12, 0x0406 }, { 0x0012, 12, 0x1802 }, { 0x0013, 12, 0x1402 },
    { 0x0014, 12, 0x0C03 }, { 0x0015, 12, 0x0803 }, { 0x0016, 12, 0x000F }, { 0x0017, 12, 0x000E },
    { 0x0018, 12, 0x000D }, { 0x0019, 12, 0x000C }, { 0x001A, 12, 0x4401 }, { 0x001B, 12, 0x4001 },
    { 0x001C, 12, 0x3C01 }, { 0x001D, 12, 0x3801 }, { 0x001E, 12, 0x0804 }, { 0x001F, 12, 0x0C04 },
    { 0x0010, 13, 0x001F }, { 0x0011, 13, 0x001E }, { 0x0012, 13, 0x001D }, { 0x0013, 13, 0x001C },
    { 0x0014, 13, 0x001B }, { 0x0015, 13, 0x001A }, { 0x0016, 13, 0x0019 }, { 0x0017, 13, 0x0018 },
    { 0x0018, 13, 0x0017 }, { 0x0019, 13, 0x0016 }, { 0x001A, 13, 0x0015 }, { 0x001B, 13, 0x0014 },
    { 0x001C, 13, 0x0013 }, { 0x001D, 13, 0x0012 }, { 0x001E, 13, 0x0011 }, { 0x001F, 13, 0x0010 },
    { 0x0010, 14, 0x0028 }, { 0x0011, 14, 0x0027 }, { 0x0012, 14, 0x0026 }, { 0x0013, 14, 0x0025 },
    { 0x0014, 14, 0x0024 }, { 0x0015, 14, 0x0023 }, { 0x0016, 14, 0x0022 }, { 0x0017, 14, 0x0021 },
    { 0x0018, 14, 0x0020 }, { 0x0019, 14, 0x0412 }, { 0x001A, 14, 0x0411 }, { 0x001B, 14, 0x0410 },
    { 0x001C, 14, 0x040F }, { 0x001D, 14, 0x040E }, { 0x001E, 14, 0x040D }, { 0x001F, 14, 0x040C },
    { 0x0010, 15, 0x040B }, { 0x0011, 15, 0x040A }, { 0x0012, 15, 0x0409 }, { 0x0013, 15, 0x0408 },
    { 0x0014, 15, 0x1C02 }, { 0x0015, 15, 0x2002 }, { 0x0016, 15, 0x2402 }, { 0x0017, 15, 0x2802 },
    { 0x0018, 15, 0x1003 }, { 0x0019, 15, 0x1403 }, { 0x001A, 15, 0x0805 }, { 0x001B, 15, 0x0C05 },
    { 0x001C, 15, 0x4801 }, { 0x001D, 15, 0x4C01 }, { 0x001E, 15, 0x5001 }, { 0x001F, 15, 0x5401 },
    { 0x0010, 16, 0x5801 }, { 0x0011, 16, 0x5C01 }, { 0x0012, 16, 0x6001 }, { 0x0013, 16, 0x6401 },
    { 0x0014, 16, 0x6801 }, { 0x0015, 16, 0x6C01 }, { 0x0016, 16, 0x7001 }, { 0x0017, 16, 0x7401 },
    { 0x0018, 16, 0x7801 }, { 0x0019, 16, 0x7C01 }, { 0x001A, 16, 0x8001 }, { 0x001B, 16, 0x0C06 },
    { 0x001C, 16, 0x1004 }, { 0x001D, 16, 0x1803 }, { 0x001E, 16, 0x2C02 }, { 0x001F, 16, 0x3002 }
};

typedef struct {
    const u16 *src;
    u32        buf;
    int        bits;
} BsBitReader;

static inline u32 bs_peek(BsBitReader *br, int n)
{
    while (br->bits < n) {
        u16 hw = *br->src++;
        br->buf = (br->buf << 16) | hw;
        br->bits += 16;
    }
    return (br->buf >> (br->bits - n)) & ((1U << n) - 1U);
}

static inline void bs_skip(BsBitReader *br, int n)
{
    br->bits -= n;
}

static inline u32 bs_read(BsBitReader *br, int n)
{
    u32 v = bs_peek(br, n);
    bs_skip(br, n);
    return v;
}

static int sVlcSizeWords = 0;

void DecDCTvlcSize(int size)
{
    sVlcSizeWords = size;
}

int DecDCTvlc(u_long *bs, u_long *buf)
{
    if (!bs || !buf) {
        return -1;
    }

    const u16 *hdr = (const u16 *)bs;
    u16 mdec_words = hdr[0];
    u16 magic      = hdr[1];
    u16 qscale     = hdr[2];
    /* hdr[3] is version (1, 2, 3) */

    if (magic != 0x3800U) {
        return -1;
    }

    u32 target_words = mdec_words;
    if (sVlcSizeWords > 0 && (u32)sVlcSizeWords < target_words) {
        target_words = (u32)sVlcSizeWords;
    }
    u32 max_halfwords = target_words * 2U;

    u16 *out16 = (u16 *)buf;
    out16[0] = (u16)target_words;
    out16[1] = 0x3800U;
    out16 += 2;

    BsBitReader br;
    br.src = hdr + 4;
    br.buf = 0;
    br.bits = 0;

    u16 q_hi = (u16)((qscale & 0x3FU) << 10);
    u32 produced = 0;

    while (produced < max_halfwords) {
        u32 dc = bs_read(&br, 10) & 0x3FFU;
        out16[produced++] = (u16)(q_hi | dc);

        while (produced < max_halfwords) {
            if (bs_peek(&br, 2) == 2U) {
                bs_skip(&br, 2);
                out16[produced++] = 0xFE00U;
                break;
            }
            if (bs_peek(&br, 6) == 1U) {
                bs_skip(&br, 6);
                u32 run = bs_read(&br, 6) & 0x3FU;
                u32 level = bs_read(&br, 10) & 0x3FFU;
                out16[produced++] = (u16)((run << 10) | level);
                continue;
            }

            bool matched = false;
            for (size_t i = 0; i < sizeof(kMpeg1AcVlc) / sizeof(kMpeg1AcVlc[0]); i++) {
                const BsVlcEntry *e = &kMpeg1AcVlc[i];
                if (bs_peek(&br, e->len) == e->code) {
                    bs_skip(&br, e->len);
                    u32 sign = bs_read(&br, 1);
                    u16 rl = e->rl;
                    if (sign) {
                        u32 neg = (u32)(-(s32)(rl & 0x3FFU)) & 0x3FFU;
                        rl = (u16)((rl & 0xFC00U) | neg);
                    }
                    out16[produced++] = rl;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                out16[produced++] = 0xFE00U;
                break;
            }
        }
    }

    return 0;
}

int DecDCTvlc2(u_long *bs, u_long *buf, u_short *table)
{
    (void)table;
    return DecDCTvlc(bs, buf);
}

/* -------------------------------------------------------------------------
 * LIBPRESS Public API
 * ------------------------------------------------------------------------- */
void DecDCTReset(int mode)
{
    ensure_mdec_init();
    stop_worker_job();

    sCachedHitActive = false;
    sCachedSlot      = NULL;
    sCachedWordPos   = 0;
    sFillSlot        = NULL;
    sFillWordPos     = 0;

    sRlcPtr = NULL;
    sRlcEnd = NULL;
    __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
    sWaitingForData = 0;
    sWaitingForSpace = 0;
    sRingHead = 0;
    sRingTail = 0;
    sCurMbWordPos = 0;
    sFallbackMbValid = false;

    sAsyncOutBuf = NULL;
    sAsyncOutWords = 0;
    sAsyncOutOffset = 0;
    sAsyncOutPending = false;

    sNextOutBuf = NULL;
    sNextOutWords = 0;
    sNextOutPending = false;
    sInOutCallback = false;

    if (mode == 0) {
        reset_quant_tables();
        sInCallback = NULL;
        sOutCallback = NULL;
    }
}

void DecDCTin(u_long *buf, int mode)
{
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    ensure_mdec_init();
    if (sFillSlot) {
        bool complete = !sAsyncOutPending && sFillWordPos > 0U &&
                        !__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE);
        mdec_finalize_fill_slot(complete);
    }
    stop_worker_job();

    sCachedHitActive = false;
    sCachedSlot      = NULL;
    sCachedWordPos   = 0;

    if (!buf) {
        return;
    }

    u32 header = (u32)buf[0];
    u32 cmd = header >> 29;

    if (cmd == 2U) {
        /* MDEC(2): Upload quantization tables (64 bytes Y, optional 64 bytes C). */
        const u8 *qt = (const u8 *)(buf + 1);
        memcpy(sIqY, qt, 64);
        if (header & 1U) {
            memcpy(sIqC, qt + 64, 64);
        }
        if (sInCallback) {
            sInCallback();
        }
        return;
    }

    if (cmd == 3U) {
        /* MDEC(3): Scale table upload (handled internally by fixed-point IDCT). */
        if (sInCallback) {
            sInCallback();
        }
        return;
    }

    u32 word_count = header & 0xFFFFU;
    sDecodeMode = mode;

    if (!sOutCallback && word_count <= MDEC_CACHE_MAX_WORDS) {
        u32 rlc_bytes = word_count * 4U;
        const u32 *rlc_words = (const u32 *)(buf + 1);
        u64 h = mdec_hash_words(rlc_words, word_count);
        u32 set_idx = (u32)(h & (MDEC_CACHE_SETS - 1U));
        MdecCacheSlot *set = sMdecCache[set_idx];

        for (int w = 0; w < MDEC_CACHE_WAYS; w++) {
            MdecCacheSlot *slot = &set[w];
            if (!slot->valid ||
                slot->hash != h ||
                slot->rlc_bytes != rlc_bytes ||
                slot->mode != mode ||
                memcmp(slot->iq_y, sIqY, 64) != 0 ||
                memcmp(slot->iq_c, sIqC, 64) != 0) {
                continue;
            }
            if (rlc_bytes == 0U || memcmp(rlc_words, slot->rlc_copy, rlc_bytes) == 0) {
                slot->last_use = ++sMdecCacheTick;
                sCachedHitActive = true;
                sCachedSlot      = slot;
                sCachedWordPos   = 0;

                sRlcPtr = NULL;
                sRlcEnd = NULL;
                __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
                sAsyncOutPending = false;
                sAsyncOutOffset  = 0;

                if (sInCallback) {
                    sInCallback();
                }
#ifdef TEST_AUTO_FMV
                gProfMdecTicks += (svcGetSystemTick() - t0);
#endif
                return;
            }
        }

        /* Cache miss: select LRU way in this set to capture decoded output. */
        int victim = (!set[0].valid) ? 0 :
                     (!set[1].valid) ? 1 :
                     (set[0].last_use <= set[1].last_use ? 0 : 1);
        MdecCacheSlot *slot = &set[victim];
        slot->valid = false;
        bool ok = true;
        if (rlc_bytes > slot->rlc_cap) {
            u8 *nb = (u8 *)realloc(slot->rlc_copy, rlc_bytes);
            if (!nb) {
                ok = false;
            } else {
                slot->rlc_copy = nb;
                slot->rlc_cap  = rlc_bytes;
            }
        }
        if (ok) {
            if (rlc_bytes > 0U) {
                memcpy(slot->rlc_copy, rlc_words, rlc_bytes);
            }
            memcpy(slot->iq_y, sIqY, 64);
            memcpy(slot->iq_c, sIqC, 64);
            slot->hash      = h;
            slot->rlc_bytes = rlc_bytes;
            slot->mode      = mode;
            slot->pix_words = 0;
            slot->last_use  = ++sMdecCacheTick;
            sFillSlot       = slot;
            sFillWordPos    = 0;
        }
    }

    sRlcPtr = (const u16 *)(buf + 1);
    sRlcEnd = sRlcPtr + (word_count * 2U);

#ifdef TEST_AUTO_FMV
    {
        static int sInLogCount = 0;
        if (sInLogCount < 5) {
            extern void pal_fmv_log(const char *fmt, ...);
            pal_fmv_log("[FMV] DecDCTin words=%lu mode=%d worker=%p outCb=%p\n",
                        (unsigned long)word_count, mode, (void *)sWorkerThread, (void *)sOutCallback);
            sInLogCount++;
        }
    }
#endif

    sRingHead = 0;
    sRingTail = 0;
    sWaitingForData = 0;
    sWaitingForSpace = 0;
    sCurMbWordPos = 0;
    sFallbackMbValid = false;
    __atomic_store_n(&sStreamDone, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&sWorkerCancel, 0, __ATOMIC_RELEASE);

    sAsyncOutPending = false;
    sAsyncOutOffset = 0;

    if (sWorkerThread) {
        __atomic_store_n(&sWorkerBusy, 1, __ATOMIC_RELEASE);
        LightEvent_Signal(&sWorkerJobEvent);
    }

    if (sInCallback) {
        sInCallback();
    }
#ifdef TEST_AUTO_FMV
    gProfMdecTicks += (svcGetSystemTick() - t0);
#endif
}

void DecDCTout(u_long *buf, int size)
{
    if (!buf || size <= 0) {
        return;
    }

    if (sInOutCallback) {
        sNextOutBuf = (u32 *)buf;
        sNextOutWords = (u32)size;
        sNextOutPending = true;
        return;
    }

    if (sOutCallback) {
        sNextOutBuf = (u32 *)buf;
        sNextOutWords = (u32)size;
        sNextOutPending = true;

        while (sNextOutPending) {
            u32 *cur_buf = sNextOutBuf;
            u32 cur_words = sNextOutWords;
            u32 off = 0;
            sNextOutPending = false;

#ifdef TEST_AUTO_FMV
            {
                static int sOutLogCount = 0;
                if (sOutLogCount < 4) {
                    extern void pal_fmv_log(const char *fmt, ...);
                    pal_fmv_log("[FMV] DecDCTout drain words=%lu buf=%p\n",
                                (unsigned long)cur_words, (void *)cur_buf);
                    sOutLogCount++;
                }
            }
#endif
            drain_words(cur_buf, cur_words, &off, true);
            if (sOutCallback) {
                sInOutCallback = true;
                sOutCallback();
                sInOutCallback = false;
            }
#ifdef TEST_AUTO_FMV
            {
                static int sCbDoneCount = 0;
                if (sCbDoneCount < 4) {
                    extern void pal_fmv_log(const char *fmt, ...);
                    pal_fmv_log("[FMV] DecDCTout cb done #%d nextPending=%d\n", sCbDoneCount, sNextOutPending ? 1 : 0);
                    sCbDoneCount++;
                }
            }
#endif
        }
        return;
    }

    sAsyncOutBuf = (u32 *)buf;
    sAsyncOutWords = (u32)size;
    sAsyncOutOffset = 0;
    sAsyncOutPending = true;
}

int DecDCTinSync(int mode)
{
    if (!sWorkerThread) {
        return 0;
    }
    if (mode != 0) {
        return __atomic_load_n(&sWorkerBusy, __ATOMIC_ACQUIRE) ? 1 : 0;
    }
    while (__atomic_load_n(&sWorkerBusy, __ATOMIC_ACQUIRE)) {
        LightEvent_Wait(&sWorkerIdleEvent);
    }
    return 0;
}

int DecDCToutSync(int mode)
{
    if (!sAsyncOutPending) {
        return 0;
    }
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    if (sCachedHitActive) {
        const MdecCacheSlot *slot = sCachedSlot;
        u32 avail = (sCachedWordPos < slot->pix_words) ? (slot->pix_words - sCachedWordPos) : 0U;
        u32 copy_words = (sAsyncOutWords < avail) ? sAsyncOutWords : avail;
        if (copy_words > 0U) {
            memcpy(sAsyncOutBuf, slot->pix_buf + sCachedWordPos, (size_t)copy_words * sizeof(u32));
        }
        if (copy_words < sAsyncOutWords) {
            memset(sAsyncOutBuf + copy_words, 0, (size_t)(sAsyncOutWords - copy_words) * sizeof(u32));
        }
        sCachedWordPos += sAsyncOutWords;
        sAsyncOutPending = false;
#ifdef TEST_AUTO_FMV
        gProfMdecTicks += (svcGetSystemTick() - t0);
#endif
        return 0;
    }

    bool blocking = (mode == 0);
    if (drain_words(sAsyncOutBuf, sAsyncOutWords, &sAsyncOutOffset, blocking)) {
        sAsyncOutPending = false;
        if (sFillSlot) {
            mdec_append_fill_words(sAsyncOutBuf, sAsyncOutWords);
        }
#ifdef TEST_AUTO_FMV
        gProfMdecTicks += (svcGetSystemTick() - t0);
#endif
        return 0;
    }
#ifdef TEST_AUTO_FMV
    gProfMdecTicks += (svcGetSystemTick() - t0);
#endif
    return 1;
}

void DecDCTinCallback(void (*func)(void))
{
    sInCallback = func;
}

void DecDCToutCallback(void (*func)(void))
{
    if (func != NULL) {
        if (sFillSlot) {
            bool complete = !sAsyncOutPending && sFillWordPos > 0U &&
                            !__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE);
            mdec_finalize_fill_slot(complete);
        }
        sCachedHitActive = false;
        sCachedSlot      = NULL;
        sCachedWordPos   = 0;
    }
    sOutCallback = func;
}
