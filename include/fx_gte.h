/* PSXGPT 3.1 - PlayStation 1 GTE (COP2) Hardware Matrix-Vector Accelerator.
 *
 * M5 Kernels (100% bit-exact with scalar int32_t loops, I-cache compact):
 *   1. fx_gte_dot3_i8_i16(): Pipelined 3-row GTE MVMVA with minimal 2-op pack.
 *   2. fx_gte_ffn2_accum3(): GTE MVMVA sparse-ReLU ffn2 (constant V0 across
 *      all 128 outputs, pipelined packing hides 8-cycle GTE latency).
 *   3. fx_gte_dot3_x3_i8_i16(): 3-vector V0/V1/V2 batched prefill matmul
 *      (loads each 3x3 weight tile ONCE for 3 prompt tokens!).
 */

#ifndef PSXGPT_FX_GTE_H
#define PSXGPT_FX_GTE_H

#include <stdint.h>

#ifdef PSXSIM_HOST
#undef PSX_USE_GTE
#define PSX_USE_GTE 0
#elif !defined(PSX_USE_GTE)
#define PSX_USE_GTE 1
#endif

#if PSX_USE_GTE

static inline void fx_gte_enable(void) {
    uint32_t sr, mask = 0x40000000u;
    __asm__ volatile (
        "mfc0 %0, $12\n\t"
        "nop\n\t"
        "or   %0, %0, %1\n\t"
        "mtc0 %0, $12\n\t"
        "nop\n\t"
        : "=&r"(sr)
        : "r"(mask)
    );
}

/* Minimal 2-op pack: lb already sign-extends lo/hi to 32-bit int32_t! */
static inline uint32_t gte_pack_i8_pair(int8_t lo, int8_t hi) {
    return (((uint32_t)(int32_t)lo) & 0xFFFFu) |
           ((uint32_t)(int32_t)hi << 16);
}

static inline uint32_t gte_pack_i16_pair(int16_t lo, int16_t hi) {
    return (((uint32_t)(int32_t)lo) & 0xFFFFu) |
           ((uint32_t)(int32_t)hi << 16);
}

/* Compute 3 simultaneous int8 x int16 dot products of length n using GTE MVMVA.
 * 3.1.2 Zero-NOP Pipelined Kernel: compact I-cache footprint (~450 B) with previous
 * triplet adds scheduled into the 2-cycle ctc2->cop2 hazard slot (0 wasted nops!). */
