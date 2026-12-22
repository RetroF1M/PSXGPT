#ifndef PSXG_TOOLS_H
#define PSXG_TOOLS_H

#include <stdint.h>

/* Deterministic tool execution for <tool> NAME payload </tool> calls
 * produced by PSXGPT 2.0.
 *
 * tools_exec: payload string -> writes concise answer string.
 *             Returns 0 on success, -1 if tool/payload failed ("unknown").
 * tools_ids:  encodes text into 4K BPE token IDs (0% <unk>).
 * tools_name_of: returns BPE piece string for token ID.
 */

int  tools_objects_init(void);
int  tools_melodies_init(void);
int  tools_science_init(void);
void tools_set_seed(uint32_t seed);
void tools_set_draw_style(int style); /* 0=auto 70/30, 1=prefer filled, 2=prefer line sketch */
const char *tools_last_dream_traits(void);
int  tools_last_draw_was_dream(void);
int  tools_exec(const char *payload, char *out, int outsz);
int  tools_ids(const char *text, uint32_t *ids, int max_ids);
const char *tools_name_of(uint32_t tok_id);

/* ---- PSXGPT 2.0 DRAW command stream ----
 * Grammar:
 *   clear r g b                fill screen with solid colour (0-255)
 *   grad r1 g1 b1 r2 g2 b2     full-screen vertical Gouraud sky gradient
 *   color r g b                set pen colour (0-255)
 *   line x1 y1 x2 y2           draw a line (0-320 / 0-240)
 *   box x y w h                filled rectangle
 *   frame x y w h              outlined rectangle
 *   tri x1 y1 x2 y2 x3 y3      filled triangle (PS1 POLY_F3)
 *   disc cx cy r               filled circle (12-triangle fan)
 *   dot x y                    crisp 2x2 pixel
 */

#define DRAW_MAX_OPS  64
#define ART_MAX_PRIMS 384

typedef enum {
	DOP_CLEAR = 0,
	DOP_GRAD,
	DOP_COLOR,
	DOP_LINE,
	DOP_BOX,
	DOP_FRAME,
	DOP_TRI,
	DOP_DISC,
	DOP_DOT
} DrawOpCode;

typedef struct {
	uint8_t op;
	int16_t v[6];
} DrawOp;

int tools_draw_parse(const char *payload, DrawOp *ops, int max);
int tools_draw_count(void);
const DrawOp *tools_draw_op(int i);

#endif
