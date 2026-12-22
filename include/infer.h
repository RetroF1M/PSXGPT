/* PSXGPT 3.0 inference public API (supports split SHARED.EMB + .qexpert). */
#ifndef PSXGPT_INFER_H
#define PSXGPT_INFER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize shared frozen embeddings (SHARED.EMB) once at boot. Returns 0 on success. */
int infer_init_shared(const uint8_t *shared_emb, uint32_t size);

/* Bind an active specialist (.qexpert) layer image (blocks.0..6 + norm.weight).
 * Automatically resets KV cache and RoPE state. Returns 0 on success. */
int infer_bind_expert(const uint8_t *expert_data, uint32_t size);

/* Faster bind when caller already verified the CRC32 of the expert payload. */
int infer_bind_expert_verified(const uint8_t *expert_data, uint32_t size);

/* Read-only pointer to shared tok_emb.weight tensor (used by R0_ROUTER). */
const void *infer_shared_emb_tensor(void);

/* Legacy single-file monolithic .qmodel init (calls shared + expert on same buffer). */
int infer_init(const uint8_t *qmodel_data, uint32_t size);

/* Prefill one prompt token at position pos (skips final RMSNorm & output head). */
void infer_prefill(uint32_t tok, uint32_t pos);

/* M5: Batched prompt prefill using 3-vector GTE V0/V1/V2 (loads each weight tile
 * ONCE for 3 tokens; bit-exact with calling infer_prefill sequentially). */
void infer_prefill_batch(const uint32_t *toks, int n, uint32_t start_pos);

/* Feed token id at absolute position pos (0-based); returns next-token id. */
uint32_t infer_step(uint32_t tok, uint32_t pos);

/* Reset KV cache and RoPE state for a fresh conversation window. */
void infer_reset_kv(void);

/* Query active model context window (256 or 384). */
uint32_t infer_ctx_max(void);

/* Append a line to g_infer_log (debug channel read by Lua harness). */
void infer_log_append(const char *s);

/* Two-stage cluster decode: k>0 restricts output argmax to top-k clusters. */
void infer_set_cluster_k(uint32_t k);

/* Temperature sampling: temp_q16 in Q16.16. 0 = argmax (deterministic). */
void infer_set_temperature_q16(int32_t temp_q16);

/* Seed the xorshift32 sampler (0 -> fixed default seed). */
void infer_seed(uint32_t s);

/* D3 Prompt-token scoring: register up to 32 unique prompt token IDs that are
 * ALWAYS scored alongside {2, 6, 7} during k=4 clustered decode (+~0.6 ms/tok)
 * so rare entity subwords or user names are never pruned by cluster shortlist. */
void infer_set_prompt_tokens(const uint32_t *ids, int n);

/* Sampling top-k cap (1..16) and cheap within-turn no-repeat-3-gram guard. */
void infer_set_topk(int k);
void infer_set_no_repeat_3gram(int enabled);
void infer_clear_turn_history(void);
void infer_record_gen_token(uint32_t tok);

#ifdef __cplusplus
}
#endif

#endif
