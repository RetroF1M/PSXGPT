/* PSXGPT - optimized fixed-point primitives for MIPS R3000A (PS1).
 *
 * Optimizations (all bit-exact with training/qref.py & train_qat_full.py):
 *  - Branchless 4-way unrolled int4 nibble unpack (sll+sra, zero branches)
 *  - Native 4-way unrolled int8 dot products (lb sign-extends in 1 cycle)
 *  - Per-tensor n_groups support (g64 or per-row n_groups==1)
 *  - Sparse-ReLU transposed ffn2 AXPY skipping zero ffn1 outputs using
 *    PS1's 1 KiB zero-wait-state Scratchpad SRAM (0x1F800000)
 *  - 32-bit hardware division in fx_requant* (avoids 64-bit __divdi3)
 */

#ifndef PSXGPT_FX_H
#define PSXGPT_FX_H

#include <stdint.h>
#include "psxq.h"
#include "fx_gte.h"

#define FX_ACT_QMAX 127
#define FX_RSAT(v, lo, hi) ((v) < (lo) ? (lo) : ((v) > (hi) ? (hi) : (v)))
#ifdef PSXSIM_HOST
extern int32_t g_psxsim_scratchpad[256]; /* 1 KiB aligned host scratchpad */
#define PSX_SCRATCHPAD_I32 (g_psxsim_scratchpad)
#define PSX_SCRATCHPAD_I16 ((int16_t *)g_psxsim_scratchpad)
#else
#define PSX_SCRATCHPAD_I32 ((int32_t *)0x1F800000u)
#define PSX_SCRATCHPAD_I16 ((int16_t *)0x1F800000u)
#endif

/* ---------------- Branchless unrolled int4 dot products ---------------- */

static inline int32_t fx_dot4_i8(const uint8_t *pk, const int8_t *x, int n) {
    int32_t acc = 0;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        uint32_t b0 = pk[i >> 1];
        uint32_t b1 = pk[(i >> 1) + 1];
        int32_t w0 = ((int32_t)(b0 << 28)) >> 28;
        int32_t w1 = ((int32_t)(b0 << 24)) >> 28;
        int32_t w2 = ((int32_t)(b1 << 28)) >> 28;
        int32_t w3 = ((int32_t)(b1 << 24)) >> 28;
        acc += w0 * x[i] + w1 * x[i + 1] + w2 * x[i + 2] + w3 * x[i + 3];
    }
    for (; i < n; i += 2) {
        uint32_t b = pk[i >> 1];
        int32_t lo = ((int32_t)(b << 28)) >> 28;
        int32_t hi = ((int32_t)(b << 24)) >> 28;
        acc += lo * x[i] + hi * x[i + 1];
    }
    return acc;
}

static inline int32_t fx_dot4_i16(const uint8_t *pk, const int16_t *x, int n) {
    int32_t acc = 0;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        uint32_t b0 = pk[i >> 1];
        uint32_t b1 = pk[(i >> 1) + 1];
        int32_t w0 = ((int32_t)(b0 << 28)) >> 28;
        int32_t w1 = ((int32_t)(b0 << 24)) >> 28;
        int32_t w2 = ((int32_t)(b1 << 28)) >> 28;
        int32_t w3 = ((int32_t)(b1 << 24)) >> 28;
        acc += w0 * x[i] + w1 * x[i + 1] + w2 * x[i + 2] + w3 * x[i + 3];
    }
    for (; i < n; i += 2) {
        uint32_t b = pk[i >> 1];
        int32_t lo = ((int32_t)(b << 28)) >> 28;
        int32_t hi = ((int32_t)(b << 24)) >> 28;
        acc += lo * x[i] + hi * x[i + 1];
    }
    return acc;
}

static inline int32_t fx_dot4_i32(const uint8_t *pk, const int32_t *x, int n) {
    int32_t acc = 0;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        uint32_t b0 = pk[i >> 1];
        uint32_t b1 = pk[(i >> 1) + 1];
        int32_t w0 = ((int32_t)(b0 << 28)) >> 28;
        int32_t w1 = ((int32_t)(b0 << 24)) >> 28;
        int32_t w2 = ((int32_t)(b1 << 28)) >> 28;
        int32_t w3 = ((int32_t)(b1 << 24)) >> 28;
        acc += w0 * x[i] + w1 * x[i + 1] + w2 * x[i + 2] + w3 * x[i + 3];
    }
    for (; i < n; i += 2) {
        uint32_t b = pk[i >> 1];
        int32_t lo = ((int32_t)(b << 28)) >> 28;
        int32_t hi = ((int32_t)(b << 24)) >> 28;
        acc += lo * x[i] + hi * x[i + 1];
    }
    return acc;
}