static __attribute__((noinline)) void fx_gte_dot3_i8_i16(const int8_t *w0, const int8_t *w1,
                                                         const int8_t *w2, const int16_t *x,
                                                         int n,
                                                         int32_t *a0, int32_t *a1, int32_t *a2) {
    int32_t s0 = 0, s1 = 0, s2 = 0;
    int i = 0;

    if (n >= 3) {
        uint32_t r0 = gte_pack_i8_pair(w0[0], w0[1]);
        uint32_t r1 = gte_pack_i8_pair(w0[2], w1[0]);
        uint32_t r2 = gte_pack_i8_pair(w1[1], w1[2]);
        uint32_t r3 = gte_pack_i8_pair(w2[0], w2[1]);
        int32_t  r4 = (int32_t)w2[2];
        uint32_t v0 = gte_pack_i16_pair(x[0], x[1]);
        int32_t  v1 = (int32_t)x[2];

        int32_t m1 = 0, m2 = 0, m3 = 0;
        for (i = 3; i + 2 < n; i += 3) {
            __asm__ volatile (
                "mtc2 %5, $0\n\t"
                "mtc2 %6, $1\n\t"
                "ctc2 %0, $0\n\t"
                "ctc2 %1, $1\n\t"
                "ctc2 %2, $2\n\t"
                "ctc2 %3, $3\n\t"
                "ctc2 %4, $4\n\t"
                :
                : "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(v0), "r"(v1)
            );
            /* 3 ALU adds fill the 2-cycle ctc2->cop2 hazard slot with ZERO wasted nops! */
            s0 += m1; s1 += m2; s2 += m3;
            __asm__ volatile ("cop2 0x0406012\n\t");
            /* Pack next triplet while GTE executes MVMVA (hides 8-cycle latency) */
            r0 = gte_pack_i8_pair(w0[i],     w0[i + 1]);
            r1 = gte_pack_i8_pair(w0[i + 2], w1[i]);
            r2 = gte_pack_i8_pair(w1[i + 1], w1[i + 2]);
            r3 = gte_pack_i8_pair(w2[i],     w2[i + 1]);
            r4 = (int32_t)w2[i + 2];
            v0 = gte_pack_i16_pair(x[i], x[i + 1]);
            v1 = (int32_t)x[i + 2];

            __asm__ volatile (
                "mfc2 %0, $25\n\t"
                "mfc2 %1, $26\n\t"
                "mfc2 %2, $27\n\t"
                : "=r"(m1), "=r"(m2), "=r"(m3)
            );
        }

        __asm__ volatile (
            "mtc2 %5, $0\n\t"
            "mtc2 %6, $1\n\t"
            "ctc2 %0, $0\n\t"
            "ctc2 %1, $1\n\t"
            "ctc2 %2, $2\n\t"
            "ctc2 %3, $3\n\t"
            "ctc2 %4, $4\n\t"
            :
            : "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(v0), "r"(v1)
        );
        s0 += m1; s1 += m2; s2 += m3;
        __asm__ volatile ("cop2 0x0406012\n\t");
        __asm__ volatile (
            "mfc2 %0, $25\n\t"
            "mfc2 %1, $26\n\t"
            "mfc2 %2, $27\n\t"
            : "=r"(m1), "=r"(m2), "=r"(m3)
        );
        s0 += m1; s1 += m2; s2 += m3;
    }

    for (; i < n; i++) {
        int32_t xi = (int32_t)x[i];
        s0 += (int32_t)w0[i] * xi;
        s1 += (int32_t)w1[i] * xi;
        s2 += (int32_t)w2[i] * xi;
    }

    *a0 = s0; *a1 = s1; *a2 = s2;
}

