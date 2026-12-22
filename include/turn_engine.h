/* PSXGPT 3.1 - Portable Shared Turn Engine (PS1 Retail + Host psxsim).
 *
 * Pure platform-independent turn execution logic shared bit-for-bit between
 * src/chat_main.c (MIPS R3000A PS1) and src/psxsim_host.c (host x64 eval DLL).
 */
#ifndef PSXGPT_TURN_ENGINE_H
#define PSXGPT_TURN_ENGINE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Tool category codes reported in TurnResult.used_tool */
enum {
    TURN_TOOL_NONE           = 0,
    TURN_TOOL_LOOKUP         = 1,
    TURN_TOOL_CALC           = 2,
    TURN_TOOL_DRAW           = 3,
    TURN_TOOL_SOUND          = 4,
    TURN_TOOL_DREAM_FALLBACK = 5
};

typedef struct {
    uint32_t kv_pos;
    int      auto_route;         /* 1 = R0_ROUTER active, 0 = stay on active expert */
    int      is_selftest;        /* 1 = greedy selftest mode, 0 = live PS1 sampling */
    int      prev_route_cls;     /* -1 initially, updated on AUTO route */
    int      last_pred_cls;
    int32_t  last_route_margin;
    uint32_t cluster_k;          /* default SAMP_CLUSTER_K_DEFAULT (4) */
    int32_t  live_temp_q16;      /* default SAMP_TEMP_CHAT_LIVE_Q16 */
    int      live_topk;          /* default SAMP_TOPK_LIVE */
    int      no_repeat_3gram;    /* default SAMP_NO_REPEAT_3GRAM */
    /* M3.5 / 3.1.2 Context continuity: compact 1-turn digest & name-in-KV tracker */
    char     last_user[96];
    char     last_ai[128];
    int      last_was_lookup;
    int      name_in_kv;         /* 1 once user's name is present in current KV window */
} TurnState;

typedef struct {
    void (*on_status)(const char *msg, int cur, int tot);
    void (*on_stream_ai)(const char *partial_ans);
    void (*on_tool_badge)(const char *badge);
    void (*on_swap_progress)(const char *label, uint32_t done, uint32_t total);
    void (*on_art_ready)(const char *title);
    void (*on_gen_start)(void);
} TurnCallbacks;

typedef struct {
    char     norm_q[104];
    char     answer[560];
    char     tool_badge[32];
    char     tool_payload[768];
    char     tool_raw_ans[520];
    char     art_title[48];
    char     music_title[32];
    int      routed_cls;
    int32_t  route_margin;
    int      active_expert_id;
    int      swapped_expert;
    int      was_l2_hit;
    int      used_tool;
    int      art_pending;
    uint32_t gen_toks;
    uint32_t prefill_toks;
    uint32_t kv_pos_after;
} TurnResult;

/* Initialize TurnState to PS1 boot defaults. */
void turn_state_init(TurnState *st);

/* Reset KV cache and kv_pos = 0. */
void turn_reset_kv(TurnState *st);

/* Portable prompt & text helpers */
void     turn_append_bpe_piece(uint32_t id, char *dst, int *dp, int dsz);
int      turn_pay_starts_ci(const char *pay, const char *kw);
int      turn_str_starts_ci(const char *s, const char *pref);
int      turn_is_draw_request(const char *q);
uint32_t turn_hash_str(const char *s);
void     turn_invent_art_title(const char *prompt, uint32_t vbl_salt, char *out, int outsz);
void     turn_invent_music_title(const char *prompt, int style, uint32_t vbl_salt, char *out, int outsz);
void     turn_normalize_prompt_names(const char *in, char *out, int outsz);

/* Execute one full conversation turn identically on PS1 and psxsim.
 * Returns 0 on normal completion, negative if prompt failed to encode. */
int turn_run(TurnState *st, const char *raw_input, uint32_t rng_seed,
             uint32_t vbl_salt, const TurnCallbacks *cb, TurnResult *res);

#ifdef __cplusplus
}
#endif

#endif /* PSXGPT_TURN_ENGINE_H */