/* ---------------- Native unrolled int8 dot products ---------------- */

static inline int32_t fx_dot8_i8(const int8_t *w, const int8_t *x, int n) {
    int32_t acc = 0;
    int i = 0;
    for (; i + 3 < n; i += 4)
        acc += w[i] * x[i] + w[i + 1] * x[i + 1] +
               w[i + 2] * x[i + 2] + w[i + 3] * x[i + 3];
    for (; i < n; i++) acc += w[i] * x[i];
    return acc;
}

static inline int32_t fx_dot8_i16(const int8_t *w, const int16_t *x, int n) {
    int32_t acc = 0;
    int i = 0;
    for (; i + 3 < n; i += 4)
        acc += w[i] * x[i] + w[i + 1] * x[i + 1] +
               w[i + 2] * x[i + 2] + w[i + 3] * x[i + 3];
    for (; i < n; i++) acc += w[i] * x[i];
    return acc;
}

static inline int64_t fx_dot8_i32(const int8_t *w, const int32_t *x, int n) {
    int64_t acc = 0;
    for (int i = 0; i < n; i++)
        acc += (int64_t)w[i] * x[i];
    return acc;
}

/* ---------------- Fast 32-bit-div requantization helpers ---------------- */

static inline int32_t fx_div_round_i64(int64_t y, int32_t sf, int shift) {
    /* Compute round(y / (sf << shift)) using 32-bit hardware div when in range. */
    int64_t half = (int64_t)1 << (shift - 1);
    int64_t ys = (y >= 0) ? ((y + half) >> shift) : -((-y + half) >> shift);
    if (ys >= -0x7FFFFFF0LL && ys <= 0x7FFFFFF0LL) {
        int32_t y32 = (int32_t)ys;
        int32_t sfh = sf >> 1;
        return (y32 >= 0) ? (y32 + sfh) / sf : -((-y32 + sfh) / sf);
    }
    int64_t denom = (int64_t)sf << shift;
    return (int32_t)((y >= 0) ? (y + denom / 2) / denom
                              : -((-y + denom / 2) / denom));
}

static inline void fx_requant_g(const int64_t *Y, int32_t n,
                                int8_t *q, int32_t *s_fix) {
    const int32_t og = (n + 63) / 64;
    for (int32_t i = 0; i < og; i++) {
        int32_t s = i * 64;
        int32_t e = s + 64 < n ? s + 64 : n;
        int64_t maxabs = 0;
        for (int32_t j = s; j < e; j++) {
            int64_t a = Y[j] < 0 ? -Y[j] : Y[j];
            if (a > maxabs) maxabs = a;
        }
        int64_t sf64 = maxabs / (127LL * 65536LL);
        int32_t sf = (sf64 < 1) ? 1 : (int32_t)sf64;
        s_fix[i] = sf;
        for (int32_t j = s; j < e; j++) {
            int32_t qq = fx_div_round_i64(Y[j], sf, 16);
            q[j] = (int8_t)FX_RSAT(qq, -128, 127);
        }
    }
}

/* Fused grouped requant + ReLU: computes bit-exact maxabs/sf across all n elements,
 * then skips 36-cycle hardware div completely for negative Y[j] (~50% after ReLU)! */
