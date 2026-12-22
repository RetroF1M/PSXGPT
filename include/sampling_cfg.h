/* PSXGPT 3.1 - Single-Source Sampling & Turn Generation Configuration.
 *
 * Compiled into BOTH the retail PS1 executable (psxgpt_chat) and the
 * host-native truth simulator (psxsim.dll) so offline evaluation and live
 * PlayStation 1 inference can NEVER drift apart.
 */
#ifndef PSXGPT_SAMPLING_CFG_H
#define PSXGPT_SAMPLING_CFG_H

/* Clustered output-head decoding (top-k clusters of 64 tokens each; 0 = full vocab) */
#define SAMP_CLUSTER_K_DEFAULT        4u

/* Q16.16 temperatures (0 = deterministic greedy argmax) */
#define SAMP_TEMP_DECISION_Q16        0       /* 0.00: first-token / tool-trigger decision */
#define SAMP_TEMP_CHAT_LIVE_Q16       13107   /* 0.20: M2.6 DEV-swept live open-chat sampler */
#define SAMP_TOPK_LIVE                4       /* M2.6 DEV-swept top-k=4 cap */
#define SAMP_NO_REPEAT_3GRAM          1       /* M2.6 DEV-swept: eliminates 3-gram loops (13.6% -> 0.0%) */
#define SAMP_TEMP_TOOL_DREAM_Q16      22937   /* 0.35: DREAM mood/seed variation */
#define SAMP_TEMP_TOOL_DRAW_Q16       0       /* 0.00: deterministic 1/2-object SCENE extraction (variety via OBJECTS.BIN v2.1 seed/jitter!) */
#define SAMP_TEMP_TOOL_MUSIC_Q16      32768   /* 0.50: COMPOSE/PLAY_MUSIC variation */
#define SAMP_TEMP_NEURAL_DREAM_Q16    55705   /* 0.85: neural dream art catch-all */

/* Deterministic selftest RNG seed */
#define SAMP_SELFTEST_SEED            0x5EED2026u

/* Turn generation & KV window budgets */
#define SAMP_MAX_GEN                  224u
#define SAMP_MAX_PAYLOAD              236
#define SAMP_RESET_THRESH_384         160u    /* 3.1.2: keeps PS1 at 2.4-2.9 tok/s & stops late-session drift */
#define SAMP_RESET_THRESH_256         140u

#endif /* PSXGPT_SAMPLING_CFG_H */
