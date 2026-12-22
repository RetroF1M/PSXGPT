/* PSXGPT 2.0 - Fixed-point transformer inference on retail PS1 (2 MiB RAM).
 *
 * Architecture (model_v2.py, bit-exact with training/train_qat_v2.py):
 *  - 4,096-token pure-ASCII BPE vocab (0% <unk>), 64 clusters x 64 tokens
 *  - L=8 layers, W=144, Hq=4 x Dkv=36 MQA, F=384 ReLU, ctx=256
 *  - Pre-block RMSNorm (int8 per-row weights) + final RMSNorm
 *  - Adjacent-pair RoPE via Q15 sin/cos LUT (rope_lut_v2.h; zero pos_emb!)
 *  - ALL 8 transformer layers int8 per-row + 4K tok_emb int4 g72 + KV8 cache
 *  - Sparse-ReLU transposed ffn2 using PS1 1 KiB Scratchpad SRAM (0x1F800000)
 *  - Selective top-k=16 temperature sampling (xorshift32) when temp_q16 > 0,
 *    deterministic argmax when temp_q16 == 0.
 */

#include <stdint.h>
#include <string.h>

#include "psxq.h"
#include "fx.h"
#include "infer.h"
#ifdef USE_CLUSTER_V31
#include "word_cluster_v31.h"
#else
#include "word_cluster_v2.h"
#endif
#include "rope_lut_v2.h"

#define CTX_MAX       320
#define L_MAX         7
#define HDIM          32
#define NHEAD         4
#define MAX_OUT       320
#define W_MAX_X       128
#define TOPK_SAMP     16
#define PROMPT_TOK_MAX 32
#define KV_ELEMS_MAX  (7 * 320 * 32)  /* 71,680 B (7L x 320 ctx x 32 Dkv; saves 30 KiB BSS!) */
#define KV_SCALES_MAX (7 * 320)       /* 2,240 slots */

/* ---------------- debug channel (Lua reads this) ---------------- */

#define INFER_LOG_SIZE 192
char g_infer_log[INFER_LOG_SIZE];
static uint32_t log_len = 0;

static void log_str(const char *s) {
    while (*s && log_len < INFER_LOG_SIZE - 1)
        g_infer_log[log_len++] = *s++;
    g_infer_log[log_len] = 0;
}