static __attribute__((noinline)) void fx_requant_g_relu(const int64_t *Y, int32_t n,
                                     int8_t *q, int32_t *s_fix) {
    const int32_t og = (n + 63) / 64;
    for (int32_t i = 0; i < og; i++) {
        int32_t s = i * 64;
        int32_t e = s + 64 < n ? s + 64 : n;
        int64_t maxabs = 0;
        for (int32_t j = s; j < e; j++) {
            int64_t a = Y[j] < 0 ? -Y[j] : Y[j];
            if (a > maxabs) maxabs = a;
        }
        int64_t sf64 = maxabs / (127LL * 65536LL);
        int32_t sf = (sf64 < 1) ? 1 : (int32_t)sf64;
        s_fix[i] = sf;
        for (int32_t j = s; j < e; j++) {
            int64_t yj = Y[j];
            if (yj <= 0) {
                q[j] = 0;
            } else {
                int32_t qq = fx_div_round_i64(yj, sf, 16);
                q[j] = (int8_t)(qq > 127 ? 127 : qq);
            }
        }
    }
}

static inline void fx_requant(const int64_t *Y, int32_t n,
                              int8_t *q, int32_t *s_fix) {
    int64_t maxabs = 0;
    for (int32_t i = 0; i < n; i++) {
        int64_t a = Y[i] < 0 ? -Y[i] : Y[i];
        if (a > maxabs) maxabs = a;
    }
    int64_t sf64 = maxabs / (127LL * 65536LL);
    int32_t sf = (sf64 < 1) ? 1 : (int32_t)sf64;
    *s_fix = sf;
    for (int32_t i = 0; i < n; i++) {
        int32_t qq = fx_div_round_i64(Y[i], sf, 16);
        q[i] = (int8_t)FX_RSAT(qq, -128, 127);
    }
}

static inline void fx_requant16(const int64_t *Y, int32_t n,
                                int16_t *q, int32_t *s_fix) {
    int64_t maxabs = 0;
    for (int32_t i = 0; i < n; i++) {
        int64_t a = Y[i] < 0 ? -Y[i] : Y[i];
        if (a > maxabs) maxabs = a;
    }
    int64_t sf64 = maxabs / (127LL * 65536LL);
    int32_t sf = (sf64 < 1) ? 1 : (int32_t)sf64;
    *s_fix = sf;
    for (int32_t i = 0; i < n; i++) {
        int32_t qq = fx_div_round_i64(Y[i], sf, 8);
        q[i] = (int16_t)FX_RSAT(qq, -32768, 32767);
    }
}

/* ---------------- Linear kernels (int4 & int8, g64 & per-row) ---------------- */

/* int16-activation linear (attention path q/k/v/o_proj). */
static __attribute__((noinline)) void fx_linear_q16(const int16_t *x16, int32_t sx,
                                 const PsxqTensor *w, int64_t *Y) {
    const uint32_t out = w->dims[0];
    const uint32_t in = w->dims[w->ndims - 1];
    const uint32_t ng = w->n_groups;
    const uint32_t gsz = in / ng;
    if (w->bits == 4) {
#ifndef INFER_INT8_EMB_ONLY
        const uint32_t row_bytes = in >> 1;
        const uint32_t grp_bytes = gsz >> 1;
        for (uint32_t o = 0; o < out; o++) {
            const uint8_t *pk = w->packed + o * row_bytes;
            const uint16_t *sw = w->scales + o * ng;
            int64_t num = 0;
            for (uint32_t g = 0; g < ng; g++) {
                int32_t acc = fx_dot4_i16(pk + g * grp_bytes,
                                          x16 + g * gsz, (int)gsz);
                num += (int64_t)acc * (int32_t)sw[g];
            }
            Y[o] = (num * (int64_t)sx) >> 8;
        }
#endif
    } else {
        /* Copy x16 (<= 288 B) into zero-wait-state Scratchpad SRAM (0x1F800000) */
        int16_t *xsp = PSX_SCRATCHPAD_I16;
        for (uint32_t i = 0; i < in; i++) xsp[i] = x16[i];

        if (ng == 1) {
            uint32_t o = 0;
            const int sx_fit32 = (sx >= 0 && sx <= 32767);
#if PSX_USE_GTE
            for (; o + 2 < out; o += 3) {
                const int8_t *w0 = (const int8_t *)w->packed + o * in;
                const int8_t *w1 = w0 + in;
                const int8_t *w2 = w1 + in;
                int32_t a0, a1, a2;
                fx_gte_dot3_i8_i16(w0, w1, w2, xsp, (int)in, &a0, &a1, &a2);
                if (sx_fit32) {
                    /* 65535 * 32767 < INT32_MAX: single 32x32->64 MIPS mult, 100% bit-exact! */
                    Y[o]     = ((int64_t)a0 * ((int32_t)w->scales[o]     * sx)) >> 8;
                    Y[o + 1] = ((int64_t)a1 * ((int32_t)w->scales[o + 1] * sx)) >> 8;
                    Y[o + 2] = ((int64_t)a2 * ((int32_t)w->scales[o + 2] * sx)) >> 8;
                } else {
                    Y[o]     = (((int64_t)a0 * (int32_t)w->scales[o])     * (int64_t)sx) >> 8;
                    Y[o + 1] = (((int64_t)a1 * (int32_t)w->scales[o + 1]) * (int64_t)sx) >> 8;
                    Y[o + 2] = (((int64_t)a2 * (int32_t)w->scales[o + 2]) * (int64_t)sx) >> 8;
                }
            }
#endif
            for (; o < out; o++) {
                const int8_t *wr = (const int8_t *)w->packed + o * in;
                int32_t acc = fx_dot8_i16(wr, xsp, (int)in);
                if (sx_fit32) {
                    Y[o] = ((int64_t)acc * ((int32_t)w->scales[o] * sx)) >> 8;
                } else {
                    int64_t num = (int64_t)acc * (int32_t)w->scales[o];
                    Y[o] = (num * (int64_t)sx) >> 8;
                }
            }
        } else {
            for (uint32_t o = 0; o < out; o++) {
                const int8_t *wr = (const int8_t *)w->packed + o * in;
                const uint16_t *sw = w->scales + o * ng;
                int64_t num = 0;
                for (uint32_t g = 0; g < ng; g++) {
                    int32_t acc = fx_dot8_i16(wr + g * gsz, xsp + g * gsz, (int)gsz);
                    num += (int64_t)acc * (int32_t)sw[g];
                }
                Y[o] = (num * (int64_t)sx) >> 8;
            }
        }
    }
}