/* GTE-accelerated sparse-ReLU ffn2 (constant V0 across all 128 outputs, pipelined). */
static __attribute__((noinline)) void fx_gte_ffn2_accum3(const int8_t *w0, const int8_t *w1,
                                                         const int8_t *w2,
                                                         int16_t x0, int16_t x1, int16_t x2,
                                                         uint32_t out, int32_t *acc) {
    uint32_t v0 = gte_pack_i16_pair(x0, x1);
    int32_t  v1 = (int32_t)x2;
    __asm__ volatile (
        "mtc2 %0, $0\n\t"
        "mtc2 %1, $1\n\t"
        :
        : "r"(v0), "r"(v1)
    );

    uint32_t o = 0;
    if (out >= 3) {
        uint32_t r0 = gte_pack_i8_pair(w0[0], w1[0]);
        uint32_t r1 = gte_pack_i8_pair(w2[0], w0[1]);
        uint32_t r2 = gte_pack_i8_pair(w1[1], w2[1]);
        uint32_t r3 = gte_pack_i8_pair(w0[2], w1[2]);
        int32_t  r4 = (int32_t)w2[2];

        /* Peeled first triplet: zero branches inside the hot loop! */
        __asm__ volatile (
            "ctc2 %0, $0\n\t"
            "ctc2 %1, $1\n\t"
            "ctc2 %2, $2\n\t"
            "ctc2 %3, $3\n\t"
            "ctc2 %4, $4\n\t"
            "nop\n\t"
            "nop\n\t"
            "cop2 0x0406012\n\t"
            :
            : "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4)
        );
        int32_t m1, m2, m3;
        if (out >= 6) {
            r0 = gte_pack_i8_pair(w0[3], w1[3]);
            r1 = gte_pack_i8_pair(w2[3], w0[4]);
            r2 = gte_pack_i8_pair(w1[4], w2[4]);
            r3 = gte_pack_i8_pair(w0[5], w1[5]);
            r4 = (int32_t)w2[5];
        }
        __asm__ volatile (
            "mfc2 %0, $25\n\t"
            "mfc2 %1, $26\n\t"
            "mfc2 %2, $27\n\t"
            : "=r"(m1), "=r"(m2), "=r"(m3)
        );

        for (o = 6; o + 2 < out; o += 3) {
            __asm__ volatile (
                "ctc2 %0, $0\n\t"
                "ctc2 %1, $1\n\t"
                "ctc2 %2, $2\n\t"
                "ctc2 %3, $3\n\t"
                "ctc2 %4, $4\n\t"
                :
                : "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4)
            );
            /* Accumulate previous triplet into Scratchpad SRAM (fills ctc2->cop2 hazard!) */
            acc[o - 6] += m1;
            acc[o - 5] += m2;
            acc[o - 4] += m3;
            __asm__ volatile ("cop2 0x0406012\n\t");
            r0 = gte_pack_i8_pair(w0[o],     w1[o]);
            r1 = gte_pack_i8_pair(w2[o],     w0[o + 1]);
            r2 = gte_pack_i8_pair(w1[o + 1], w2[o + 1]);
            r3 = gte_pack_i8_pair(w0[o + 2], w1[o + 2]);
            r4 = (int32_t)w2[o + 2];

            __asm__ volatile (
                "mfc2 %0, $25\n\t"
                "mfc2 %1, $26\n\t"
                "mfc2 %2, $27\n\t"
                : "=r"(m1), "=r"(m2), "=r"(m3)
            );
        }

        if (out >= 6) {
            __asm__ volatile (
                "ctc2 %0, $0\n\t"
                "ctc2 %1, $1\n\t"
                "ctc2 %2, $2\n\t"
                "ctc2 %3, $3\n\t"
                "ctc2 %4, $4\n\t"
                :
                : "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4)
            );
            acc[o - 6] += m1;
            acc[o - 5] += m2;
            acc[o - 4] += m3;
            __asm__ volatile ("cop2 0x0406012\n\t");
            __asm__ volatile (
                "mfc2 %0, $25\n\t"
                "mfc2 %1, $26\n\t"
                "mfc2 %2, $27\n\t"
                : "=r"(m1), "=r"(m2), "=r"(m3)
            );
            acc[o - 3] += m1;
            acc[o - 2] += m2;
            acc[o - 1] += m3;
        } else {
            acc[0] += m1;
            acc[1] += m2;
            acc[2] += m3;
            o = 3;
        }
    }

    for (; o < out; o++) {
        acc[o] += (int32_t)w0[o] * x0 + (int32_t)w1[o] * x1 + (int32_t)w2[o] * x2;
    }
}

/* 3-vector V0/V1/V2 batched prefill matmul (compact, I-cache friendly).
 * Loads each 3x3 weight tile ONCE into GTE RT and multiplies by 3 prompt token
 * activation vectors x0 (V0), x1 (V1), x2 (V2) -> 27 MACs per RT load! */