static void log_u32(uint32_t v) {
    char b[12];
    int n = 0;
    if (!v) { log_str("0"); return; }
    while (v) { b[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n && log_len < INFER_LOG_SIZE - 1) g_infer_log[log_len++] = b[--n];
    g_infer_log[log_len] = 0;
}

void infer_log_append(const char *s) {
    log_str(s);
    log_str("\n");
}

/* ---------------- fixed-point helpers ---------------- */

static uint64_t isqrt64(uint64_t n) {
    if (!n) return 0;
    uint64_t x = n, y = (x + 1) >> 1;
    while (y < x) { x = y; y = (x + n / x) >> 1; }
    return x;
}

#define EXP_LUT_N 256
static int32_t inv_exp2_lut[EXP_LUT_N + 1];
static int exp2_ready = 0;

static __attribute__((optimize("Os"))) void build_exp2_lut(void) {
    if (exp2_ready) return;
    int32_t y = 178;
    int64_t y2 = ((int64_t)y * y) >> 16;
    int64_t y3 = (y2 * y) >> 16;
    int32_t seed = 65536 + y + (int32_t)((y2 >> 1) + (y3 / 6));
    int64_t cur = 65536;
    for (int i = 0; i <= EXP_LUT_N; i++) {
        int32_t pos = (int32_t)cur;
        /* Precompute (65536*65536)/pos once at boot -> ZERO 64-bit divides in fx_exp! */
        inv_exp2_lut[i] = (int32_t)(((int64_t)65536 * 65536) / pos);
        cur = (cur * seed) >> 16;
    }
    exp2_ready = 1;
}

static inline int32_t fx_exp(int32_t x) {
    int64_t x2 = ((int64_t)x * 94548) >> 16;
    if (x2 > 0) x2 = 0;
    if (x2 < -(int64_t)16 * 65536) x2 = -(int64_t)16 * 65536;
    int64_t neg = -x2;
    int32_t k = (int32_t)(neg >> 16);
    int32_t f = (int32_t)(neg & 0xFFFF);
    int32_t idx = (f * EXP_LUT_N) >> 16;
    int32_t inv = inv_exp2_lut[idx];
    int64_t r = (int64_t)inv >> k;
    if (r < 0) r = 0;
    if (r > 65536) r = 65536;
    return (int32_t)r;
}

static uint32_t xorshift32(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

/* ---------------- model state ---------------- */

enum { W_Q = 0, W_K = 1, W_V = 2, W_O = 3, W_F1 = 4, W_F2 = 5 };

typedef struct {
    PsxqModel  exp_model;
    PsxqTensor emb_tensor;
    PsxqTensor cent_tensor;
    uint32_t   emb_vocab;
    int        has_cent;
    PsxqTensor *blk_w[L_MAX][6];
    PsxqTensor *blk_n1[L_MAX];
    PsxqTensor *blk_n2[L_MAX];
    PsxqTensor *t_nf;
    PsxqTensor *t_emb;
    PsxqTensor *t_cent;
    int shared_ready;
    int ready_logged;

    int8_t   kcache[KV_ELEMS_MAX];
    uint16_t kscale[KV_SCALES_MAX];
    int8_t   vcache[KV_ELEMS_MAX];
    uint16_t vscale[KV_SCALES_MAX];
    int n_cached;

    /* Compact Q30 RoPE phasors (saves 18 KiB vs full sin/cos LUT) */
    int32_t rope_c[ROPE_V2_HALF];
    int32_t rope_s[ROPE_V2_HALF];
    int32_t rope_pos;

    int16_t xq16[W_MAX_X];
    int32_t xs16;
    int16_t ctx16[NHEAD * HDIM];
    int32_t ctxs16;
    int64_t resid[W_MAX_X];
    int64_t norm_wide[W_MAX_X];
    int64_t Y[MAX_OUT];
    int8_t  f1q[MAX_OUT];
    int32_t f1s[8];
    int64_t ctx_wide[NHEAD * HDIM];
    int16_t apq[CTX_MAX];
    int32_t aps;
    int32_t hq16[W_MAX_X];
} Infer;

static Infer G;

static PsxqTensor *find_blk_tensor(int layer, const char *suffix) {
    char name[64];
    char *p = name;
    const char *s = "blocks.";
    while (*s) *p++ = *s++;
    *p++ = (char)('0' + layer);
    *p++ = '.';
    s = suffix;
    while (*s) *p++ = *s++;
    *p = 0;
    return psxq_find(&G.exp_model, name);
}

/* ---------------- RMSNorm & Compact Q30 RoPE ---------------- */

static void rmsnorm_to_wide(const int64_t *x_wide, const PsxqTensor *wt,
                            int64_t *out_wide, int32_t *out_q16) {
    const int W = (int)G.exp_model.hdr.W;
    int32_t xq16[W_MAX_X];
    uint64_t ssum = 0;
    for (int i = 0; i < W; i++) {
        int32_t v = (int32_t)(x_wide[i] >> 16);
        xq16[i] = v;
        ssum += (uint64_t)((int64_t)v * (int64_t)v);
    }
    uint64_t ms = (ssum / (uint64_t)W) + 1ULL;
    uint64_t sq = isqrt64(ms);
    int64_t rstd = sq ? ((int64_t)1 << 32) / (int64_t)sq : 0;
    if (rstd > 0x7FFFFFFF) rstd = 0x7FFFFFFF;
    const int8_t *w8 = (const int8_t *)wt->packed;
    const int32_t ws = (int32_t)wt->scales[0];
    for (int i = 0; i < W; i++) {
        int64_t xn = ((int64_t)xq16[i] * rstd) >> 16;
        int32_t wq16 = (int32_t)w8[i] * ws;
        int64_t yw = xn * (int64_t)wq16;
        if (out_wide) out_wide[i] = yw;
        if (out_q16)  out_q16[i]  = (int32_t)(yw >> 16);
    }
}

static void rope_advance_to(int32_t target_pos) {
    if (G.rope_pos == target_pos) return;
    if (target_pos == 0 || G.rope_pos < 0 || target_pos < G.rope_pos) {
        for (int i = 0; i < ROPE_V2_HALF; i++) {
            G.rope_c[i] = (1 << 30);
            G.rope_s[i] = 0;
        }
        G.rope_pos = 0;
    }
    while (G.rope_pos < target_pos) {
        for (int i = 0; i < ROPE_V2_HALF; i++) {
            int64_t c = G.rope_c[i], s = G.rope_s[i];
            int64_t dc = rope_dcos_q30[i], ds = rope_dsin_q30[i];
            G.rope_c[i] = (int32_t)((c * dc - s * ds) >> 30);
            G.rope_s[i] = (int32_t)((s * dc + c * ds) >> 30);
        }
        G.rope_pos++;
    }
}

static void apply_rope_wide_cs(int64_t *v, uint32_t D, const int32_t *rc, const int32_t *rs) {
    uint32_t half = D >> 1;
    for (uint32_t i = 0; i < half; i++) {
        int64_t x0 = v[2 * i];
        int64_t x1 = v[2 * i + 1];
        int64_t c = rc[i] >> 15; /* Q15 */
        int64_t s = rs[i] >> 15;
        v[2 * i]     = (x0 * c - x1 * s) >> 15;
        v[2 * i + 1] = (x0 * s + x1 * c) >> 15;
    }
}

static void apply_rope_wide(int64_t *v, uint32_t D) {
    apply_rope_wide_cs(v, D, G.rope_c, G.rope_s);
}

/* ---------------- forward steps ---------------- */

static __attribute__((noinline)) void run_attn_for_token(int layer, int T,
                                                         const int8_t *qbuf,
                                                         const int32_t *qs,
                                                         int16_t *ctx16_out,
                                                         int32_t *ctxs16_out) {
    const uint32_t D = G.exp_model.hdr.Dkv;
    const uint32_t H = G.exp_model.hdr.Hq;
    const uint32_t CTX = infer_ctx_max();
    const uint32_t kv_base = (uint32_t)layer * CTX;
    const int64_t iscale = (D == 36) ? 10923 : 11585;

    for (uint32_t h = 0; h < H; h++) {
        /* Copy qh (32 B) into zero-wait-state Scratchpad SRAM for the T-token dot loop */
        int8_t *qh = (int8_t *)PSX_SCRATCHPAD_I32;
        memcpy(qh, qbuf + h * D, D);
        int64_t smax = INT64_MIN;
        int64_t sc[CTX_MAX];
        const int32_t qsh = qs[h];
        const int qsh_fit32 = (qsh >= 0 && qsh <= 32767);
        for (int j = 0; j < T; j++) {
            const int8_t *kj = G.kcache + (kv_base + (uint32_t)j) * D;
            int32_t acc = 0;
            for (uint32_t d = 0; d < D; d += 4)
                acc += (int32_t)qh[d]     * kj[d]     +
                       (int32_t)qh[d + 1] * kj[d + 1] +
                       (int32_t)qh[d + 2] * kj[d + 2] +
                       (int32_t)qh[d + 3] * kj[d + 3];
            int64_t prod = qsh_fit32
                ? ((int64_t)acc * (qsh * (int32_t)G.kscale[kv_base + (uint32_t)j]))
                : ((int64_t)acc * qsh * G.kscale[kv_base + (uint32_t)j]);
            int64_t s = ((prod >> 16) * iscale) >> 16;
            sc[j] = s;
            if (s > smax) smax = s;
        }
        int64_t wsum = 0;
        int32_t wq[CTX_MAX];
        for (int j = 0; j < T; j++) {
            int64_t diff = smax - sc[j];
            int32_t arg = diff > 0x7FFFFFFF ? -0x7FFFFFFF : -(int32_t)diff;
            int32_t w = fx_exp(arg);
            wq[j] = w;
            wsum += w;
        }
        int32_t pmax = 0;
        uint64_t inv_wsum = wsum ? (((uint64_t)1 << 32) / (uint64_t)wsum) : 0;
        for (int j = 0; j < T; j++) {
            int32_t wj = wq[j];
            int32_t p = wj ? (int32_t)(((uint64_t)(uint32_t)wj * inv_wsum) >> 16) : 0;
            wq[j] = p;
            if (p > pmax) pmax = p;
        }
        int32_t aps = (pmax <= 32767) ? 1 : ((pmax <= 65534) ? 2 : 3);
        if (aps == 1) {
            for (int j = 0; j < T; j++) {
                int32_t q = wq[j];
                G.apq[j] = (int16_t)(q > 32767 ? 32767 : (q < 0 ? 0 : q));
            }
        } else if (aps == 2) {
            for (int j = 0; j < T; j++) {
                int32_t q = (wq[j] + 1) >> 1;
                G.apq[j] = (int16_t)(q > 32767 ? 32767 : (q < 0 ? 0 : q));
            }
        } else {
            for (int j = 0; j < T; j++) {
                int32_t q = (wq[j] + 1) / 3;
                G.apq[j] = (int16_t)(q > 32767 ? 32767 : (q < 0 ? 0 : q));
            }
        }
        G.aps = aps;

        /* Accumulate head context in zero-wait-state Scratchpad SRAM (offset +32 B, 8-B aligned!) */
        int64_t *cd = (int64_t *)(PSX_SCRATCHPAD_I32 + 16);
        memset(cd, 0, D * sizeof(int64_t));
        for (int j = 0; j < T; j++) {
            int32_t ap = G.apq[j];
            if (!ap) continue;
            int64_t cj = (int64_t)(ap * aps) * (int64_t)G.vscale[kv_base + (uint32_t)j];
            const int8_t *vj = G.vcache + (kv_base + (uint32_t)j) * D;
            if (cj <= 0x7FFFFFFFLL) {
                int32_t cj32 = (int32_t)cj;
                for (uint32_t d = 0; d < D; d += 4) {
                    cd[d]     += (int64_t)cj32 * (int32_t)vj[d];
                    cd[d + 1] += (int64_t)cj32 * (int32_t)vj[d + 1];
                    cd[d + 2] += (int64_t)cj32 * (int32_t)vj[d + 2];
                    cd[d + 3] += (int64_t)cj32 * (int32_t)vj[d + 3];
                }
            } else {
                for (uint32_t d = 0; d < D; d++)
                    cd[d] += cj * vj[d];
            }
        }
        memcpy(G.ctx_wide + h * D, cd, D * sizeof(int64_t));
    }
    fx_requant16(G.ctx_wide, (int32_t)(H * D), ctx16_out, ctxs16_out);
}

static void block_forward(int layer, int t) {
    const uint32_t W = G.exp_model.hdr.W;
    const uint32_t D = G.exp_model.hdr.Dkv;
    const uint32_t H = G.exp_model.hdr.Hq;
    const int T = t + 1;

    /* Pre-attention RMSNorm -> int16 acts */
    rmsnorm_to_wide(G.resid, G.blk_n1[layer], G.norm_wide, NULL);
    fx_requant16(G.norm_wide, (int32_t)W, G.xq16, &G.xs16);

    int8_t  qbuf[NHEAD * HDIM];
    int8_t  kbuf[HDIM], vbuf[HDIM];
    int32_t qs[NHEAD], ks, vs;

    fx_linear_q16(G.xq16, G.xs16, G.blk_w[layer][W_Q], G.Y);
    for (uint32_t h = 0; h < H; h++) {
        apply_rope_wide(G.Y + h * D, D);
        fx_requant(G.Y + h * D, (int32_t)D, qbuf + h * D, &qs[h]);
    }

    fx_linear_q16(G.xq16, G.xs16, G.blk_w[layer][W_K], G.Y);
    apply_rope_wide(G.Y, D);
    fx_requant(G.Y, (int32_t)D, kbuf, &ks);

    fx_linear_q16(G.xq16, G.xs16, G.blk_w[layer][W_V], G.Y);
    fx_requant(G.Y, (int32_t)D, vbuf, &vs);

    const uint32_t CTX = infer_ctx_max();
    const uint32_t kv_base = (uint32_t)layer * CTX;
    memcpy(G.kcache + (kv_base + (uint32_t)t) * D, kbuf, D * sizeof(int8_t));
    G.kscale[kv_base + (uint32_t)t] = (uint16_t)(ks > 65535 ? 65535 : (ks < 1 ? 1 : ks));
    memcpy(G.vcache + (kv_base + (uint32_t)t) * D, vbuf, D * sizeof(int8_t));
    G.vscale[kv_base + (uint32_t)t] = (uint16_t)(vs > 65535 ? 65535 : (vs < 1 ? 1 : vs));

    run_attn_for_token(layer, T, qbuf, qs, G.ctx16, &G.ctxs16);
    fx_linear_q16(G.ctx16, G.ctxs16, G.blk_w[layer][W_O], G.Y);
    for (uint32_t i = 0; i < W; i++) G.resid[i] += G.Y[i];

    /* Pre-FFN RMSNorm -> int16 acts -> ffn1 -> grouped int8 ReLU -> sparse ffn2 */
    rmsnorm_to_wide(G.resid, G.blk_n2[layer], G.norm_wide, NULL);
    fx_requant16(G.norm_wide, (int32_t)W, G.xq16, &G.xs16);
    fx_linear_q16(G.xq16, G.xs16, G.blk_w[layer][W_F1], G.Y);
    const uint32_t F = G.exp_model.hdr.F;
    fx_requant_g_relu(G.Y, (int32_t)F, G.f1q, G.f1s);

    PsxqTensor *wf2 = G.blk_w[layer][W_F2];
#ifdef INFER_INT8_EMB_ONLY
    fx_linear_qg_sparse_add(G.f1q, G.f1s, wf2, G.resid);
#else
    if (wf2->flags & PSXQ_FLAG_TRANSPOSED) {
        fx_linear_qg_sparse_add(G.f1q, G.f1s, wf2, G.resid);
    } else {
        fx_linear_qg(G.f1q, G.f1s, wf2, NULL, NULL, G.Y);
        for (uint32_t i = 0; i < W; i++) G.resid[i] += G.Y[i];
    }
#endif
}

#ifndef INFER_INT8_EMB_ONLY
/* Score one vocab/centroid row against hq16 (kept in Scratchpad SRAM). */
static int64_t score_row_sp(const PsxqTensor *emb, uint32_t row,
                            const int32_t *h_sp) {
    const uint32_t in = emb->dims[emb->ndims - 1];
    const uint32_t ng = emb->n_groups;
    const uint32_t gsz = in / ng;
    const uint16_t *sw = emb->scales + row * ng;
    int64_t num = 0;
    if (emb->bits == 4) {
        const uint8_t *pk = emb->packed + (row * in) / 2;
        const uint32_t grp_bytes = gsz >> 1;
        for (uint32_t g = 0; g < ng; g++) {
            int32_t acc = fx_dot4_i32(pk + g * grp_bytes, h_sp + g * gsz, (int)gsz);
            num += (int64_t)acc * (int32_t)sw[g];
        }
    } else {
        const int8_t *er = (const int8_t *)emb->packed + row * in;
        for (uint32_t g = 0; g < ng; g++) {
            int64_t acc = fx_dot8_i32(er + g * gsz, h_sp + g * gsz, (int)gsz);
            num += acc * (int32_t)sw[g];
        }
    }
    return num >> 16;
}
#endif

/* Fast int8 per-row scoring using 15-bit shifted h16 in Scratchpad SRAM + GTE MVMVA.
 * Eliminates 64-bit multiplies in the vocab head (~6x faster on PS1 R3000A!). */
static int g_h16_shift = 0;

static void prepare_h16_scratchpad(const int32_t *hq16, uint32_t W) {
    int32_t maxabs = 0;
    for (uint32_t i = 0; i < W; i++) {
        int32_t a = hq16[i] < 0 ? -hq16[i] : hq16[i];
        if (a > maxabs) maxabs = a;
    }
    int sh = 0;
    while ((maxabs >> sh) > 32767 && sh < 15) sh++;
    g_h16_shift = sh;
    int16_t *h16 = PSX_SCRATCHPAD_I16;
    for (uint32_t i = 0; i < W; i++)
        h16[i] = (int16_t)(hq16[i] >> sh);
}

static inline int64_t score_row_i16_sp(const PsxqTensor *emb, uint32_t row,
                                       const int16_t *h16) {
    const uint32_t in = emb->dims[emb->ndims - 1];
    const int8_t *er = (const int8_t *)emb->packed + row * in;
    int32_t acc = fx_dot8_i16(er, h16, (int)in);
    int64_t num = (int64_t)acc * (int32_t)emb->scales[row];
    return (num << g_h16_shift) >> 16;
}

#if PSX_USE_GTE
static inline void score_3rows_i16_gte(const PsxqTensor *emb,
                                       uint32_t r0, uint32_t r1, uint32_t r2,
                                       const int16_t *h16,
                                       int64_t *s0, int64_t *s1, int64_t *s2) {
    const uint32_t in = emb->dims[emb->ndims - 1];
    const int8_t *w0 = (const int8_t *)emb->packed + r0 * in;
    const int8_t *w1 = (const int8_t *)emb->packed + r1 * in;
    const int8_t *w2 = (const int8_t *)emb->packed + r2 * in;
    int32_t a0, a1, a2;
    fx_gte_dot3_i8_i16(w0, w1, w2, h16, (int)in, &a0, &a1, &a2);
    *s0 = (((int64_t)a0 * (int32_t)emb->scales[r0]) << g_h16_shift) >> 16;
    *s1 = (((int64_t)a1 * (int32_t)emb->scales[r1]) << g_h16_shift) >> 16;
    *s2 = (((int64_t)a2 * (int32_t)emb->scales[r2]) << g_h16_shift) >> 16;
}
#endif

#define TOK_BANNED(r) ((r) == 0 || (r) == 1 || (r) == 3)

static uint32_t g_rng = 0x9E3779B9u;
static int32_t  g_inv_temp = 0;
static uint32_t g_cluster_k = 0;
static int      g_topk_lim = TOPK_SAMP;
static int      g_no_rep_3g = 0;
static uint16_t g_gen_hist[64];
static int      g_gen_hist_n = 0;
static uint16_t g_prompt_toks[PROMPT_TOK_MAX];
static int      g_n_prompt_toks = 0;

void infer_set_temperature_q16(int32_t temp_q16) {
    g_inv_temp = (temp_q16 > 0)
        ? (int32_t)(((int64_t)65536 << 16) / temp_q16) : 0;
}

void infer_seed(uint32_t s) { g_rng = s ? s : 0x9E3779B9u; }
void infer_set_cluster_k(uint32_t k) { g_cluster_k = k; }
void infer_set_topk(int k) {
    if (k < 1) k = 1;
    if (k > TOPK_SAMP) k = TOPK_SAMP;
    g_topk_lim = k;
}
void infer_set_no_repeat_3gram(int enabled) { g_no_rep_3g = enabled ? 1 : 0; }
void infer_clear_turn_history(void) { g_gen_hist_n = 0; }
void infer_record_gen_token(uint32_t tok) {
    if (g_gen_hist_n < 64) {
        g_gen_hist[g_gen_hist_n++] = (uint16_t)tok;
    } else {
        memmove(g_gen_hist, g_gen_hist + 1, 63 * sizeof(uint16_t));
        g_gen_hist[63] = (uint16_t)tok;
    }
}

static inline int is_repeat_3gram(uint32_t r) {
    if (!g_no_rep_3g || g_gen_hist_n < 3 || r < 8u) return 0;
    uint16_t p2 = g_gen_hist[g_gen_hist_n - 2];
    uint16_t p1 = g_gen_hist[g_gen_hist_n - 1];
    for (int i = 0; i <= g_gen_hist_n - 3; i++) {
        if (g_gen_hist[i] == p2 && g_gen_hist[i + 1] == p1 && g_gen_hist[i + 2] == (uint16_t)r)
            return 1;
    }
    return 0;
}

void infer_set_prompt_tokens(const uint32_t *ids, int n) {
    g_n_prompt_toks = 0;
    if (!ids || n <= 0) return;
    for (int i = 0; i < n && g_n_prompt_toks < PROMPT_TOK_MAX; i++) {
        uint32_t id = ids[i];
        if (id < 8u || id >= WC_VOCAB) continue;
        int dup = 0;
        for (int j = 0; j < g_n_prompt_toks; j++) {
            if (g_prompt_toks[j] == (uint16_t)id) { dup = 1; break; }
        }
        if (!dup) g_prompt_toks[g_n_prompt_toks++] = (uint16_t)id;
    }
}

typedef struct {
    uint32_t id[TOPK_SAMP];
    int64_t  sc[TOPK_SAMP];
    int      n;
    int      min_i;
    int64_t  min_s;
} TopK;

static void topk_init(TopK *tk) {
    tk->n = 0;
    tk->min_i = 0;
    tk->min_s = INT64_MAX;
}

static inline void topk_push(TopK *tk, uint32_t id, int64_t s) {
    if (is_repeat_3gram(id)) return;
    if (tk->n < g_topk_lim) {
        int i = tk->n++;
        tk->id[i] = id;
        tk->sc[i] = s;
        if (s < tk->min_s) { tk->min_s = s; tk->min_i = i; }
    } else if (s > tk->min_s) {
        tk->id[tk->min_i] = id;
        tk->sc[tk->min_i] = s;
        int mi = 0;
        int64_t ms = tk->sc[0];
        for (int i = 1; i < g_topk_lim; i++) {
            if (tk->sc[i] < ms) { ms = tk->sc[i]; mi = i; }
        }
        tk->min_i = mi;
        tk->min_s = ms;
    }
}

static inline void topk_push_unique(TopK *tk, uint32_t id, int64_t s) {
    for (int i = 0; i < tk->n; i++) {
        if (tk->id[i] == id) return;
    }
    topk_push(tk, id, s);
}

static __attribute__((optimize("Os"))) uint32_t topk_sample(const TopK *tk) {
    if (tk->n <= 0) return 2;
    int64_t smax = tk->sc[0];
    uint32_t best = tk->id[0];
    for (int i = 1; i < tk->n; i++) {
        if (tk->sc[i] > smax) { smax = tk->sc[i]; best = tk->id[i]; }
    }
    if (g_inv_temp <= 0) return best;

    uint32_t w[TOPK_SAMP];
    uint32_t wsum = 0;
    for (int i = 0; i < tk->n; i++) {
        int64_t diff = smax - tk->sc[i];
        int64_t scaled = (diff * (int64_t)g_inv_temp) >> 16;
        int32_t arg = (scaled > 0x7FFFFFFF) ? -0x7FFFFFFF : -(int32_t)scaled;
        uint32_t wi = (uint32_t)fx_exp(arg);
        w[i] = wi;
        wsum += wi;
    }
    if (!wsum) return best;
    uint32_t r = xorshift32(&g_rng) % wsum;
    uint32_t acc = 0;
    for (int i = 0; i < tk->n; i++) {
        acc += w[i];
        if (r < acc) return tk->id[i];
    }
    return best;
}

#ifndef INFER_INT8_EMB_ONLY
static uint32_t output_select(const int32_t *h_sp) {
    const PsxqTensor *emb = G.t_emb;
    uint32_t nv = G.emb_vocab;
    if (g_inv_temp <= 0) {
        uint32_t best = 2;
        int64_t bests = INT64_MIN;
        for (uint32_t r = 0; r < nv; r++) {
            if (TOK_BANNED(r) || is_repeat_3gram(r)) continue;
            int64_t s = score_row_sp(emb, r, h_sp);
            if (s > bests) { bests = s; best = r; }
        }
        return best;
    }
    TopK tk;
    topk_init(&tk);
    for (uint32_t r = 0; r < nv; r++) {
        if (TOK_BANNED(r) || is_repeat_3gram(r)) continue;
        topk_push(&tk, r, score_row_sp(emb, r, h_sp));
    }
    return topk_sample(&tk);
}

static uint32_t output_select_clustered(uint32_t k, const int32_t *h_sp) {
    const PsxqTensor *emb = G.t_emb;
    const PsxqTensor *ce  = G.t_cent;
    if (!ce || !emb) return output_select(h_sp);

    int64_t cs[N_CLUSTERS];
    uint8_t sel[N_CLUSTERS];
    memset(sel, 0, sizeof(sel));
    for (uint32_t c = 0; c < N_CLUSTERS; c++)
        cs[c] = score_row_sp(ce, c, h_sp);

    for (uint32_t kk = 0; kk < k && kk < N_CLUSTERS; kk++) {
        int64_t bs = INT64_MIN;
        uint32_t bc = 0;
        for (uint32_t c = 0; c < N_CLUSTERS; c++)
            if (!sel[c] && cs[c] > bs) { bs = cs[c]; bc = c; }
        sel[bc] = 1;
    }

    uint32_t nv = G.emb_vocab;
    if (g_inv_temp <= 0) {
        uint32_t best = 2;
        int64_t bests = INT64_MIN;
        for (uint32_t c = 0; c < N_CLUSTERS; c++) {
            if (!sel[c]) continue;
            uint32_t s0 = CLUSTER_OFF[c];
            uint32_t s1 = CLUSTER_OFF[c + 1];
            for (uint32_t idx = s0; idx < s1; idx++) {
                uint32_t r = CLUSTER_MEM[idx];
                if (r >= nv || TOK_BANNED(r) || is_repeat_3gram(r)) continue;
                int64_t s = score_row_sp(emb, r, h_sp);
                if (s > bests) { bests = s; best = r; }
            }
        }
        return best;
    }

    TopK tk;
    topk_init(&tk);
    for (uint32_t c = 0; c < N_CLUSTERS; c++) {
        if (!sel[c]) continue;
        uint32_t s0 = CLUSTER_OFF[c];
        uint32_t s1 = CLUSTER_OFF[c + 1];
        for (uint32_t idx = s0; idx < s1; idx++) {
            uint32_t r = CLUSTER_MEM[idx];
            if (r >= nv || TOK_BANNED(r) || is_repeat_3gram(r)) continue;
            topk_push(&tk, r, score_row_sp(emb, r, h_sp));
        }
    }
    return topk_sample(&tk);
}
#endif

static __attribute__((optimize("Os"))) uint32_t output_select_i16(const int16_t *h16) {
    const PsxqTensor *emb = G.t_emb;
    uint32_t nv = G.emb_vocab;
    TopK tk;
    topk_init(&tk);
    uint32_t best = 2;
    int64_t bests = INT64_MIN;
    int sampling = (g_inv_temp > 0);

    uint32_t r = 0;
#if PSX_USE_GTE
    for (; r + 2 < nv; r += 3) {
        int64_t s0, s1, s2;
        score_3rows_i16_gte(emb, r, r + 1, r + 2, h16, &s0, &s1, &s2);
        uint32_t rs[3] = { r, r + 1, r + 2 };
        int64_t  ss[3] = { s0, s1, s2 };
        for (int k = 0; k < 3; k++) {
            if (TOK_BANNED(rs[k]) || is_repeat_3gram(rs[k])) continue;
            if (sampling) topk_push(&tk, rs[k], ss[k]);
            else if (ss[k] > bests) { bests = ss[k]; best = rs[k]; }
        }
    }
#endif
    for (; r < nv; r++) {
        if (TOK_BANNED(r) || is_repeat_3gram(r)) continue;
        int64_t s = score_row_i16_sp(emb, r, h16);
        if (sampling) topk_push(&tk, r, s);
        else if (s > bests) { bests = s; best = r; }
    }
    return sampling ? topk_sample(&tk) : best;
}

static uint32_t output_select_clustered_i16(uint32_t k, const int16_t *h16) {
    const PsxqTensor *emb = G.t_emb;
    const PsxqTensor *ce  = G.t_cent;
    if (!ce || !emb) return output_select_i16(h16);

    int64_t cs[N_CLUSTERS];
    uint8_t sel[N_CLUSTERS];
    memset(sel, 0, sizeof(sel));
    uint32_t c = 0;
#if PSX_USE_GTE
    if (ce->bits == 8 && ce->n_groups == 1) {
        for (; c + 2 < N_CLUSTERS; c += 3)
            score_3rows_i16_gte(ce, c, c + 1, c + 2, h16, &cs[c], &cs[c + 1], &cs[c + 2]);
    }
#endif
    for (; c < N_CLUSTERS; c++)
        cs[c] = score_row_i16_sp(ce, c, h16);

    for (uint32_t kk = 0; kk < k && kk < N_CLUSTERS; kk++) {
        int64_t bs = INT64_MIN;
        uint32_t bc = 0;
        for (uint32_t ci = 0; ci < N_CLUSTERS; ci++)
            if (!sel[ci] && cs[ci] > bs) { bs = cs[ci]; bc = ci; }
        sel[bc] = 1;
    }

    uint32_t nv = G.emb_vocab;
    TopK tk;
    topk_init(&tk);
    uint32_t best = 2;
    int64_t bests = INT64_MIN;
    int sampling = (g_inv_temp > 0);

    for (uint32_t ci = 0; ci < N_CLUSTERS; ci++) {
        if (!sel[ci]) continue;
        uint32_t s0 = CLUSTER_OFF[ci];
        uint32_t s1 = CLUSTER_OFF[ci + 1];
        uint32_t idx = s0;
#if PSX_USE_GTE
        while (idx + 2 < s1) {
            uint32_t r0 = CLUSTER_MEM[idx], r1 = CLUSTER_MEM[idx + 1], r2 = CLUSTER_MEM[idx + 2];
            if (r0 < nv && r1 < nv && r2 < nv) {
                int64_t v0, v1, v2;
                score_3rows_i16_gte(emb, r0, r1, r2, h16, &v0, &v1, &v2);
                uint32_t rs[3] = { r0, r1, r2 };
                int64_t  ss[3] = { v0, v1, v2 };
                for (int m = 0; m < 3; m++) {
                    if (TOK_BANNED(rs[m]) || is_repeat_3gram(rs[m])) continue;
                    if (sampling) topk_push(&tk, rs[m], ss[m]);
                    else if (ss[m] > bests) { bests = ss[m]; best = rs[m]; }
                }
                idx += 3;
                continue;
            }
            break;
        }
#endif
        for (; idx < s1; idx++) {
            uint32_t r = CLUSTER_MEM[idx];
            if (r >= nv || TOK_BANNED(r) || is_repeat_3gram(r)) continue;
            int64_t s = score_row_i16_sp(emb, r, h16);
            if (sampling) topk_push(&tk, r, s);
            else if (s > bests) { bests = s; best = r; }
        }
    }
    /* Always score critical control tokens (<eos>=2, <tool>=6, </tool>=7) AND up to 32
     * unique user prompt token IDs (D3 fix: +~0.6 ms/tok) so k=4 NEVER misses a tool
     * trigger, stop token, rare Factbook entity subword, or user name! */
    {
        static const uint32_t ctrl[3] = { 2, 6, 7 };
        for (int m = 0; m < 3; m++) {
            uint32_t r = ctrl[m];
            if (r >= nv) continue;
            int64_t s = score_row_i16_sp(emb, r, h16);
            if (sampling) topk_push_unique(&tk, r, s);
            else if (s > bests) { bests = s; best = r; }
        }
        for (int m = 0; m < g_n_prompt_toks; m++) {
            uint32_t r = (uint32_t)g_prompt_toks[m];
            if (r >= nv || TOK_BANNED(r) || is_repeat_3gram(r)) continue;
            int64_t s = score_row_i16_sp(emb, r, h16);
            if (sampling) topk_push_unique(&tk, r, s);
            else if (s > bests) { bests = s; best = r; }
        }
    }
    return sampling ? topk_sample(&tk) : best;
}

/* ---------------- public API ---------------- */

__attribute__((optimize("Os"))) int infer_init_shared(const uint8_t *shared_emb, uint32_t size) {
    int prev_logged = G.ready_logged;
    memset(&G, 0, sizeof(G));
    G.ready_logged = prev_logged;
    fx_gte_enable();
    /* Parse SHARED.EMB using G.exp_model as scratch (overwritten by infer_bind_expert),
     * saving ~5.2 KiB BSS by keeping only the 2 shared tensor descriptors! */
    if (psxq_load(&G.exp_model, shared_emb, size) != 0) return -1;
    build_exp2_lut();

    const PsxqTensor *te = psxq_find(&G.exp_model, "tok_emb.weight");
    const PsxqTensor *tc = psxq_find(&G.exp_model, "cluster_centroids");
    if (!te) return -2;
    G.emb_tensor = *te;
    G.t_emb = &G.emb_tensor;
    G.emb_vocab = G.exp_model.hdr.vocab;
    if (tc) {
        G.cent_tensor = *tc;
        G.t_cent = &G.cent_tensor;
        G.has_cent = 1;
    } else {
        G.t_cent = NULL;
        G.has_cent = 0;
    }
    G.shared_ready = 1;
    return 0;
}

static __attribute__((optimize("Os"))) int infer_bind_expert_internal(const uint8_t *expert_data, uint32_t size, int check_crc) {
    if (!G.shared_ready) return -10;
    if ((check_crc ? psxq_load(&G.exp_model, expert_data, size)
                   : psxq_load_nocrc(&G.exp_model, expert_data, size)) != 0)
        return -1;

    G.t_nf = psxq_find(&G.exp_model, "norm.weight");
    if (!G.t_nf) return -2;

    const int W = (int)G.exp_model.hdr.W;
    const uint32_t eff_ctx = infer_ctx_max();
    if (W > W_MAX_X || G.exp_model.hdr.L > L_MAX) return -4;
    if (G.exp_model.hdr.L * eff_ctx * G.exp_model.hdr.Dkv > KV_ELEMS_MAX) return -5;
    if (G.exp_model.hdr.L * eff_ctx > KV_SCALES_MAX) return -5;

    for (int l = 0; l < (int)G.exp_model.hdr.L; l++) {
        G.blk_n1[l]      = find_blk_tensor(l, "norm1.weight");
        G.blk_n2[l]      = find_blk_tensor(l, "norm2.weight");
        G.blk_w[l][W_Q]  = find_blk_tensor(l, "q_proj.weight");
        G.blk_w[l][W_K]  = find_blk_tensor(l, "k_proj.weight");
        G.blk_w[l][W_V]  = find_blk_tensor(l, "v_proj.weight");
        G.blk_w[l][W_O]  = find_blk_tensor(l, "o_proj.weight");
        G.blk_w[l][W_F1] = find_blk_tensor(l, "ffn1.weight");
        G.blk_w[l][W_F2] = find_blk_tensor(l, "ffn2.weight");
        if (!G.blk_n1[l] || !G.blk_n2[l]) return -3;
        for (int k = 0; k < 6; k++)
            if (!G.blk_w[l][k]) return -3;
    }

    G.rope_pos = -1;
    G.n_cached = 0;
    if (!G.ready_logged) {
        G.ready_logged = 1;
        log_len = 0;
        log_str("INFER_V3_READY vocab=");
        log_u32(G.emb_vocab);
        log_str(" L=");
        log_u32(G.exp_model.hdr.L);
        log_str(" W=");
        log_u32(G.exp_model.hdr.W);
        log_str(" gte=");
        log_u32(PSX_USE_GTE);
    }
    return 0;
}

int infer_bind_expert(const uint8_t *expert_data, uint32_t size) {
    return infer_bind_expert_internal(expert_data, size, 1);
}

int infer_bind_expert_verified(const uint8_t *expert_data, uint32_t size) {
    return infer_bind_expert_internal(expert_data, size, 0);
}

const void *infer_shared_emb_tensor(void) {
    return G.shared_ready ? (const void *)G.t_emb : NULL;
}

__attribute__((optimize("Os"))) int infer_init(const uint8_t *qmodel_data, uint32_t size) {
    int rc = infer_init_shared(qmodel_data, size);
    if (rc != 0) return rc;
    return infer_bind_expert(qmodel_data, size);
}

void infer_reset_kv(void) {
    G.n_cached = 0;
    G.rope_pos = -1;
}

uint32_t infer_ctx_max(void) {
    uint32_t c = G.exp_model.hdr.ctx;
    return (c && c < CTX_MAX) ? c : CTX_MAX;
}

/* M5: 3-token batched transformer block for prompt prefill.
 * Shares W_Q, W_K, W_V, W_O, W_F1 weight reads across 3 tokens via GTE V0/V1/V2.
 * Bit-exact with calling block_forward(layer, t0+0..2) sequentially. */
static void block_forward_batch3(int layer, int t0,
                                 int64_t resid3[3][W_MAX_X],
                                 const int32_t rc[3][HDIM / 2],
                                 const int32_t rs[3][HDIM / 2]) {
    const uint32_t W = G.exp_model.hdr.W;
    const uint32_t D = G.exp_model.hdr.Dkv;
    const uint32_t H = G.exp_model.hdr.Hq;
    const uint32_t F = G.exp_model.hdr.F;
    const uint32_t CTX = infer_ctx_max();
    const uint32_t kv_base = (uint32_t)layer * CTX;

    int16_t xq3[3][W_MAX_X];
    int32_t xs3[3];
    int64_t Y3[3][MAX_OUT];
    int8_t  qbuf3[3][NHEAD * HDIM];
    int32_t qs3[3][NHEAD];

    for (int b = 0; b < 3; b++) {
        rmsnorm_to_wide(resid3[b], G.blk_n1[layer], G.norm_wide, NULL);
        fx_requant16(G.norm_wide, (int32_t)W, xq3[b], &xs3[b]);
    }

    /* Batched Q */
    fx_linear_q16_batch3(xq3[0], xs3[0], xq3[1], xs3[1], xq3[2], xs3[2],
                         G.blk_w[layer][W_Q], Y3[0], Y3[1], Y3[2]);
    for (int b = 0; b < 3; b++) {
        for (uint32_t h = 0; h < H; h++) {
            apply_rope_wide_cs(Y3[b] + h * D, D, rc[b], rs[b]);
            fx_requant(Y3[b] + h * D, (int32_t)D, qbuf3[b] + h * D, &qs3[b][h]);
        }
    }

    /* Batched K */
    fx_linear_q16_batch3(xq3[0], xs3[0], xq3[1], xs3[1], xq3[2], xs3[2],
                         G.blk_w[layer][W_K], Y3[0], Y3[1], Y3[2]);
    for (int b = 0; b < 3; b++) {
        int8_t kbuf[HDIM];
        int32_t ks;
        apply_rope_wide_cs(Y3[b], D, rc[b], rs[b]);
        fx_requant(Y3[b], (int32_t)D, kbuf, &ks);
        memcpy(G.kcache + (kv_base + (uint32_t)(t0 + b)) * D, kbuf, D * sizeof(int8_t));
        G.kscale[kv_base + (uint32_t)(t0 + b)] = (uint16_t)(ks > 65535 ? 65535 : (ks < 1 ? 1 : ks));
    }

    /* Batched V */
    fx_linear_q16_batch3(xq3[0], xs3[0], xq3[1], xs3[1], xq3[2], xs3[2],
                         G.blk_w[layer][W_V], Y3[0], Y3[1], Y3[2]);
    for (int b = 0; b < 3; b++) {
        int8_t vbuf[HDIM];
        int32_t vs;
        fx_requant(Y3[b], (int32_t)D, vbuf, &vs);
        memcpy(G.vcache + (kv_base + (uint32_t)(t0 + b)) * D, vbuf, D * sizeof(int8_t));
        G.vscale[kv_base + (uint32_t)(t0 + b)] = (uint16_t)(vs > 65535 ? 65535 : (vs < 1 ? 1 : vs));
    }

    /* Causal attention for each of the 3 positions (t0+0, t0+1, t0+2) */
    for (int b = 0; b < 3; b++) {
        run_attn_for_token(layer, t0 + b + 1, qbuf3[b], qs3[b], xq3[b], &xs3[b]);
    }

    /* Batched O */
    fx_linear_q16_batch3(xq3[0], xs3[0], xq3[1], xs3[1], xq3[2], xs3[2],
                         G.blk_w[layer][W_O], Y3[0], Y3[1], Y3[2]);
    for (int b = 0; b < 3; b++) {
        for (uint32_t i = 0; i < W; i++) resid3[b][i] += Y3[b][i];
        rmsnorm_to_wide(resid3[b], G.blk_n2[layer], G.norm_wide, NULL);
        fx_requant16(G.norm_wide, (int32_t)W, xq3[b], &xs3[b]);
    }

    /* Batched FFN1 */
    fx_linear_q16_batch3(xq3[0], xs3[0], xq3[1], xs3[1], xq3[2], xs3[2],
                         G.blk_w[layer][W_F1], Y3[0], Y3[1], Y3[2]);

    /* ReLU + sparse GTE FFN2 per token */
    PsxqTensor *wf2 = G.blk_w[layer][W_F2];
    for (int b = 0; b < 3; b++) {
        fx_requant_g_relu(Y3[b], (int32_t)F, G.f1q, G.f1s);
#ifdef INFER_INT8_EMB_ONLY
        fx_linear_qg_sparse_add(G.f1q, G.f1s, wf2, resid3[b]);
#else
        if (wf2->flags & PSXQ_FLAG_TRANSPOSED) {
            fx_linear_qg_sparse_add(G.f1q, G.f1s, wf2, resid3[b]);
        } else {
            fx_linear_qg(G.f1q, G.f1s, wf2, NULL, NULL, G.Y);
            for (uint32_t i = 0; i < W; i++) resid3[b][i] += G.Y[i];
        }
#endif
    }
}

void infer_prefill(uint32_t tok, uint32_t pos) {
    rope_advance_to((int32_t)(pos % ROPE_V2_CTX));
    fx_emb_row(G.t_emb, tok, G.resid);
    for (int l = 0; l < (int)G.exp_model.hdr.L; l++)
        block_forward(l, (int)pos);
    G.n_cached = (int)pos + 1;
}

void infer_prefill_batch(const uint32_t *toks, int n, uint32_t start_pos) {
    int i = 0;
    const uint32_t half = G.exp_model.hdr.Dkv >> 1;
    for (; i + 2 < n; i += 3) {
        uint32_t p0 = start_pos + (uint32_t)i;
        int64_t resid3[3][W_MAX_X];
        int32_t rc[3][HDIM / 2];
        int32_t rs[3][HDIM / 2];
        for (int b = 0; b < 3; b++) {
            rope_advance_to((int32_t)((p0 + (uint32_t)b) % ROPE_V2_CTX));
            for (uint32_t k = 0; k < half; k++) {
                rc[b][k] = G.rope_c[k];
                rs[b][k] = G.rope_s[k];
            }
            fx_emb_row(G.t_emb, toks[i + b], resid3[b]);
        }
        for (int l = 0; l < (int)G.exp_model.hdr.L; l++)
            block_forward_batch3(l, (int)p0, resid3, rc, rs);
        G.n_cached = (int)(p0 + 3u);
    }
    for (; i < n; i++) {
        infer_prefill(toks[i], start_pos + (uint32_t)i);
    }
}

uint32_t infer_step(uint32_t tok, uint32_t pos) {
    infer_prefill(tok, pos);
    rmsnorm_to_wide(G.resid, G.t_nf, NULL, G.hq16);
    const uint32_t W = G.exp_model.hdr.W;

#ifdef INFER_INT8_EMB_ONLY
    prepare_h16_scratchpad(G.hq16, W);
    const int16_t *h16 = PSX_SCRATCHPAD_I16;
    if (g_cluster_k) return output_select_clustered_i16(g_cluster_k, h16);
    return output_select_i16(h16);
#else
    if (G.t_emb->bits == 8 && G.t_emb->n_groups == 1 &&
        (!G.t_cent || (G.t_cent->bits == 8 && G.t_cent->n_groups == 1))) {
        prepare_h16_scratchpad(G.hq16, W);
        const int16_t *h16 = PSX_SCRATCHPAD_I16;
        if (g_cluster_k) return output_select_clustered_i16(g_cluster_k, h16);
        return output_select_i16(h16);
    }

    /* Fallback path for int4 or multi-group embeddings */
    int32_t *h_sp = PSX_SCRATCHPAD_I32;
    for (uint32_t i = 0; i < W; i++) h_sp[i] = G.hq16[i];

    if (g_cluster_k) return output_select_clustered(g_cluster_k, h_sp);
    return output_select(h_sp);
#endif
}