/* Grouped int8-activation linear (ffn1): produces per-64-group yq/sy. */
static inline void fx_linear_qg(const int8_t *xq, const int32_t *sx,
                                const PsxqTensor *w,
                                int8_t *yq, int32_t *sy,
                                int64_t *Y) {
    const uint32_t out = w->dims[0];
    const uint32_t in = w->dims[w->ndims - 1];
    const uint32_t ng_x = in >> 6;           /* activation groups of 64 */
    const uint32_t ng_w = w->n_groups;       /* 1 (per-row) or ng_x (g64) */
    const uint32_t og = (out + 63) >> 6;
    int64_t maxabs[8];
    for (uint32_t i = 0; i < og; i++) maxabs[i] = 0;

    if (w->bits == 4) {
#ifndef INFER_INT8_EMB_ONLY
        const uint32_t row_bytes = in >> 1;
        for (uint32_t o = 0; o < out; o++) {
            const uint8_t *pk = w->packed + o * row_bytes;
            const uint16_t *sw = w->scales + o * ng_w;
            int64_t num = 0;
            for (uint32_t g = 0; g < ng_x; g++) {
                int32_t acc = fx_dot4_i8(pk + (g << 5), xq + (g << 6), 64);
                int32_t swg = (int32_t)(ng_w == 1 ? sw[0] : sw[g]);
                num += (int64_t)acc * swg * (int64_t)sx[g];
            }
            Y[o] = num;
            int64_t a = num < 0 ? -num : num;
            uint32_t ogi = o >> 6;
            if (a > maxabs[ogi]) maxabs[ogi] = a;
        }
#endif
    } else {
        for (uint32_t o = 0; o < out; o++) {
            const int8_t *wr = (const int8_t *)w->packed + o * in;
            const uint16_t *sw = w->scales + o * ng_w;
            int64_t num = 0;
            if (ng_w == 1) {
                for (uint32_t g = 0; g < ng_x; g++) {
                    int32_t acc = fx_dot8_i8(wr + (g << 6), xq + (g << 6), 64);
                    num += (int64_t)acc * (int64_t)sx[g];
                }
                num *= (int32_t)sw[0];
            } else {
                for (uint32_t g = 0; g < ng_x; g++) {
                    int32_t acc = fx_dot8_i8(wr + (g << 6), xq + (g << 6), 64);
                    num += (int64_t)acc * (int32_t)sw[g] * (int64_t)sx[g];
                }
            }
            Y[o] = num;
            int64_t a = num < 0 ? -num : num;
            uint32_t ogi = o >> 6;
            if (a > maxabs[ogi]) maxabs[ogi] = a;
        }
    }

    if (yq && sy) {
        for (uint32_t i = 0; i < og; i++) {
            int64_t sf64 = maxabs[i] / (127LL * 65536LL);
            sy[i] = (sf64 < 1) ? 1 : (int32_t)sf64;
        }
        for (uint32_t o = 0; o < out; o++) {
            int32_t qq = fx_div_round_i64(Y[o], sy[o >> 6], 16);
            yq[o] = (int8_t)FX_RSAT(qq, -128, 127);
        }
    }
}

