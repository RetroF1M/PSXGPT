#ifndef PSXG_ART_H
#define PSXG_ART_H

#include <stdint.h>
#include "tools.h"

/* PSXGPT 2.5 GPU artwork renderer with 2-slot Art Replay ring (~1.3 KiB RAM).
 * Always preserves the latest 2 artworks so users can revisit them anytime from
 * the Quick Menu ("View Last Art") and flip between them with L1/R1. */

#define ART_SLOTS 2

void art_set(const DrawOp *ops, int n);
int  art_count(void);
const DrawOp *art_op(int i);

void art_set_title(const char *t);
const char *art_title(void);

int  art_slot_count(void);       /* 0, 1, or 2 stored artworks */
int  art_active_slot(void);      /* 0 = newest, 1 = previous */
void art_select_slot(int idx);   /* switch displayed slot (0 or 1) */

/* Emit prims for the active artwork into buf (room for ART_MAX_PRIMS),
 * chaining them into the OT list headed at ot_tail. */
uint8_t *art_emit(uint32_t *ot_tail, uint8_t *buf);

/* Emit prims for an explicit DrawOp array (used by Saved MC Art Gallery viewer). */
uint8_t *art_emit_ops(const DrawOp *ops, int nart, uint32_t *ot_tail, uint8_t *buf);

#endif
