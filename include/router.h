/* PSXGPT 3.0 - Always-Resident ALL-int8 R0_ROUTER (412 -> 80 ReLU -> 21). */
#ifndef PSXGPT_ROUTER_H
#define PSXGPT_ROUTER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROUTER_IN_DIM       413
#define ROUTER_HID_DIM      80
#define ROUTER_NUM_CLASSES  22
#define ROUTER_V2_IN_DIM    391
#define ROUTER_V2_HID_DIM   64
#define ROUTER_V2_CLASSES   6
#define ROUTER_CLASSIC_ID   22
#define ROUTER_MAX_TOK      48

typedef struct {
    int      raw_class;                      /* 0..20 neural argmax */
    int      top2_class;                     /* runner-up class */
    int32_t  margin;                         /* logits[raw] - logits[top2] */
    int      n_tokens;                       /* BPE tokens encoded (<= 48) */
    int32_t  logits[ROUTER_NUM_CLASSES];     /* exact int32 logits */
} RouterResult;

/* Load & CRC-verify ROUTER.BIN from CD-ROM into resident 36 KiB slot.
 * Returns 0 on success, negative on failure. */
int router_init(void);
int router_is_ready(void);
uint32_t router_bytes(void);

/* Predict specialist class (0..20) identically to Python export/parity suite.
 * prev_class should be -1 on first turn or 0..20 from previous turn. */
int router_predict(const char *prompt, int prev_class, RouterResult *out);

/* Resolve a routed class id to an actually packed expert on CD-ROM (fallback if
 * that Wave-1 expert hasn't been added to EXPERTS.PAK yet). */
int router_resolve_packed_id(int class_id);

/* Display tags and human-friendly specialist names (supports 0..21). */
const char *router_class_tag(int class_id);
const char *router_class_name(int class_id);

#ifdef __cplusplus
}
#endif

#endif