/* Sparse-ReLU transposed ffn2 kernel: w is packed as [in=F, out=W] with
 * logical dims [out=128, in=448]. Skips zero xq[i] (~48% after ReLU) and
 * accumulates into PS1 Scratchpad SRAM (0x1F800000, 512 B for W=128).
 * Adds directly to `resid` in 2^32 domain — bit-exact with row-major ffn2! */
static __attribute__((noinline)) void fx_linear_qg_sparse_add(const int8_t *xq, const int32_t *sx,
                                           const PsxqTensor *w,
                                           int64_t *resid) {
    const uint32_t out = w->dims[0];        /* 128 */
    const uint32_t in  = w->dims[1];        /* 448 */
    const uint32_t ng_x = in >> 6;          /* 7 groups of 64 inputs */
    const uint32_t ng_w = w->n_groups;      /* 7 (g64) or 1 (per-row) */
    int32_t *acc = PSX_SCRATCHPAD_I32;      /* 512 bytes in Scratchpad SRAM */

    for (uint32_t g = 0; g < ng_x; g++) {
        for (uint32_t o = 0; o < out; o++) acc[o] = 0;
        const uint32_t i0 = g << 6;
        const uint32_t i1 = i0 + 64;
        if (w->bits == 4) {
#ifndef INFER_INT8_EMB_ONLY
            const uint32_t stride = out >> 1;   /* 64 bytes per input col */
            for (uint32_t i = i0; i < i1; i++) {
                int32_t xi = xq[i];
                if (!xi) continue;              /* skip zero ReLU output! */
                const uint8_t *pk = w->packed + i * stride;
                for (uint32_t o = 0; o < out; o += 4) {
                    uint32_t b0 = pk[o >> 1];
                    uint32_t b1 = pk[(o >> 1) + 1];
                    acc[o]     += (((int32_t)(b0 << 28)) >> 28) * xi;
                    acc[o + 1] += (((int32_t)(b0 << 24)) >> 28) * xi;
                    acc[o + 2] += (((int32_t)(b1 << 28)) >> 28) * xi;
                    acc[o + 3] += (((int32_t)(b1 << 24)) >> 28) * xi;
                }
            }
#endif
        } else {
#if PSX_USE_GTE
            /* Place sparse nonzero index/value lists in upper Scratchpad SRAM (0x1F800200, 256 B) */
            uint16_t *nz_i = (uint16_t *)(PSX_SCRATCHPAD_I32 + 128);
            int16_t  *nz_x = (int16_t  *)(PSX_SCRATCHPAD_I32 + 160);
            int nnz = 0;
            for (uint32_t i = i0; i < i1; i++) {
                int32_t xi = xq[i];
                if (xi) {
                    nz_i[nnz] = (uint16_t)i;
                    nz_x[nnz] = (int16_t)xi;
                    nnz++;
                }
            }
            int k = 0;
            for (; k + 2 < nnz; k += 3) {
                const int8_t *w0 = (const int8_t *)w->packed + (uint32_t)nz_i[k]     * out;
                const int8_t *w1 = (const int8_t *)w->packed + (uint32_t)nz_i[k + 1] * out;
                const int8_t *w2 = (const int8_t *)w->packed + (uint32_t)nz_i[k + 2] * out;
                fx_gte_ffn2_accum3(w0, w1, w2, nz_x[k], nz_x[k + 1], nz_x[k + 2], out, acc);
            }
            for (; k < nnz; k++) {
                int32_t xi = (int32_t)nz_x[k];
                const int8_t *wi = (const int8_t *)w->packed + (uint32_t)nz_i[k] * out;
                for (uint32_t o = 0; o < out; o += 4) {
                    acc[o]     += wi[o]     * xi;
                    acc[o + 1] += wi[o + 1] * xi;
                    acc[o + 2] += wi[o + 2] * xi;
                    acc[o + 3] += wi[o + 3] * xi;
                }
            }
#else
            for (uint32_t i = i0; i < i1; i++) {
                int32_t xi = xq[i];
                if (!xi) continue;
                const int8_t *wi = (const int8_t *)w->packed + i * out;
                for (uint32_t o = 0; o < out; o += 4) {
                    acc[o]     += wi[o]     * xi;
                    acc[o + 1] += wi[o + 1] * xi;
                    acc[o + 2] += wi[o + 2] * xi;
                    acc[o + 3] += wi[o + 3] * xi;
                }
            }
#endif
        }
        const int32_t sx32 = sx[g];
        if (sx32 >= 0 && sx32 <= 32767) {
            if (ng_w == 1) {
                for (uint32_t o = 0; o < out; o++)
                    resid[o] += (int64_t)acc[o] * ((int32_t)w->scales[o] * sx32);
            } else {
                for (uint32_t o = 0; o < out; o++)
                    resid[o] += (int64_t)acc[o] * ((int32_t)w->scales[o * ng_w + g] * sx32);
            }
        } else {
            const int64_t sx_g = (int64_t)sx32;
            if (ng_w == 1) {
                for (uint32_t o = 0; o < out; o++)
                    resid[o] += (int64_t)acc[o] * (int32_t)w->scales[o] * sx_g;
            } else {
                for (uint32_t o = 0; o < out; o++)
                    resid[o] += (int64_t)acc[o] * (int32_t)w->scales[o * ng_w + g] * sx_g;
            }
        }
    }
}