static __attribute__((noinline)) void fx_gte_dot3_x3_i8_i16(const int8_t *w0, const int8_t *w1,
                                                            const int8_t *w2,
                                                            const int16_t *x0, const int16_t *x1,
                                                            const int16_t *x2, int n,
                                                            int32_t a0[3], int32_t a1[3], int32_t a2[3]) {
    int32_t s00 = 0, s10 = 0, s20 = 0;
    int32_t s01 = 0, s11 = 0, s21 = 0;
    int32_t s02 = 0, s12 = 0, s22 = 0;
    int i = 0;

    if (n >= 3) {
        uint32_t r0 = gte_pack_i8_pair(w0[0], w0[1]);
        uint32_t r1 = gte_pack_i8_pair(w0[2], w1[0]);
        uint32_t r2 = gte_pack_i8_pair(w1[1], w1[2]);
        uint32_t r3 = gte_pack_i8_pair(w2[0], w2[1]);
        int32_t  r4 = (int32_t)w2[2];
        uint32_t v0a = gte_pack_i16_pair(x0[0], x0[1]);
        int32_t  v0b = (int32_t)x0[2];
        int32_t  m1 = 0, m2 = 0, m3 = 0;

        /* Pipelined V0/V1/V2: hides ALL THREE 8-cycle GTE MVMVA stalls per 3x3 tile! */
        for (i = 0; i + 2 < n; i += 3) {
            __asm__ volatile (
                "ctc2 %0, $0\n\t"
                "ctc2 %1, $1\n\t"
                "ctc2 %2, $2\n\t"
                "ctc2 %3, $3\n\t"
                "ctc2 %4, $4\n\t"
                "mtc2 %5, $0\n\t"
                "mtc2 %6, $1\n\t"
                :
                : "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(v0a), "r"(v0b)
            );
            /* Accumulate previous iter's V2 result into ctc2/mtc2->cop2 hazard slot! */
            s02 += m1; s12 += m2; s22 += m3;
            __asm__ volatile ("cop2 0x0406012\n\t");
            /* Pack & load V1 while GTE executes V0 MVMVA (hides 8-cycle latency) */
            uint32_t v1a = gte_pack_i16_pair(x1[i], x1[i + 1]);
            int32_t  v1b = (int32_t)x1[i + 2];
            __asm__ volatile (
                "mtc2 %0, $2\n\t"
                "mtc2 %1, $3\n\t"
                :
                : "r"(v1a), "r"(v1b)
            );
            __asm__ volatile (
                "mfc2 %0, $25\n\t"
                "mfc2 %1, $26\n\t"
                "mfc2 %2, $27\n\t"
                : "=r"(m1), "=r"(m2), "=r"(m3)
            );

            __asm__ volatile ("cop2 0x040E012\n\t");
            /* Add V0 result + pack/load V2 while GTE executes V1 MVMVA! */
            s00 += m1; s10 += m2; s20 += m3;
            uint32_t v2a = gte_pack_i16_pair(x2[i], x2[i + 1]);
            int32_t  v2b = (int32_t)x2[i + 2];
            __asm__ volatile (
                "mtc2 %0, $4\n\t"
                "mtc2 %1, $5\n\t"
                :
                : "r"(v2a), "r"(v2b)
            );
            __asm__ volatile (
                "mfc2 %0, $25\n\t"
                "mfc2 %1, $26\n\t"
                "mfc2 %2, $27\n\t"
                : "=r"(m1), "=r"(m2), "=r"(m3)
            );

            __asm__ volatile ("cop2 0x0416012\n\t");
            /* Add V1 result + pack next iter's RT & V0 while GTE executes V2 MVMVA! */
            s01 += m1; s11 += m2; s21 += m3;
            if (i + 5 < n) {
                r0 = gte_pack_i8_pair(w0[i + 3], w0[i + 4]);
                r1 = gte_pack_i8_pair(w0[i + 5], w1[i + 3]);
                r2 = gte_pack_i8_pair(w1[i + 4], w1[i + 5]);
                r3 = gte_pack_i8_pair(w2[i + 3], w2[i + 4]);
                r4 = (int32_t)w2[i + 5];
                v0a = gte_pack_i16_pair(x0[i + 3], x0[i + 4]);
                v0b = (int32_t)x0[i + 5];
            }
            __asm__ volatile (
                "mfc2 %0, $25\n\t"
                "mfc2 %1, $26\n\t"
                "mfc2 %2, $27\n\t"
                : "=r"(m1), "=r"(m2), "=r"(m3)
            );
        }
        s02 += m1; s12 += m2; s22 += m3;
    }

    for (; i < n; i++) {
        int32_t a = w0[i], b = w1[i], c = w2[i];
        int32_t t0 = x0[i], t1 = x1[i], t2 = x2[i];
        s00 += a * t0; s10 += b * t0; s20 += c * t0;
        s01 += a * t1; s11 += b * t1; s21 += c * t1;
        s02 += a * t2; s12 += b * t2; s22 += c * t2;
    }

    a0[0] = s00; a0[1] = s01; a0[2] = s02;
    a1[0] = s10; a1[1] = s11; a1[2] = s12;
    a2[0] = s20; a2[1] = s21; a2[2] = s22;
}

#else

static inline void fx_gte_enable(void) {}

#endif /* PSX_USE_GTE */

#endif /* PSXGPT_FX_GTE_H */