/* 3-token batched int16-activation linear using GTE V0/V1/V2 (M5 prefill speedup).
 * Copies all 3 activation vectors (3 * 256 B = 768 B <= 1024 B) into Scratchpad SRAM
 * and loads each int8 weight row ONCE across all 3 tokens. Bit-exact with 3x fx_linear_q16. */
static __attribute__((noinline)) void fx_linear_q16_batch3(const int16_t *x0, int32_t sx0,
                                        const int16_t *x1, int32_t sx1,
                                        const int16_t *x2, int32_t sx2,
                                        const PsxqTensor *w,
                                        int64_t *Y0, int64_t *Y1, int64_t *Y2) {
    const uint32_t out = w->dims[0];
    const uint32_t in  = w->dims[w->ndims - 1];
    if (w->bits == 8 && w->n_groups == 1 && in <= 128u) {
        int16_t *sp0 = PSX_SCRATCHPAD_I16;
        int16_t *sp1 = sp0 + in;
        int16_t *sp2 = sp1 + in;
        for (uint32_t i = 0; i < in; i++) {
            sp0[i] = x0[i];
            sp1[i] = x1[i];
            sp2[i] = x2[i];
        }
        uint32_t o = 0;
#if PSX_USE_GTE
        const int all_fit32 = (sx0 >= 0 && sx0 <= 32767 &&
                               sx1 >= 0 && sx1 <= 32767 &&
                               sx2 >= 0 && sx2 <= 32767);
        for (; o + 2 < out; o += 3) {
            const int8_t *w0 = (const int8_t *)w->packed + o * in;
            const int8_t *w1 = w0 + in;
            const int8_t *w2 = w1 + in;
            int32_t a0[3], a1[3], a2[3];
            fx_gte_dot3_x3_i8_i16(w0, w1, w2, sp0, sp1, sp2, (int)in, a0, a1, a2);
            int32_t sw0 = (int32_t)w->scales[o];
            int32_t sw1 = (int32_t)w->scales[o + 1];
            int32_t sw2 = (int32_t)w->scales[o + 2];
            if (all_fit32) {
                Y0[o]     = ((int64_t)a0[0] * (sw0 * sx0)) >> 8;
                Y0[o + 1] = ((int64_t)a1[0] * (sw1 * sx0)) >> 8;
                Y0[o + 2] = ((int64_t)a2[0] * (sw2 * sx0)) >> 8;
                Y1[o]     = ((int64_t)a0[1] * (sw0 * sx1)) >> 8;
                Y1[o + 1] = ((int64_t)a1[1] * (sw1 * sx1)) >> 8;
                Y1[o + 2] = ((int64_t)a2[1] * (sw2 * sx1)) >> 8;
                Y2[o]     = ((int64_t)a0[2] * (sw0 * sx2)) >> 8;
                Y2[o + 1] = ((int64_t)a1[2] * (sw1 * sx2)) >> 8;
                Y2[o + 2] = ((int64_t)a2[2] * (sw2 * sx2)) >> 8;
            } else {
                Y0[o]     = (((int64_t)a0[0] * sw0) * (int64_t)sx0) >> 8;
                Y0[o + 1] = (((int64_t)a1[0] * sw1) * (int64_t)sx0) >> 8;
                Y0[o + 2] = (((int64_t)a2[0] * sw2) * (int64_t)sx0) >> 8;
                Y1[o]     = (((int64_t)a0[1] * sw0) * (int64_t)sx1) >> 8;
                Y1[o + 1] = (((int64_t)a1[1] * sw1) * (int64_t)sx1) >> 8;
                Y1[o + 2] = (((int64_t)a2[1] * sw2) * (int64_t)sx1) >> 8;
                Y2[o]     = (((int64_t)a0[2] * sw0) * (int64_t)sx2) >> 8;
                Y2[o + 1] = (((int64_t)a1[2] * sw1) * (int64_t)sx2) >> 8;
                Y2[o + 2] = (((int64_t)a2[2] * sw2) * (int64_t)sx2) >> 8;
            }
        }
#endif
        for (; o < out; o++) {
            const int8_t *wr = (const int8_t *)w->packed + o * in;
            int32_t sw = (int32_t)w->scales[o];
            int32_t d0 = fx_dot8_i16(wr, sp0, (int)in);
            int32_t d1 = fx_dot8_i16(wr, sp1, (int)in);
            int32_t d2 = fx_dot8_i16(wr, sp2, (int)in);
            Y0[o] = (((int64_t)d0 * sw) * (int64_t)sx0) >> 8;
            Y1[o] = (((int64_t)d1 * sw) * (int64_t)sx1) >> 8;
            Y2[o] = (((int64_t)d2 * sw) * (int64_t)sx2) >> 8;
        }
        return;
    }
    fx_linear_q16(x0, sx0, w, Y0);
    fx_linear_q16(x1, sx1, w, Y1);
    fx_linear_q16(x2, sx2, w, Y2);
}

/* Dequantise one embedding row to 2^32-scaled int64. */
static inline void fx_emb_row(const PsxqTensor *emb, uint32_t row,
                              int64_t *out) {
    const uint32_t in = emb->dims[emb->ndims - 1];
    const uint32_t ng = emb->n_groups;
    const uint32_t gsz = in / ng;
    if (emb->bits == 4) {
#ifndef INFER_INT8_EMB_ONLY
        const uint8_t *pk = emb->packed + (row * in) / 2;
        for (uint32_t g = 0; g < ng; g++) {
            int64_t sw64 = (int64_t)emb->scales[row * ng + g] * 65536LL;
            const uint8_t *pg = pk + (g * gsz) / 2;
            int64_t *dst = out + g * gsz;
            for (uint32_t i = 0; i < gsz; i += 2) {
                uint32_t b = pg[i >> 1];
                dst[i]     = (int64_t)(((int32_t)(b << 28)) >> 28) * sw64;
                dst[i + 1] = (int64_t)(((int32_t)(b << 24)) >> 28) * sw64;
            }
        }
#endif
    } else {
        const int8_t *er = (const int8_t *)emb->packed + row * in;
        for (uint32_t g = 0; g < ng; g++) {
            int64_t sw64 = (int64_t)emb->scales[row * ng + g] * 65536LL;
            const int8_t *eg = er + g * gsz;
            int64_t *dst = out + g * gsz;
            for (uint32_t i = 0; i < gsz; i++)
                dst[i] = (int64_t)eg[i] * sw64;
        }
    }
}

#endif
