/* PSXGPT 2.0 - Hardware-accelerated PS1 GPU procedural artwork renderer.
 *
 * Primitives supported:
 *  - DOP_CLEAR : solid full-screen POLY_F4
 *  - DOP_GRAD  : vertical Gouraud sky gradient POLY_G4
 *  - DOP_COLOR : pen RGB (full 8-bit 0..255)
 *  - DOP_LINE  : LINE_F2
 *  - DOP_BOX   : filled POLY_F4 (Z-order TL, TR, BL, BR)
 *  - DOP_FRAME : 4x LINE_F2 rectangle outline
 *  - DOP_TRI   : filled POLY_F3
 *  - DOP_DISC  : 12-segment POLY_F3 triangle fan (zero float math)
 *  - DOP_DOT   : crisp 2x2 POLY_F4
 */
#pragma GCC optimize("Os")

#include <string.h>
#pragma GCC optimize("Os")
#include "art.h"
#include <psxgpu.h>

/* 2-slot circular Art Replay history (~1.3 KiB BSS total):
 * slot 0 = newest artwork, slot 1 = previous artwork. */
static DrawOp g_slots[ART_SLOTS][DRAW_MAX_OPS];
static int    g_slot_n[ART_SLOTS];
static char   g_slot_title[ART_SLOTS][48];
static int    g_nslots = 0;
static int    g_cur_slot = 0;

void art_set(const DrawOp *ops, int n) {
	if (n > DRAW_MAX_OPS) n = DRAW_MAX_OPS;
	if (g_nslots > 0) {
		/* Shift slot 0 -> slot 1 so previous artwork is preserved */
		memcpy(g_slots[1], g_slots[0], (size_t)g_slot_n[0] * sizeof(DrawOp));
		g_slot_n[1] = g_slot_n[0];
		memcpy(g_slot_title[1], g_slot_title[0], sizeof(g_slot_title[1]));
		g_nslots = ART_SLOTS;
	} else {
		g_nslots = 1;
	}
	memcpy(g_slots[0], ops, (size_t)n * sizeof(DrawOp));
	g_slot_n[0] = n;
	g_slot_title[0][0] = 0;
	g_cur_slot = 0;
}

int art_count(void) { return g_nslots ? g_slot_n[g_cur_slot] : 0; }
const DrawOp *art_op(int i) {
	if (!g_nslots || i < 0 || i >= g_slot_n[g_cur_slot]) return NULL;
	return &g_slots[g_cur_slot][i];
}

void art_set_title(const char *t) {
	if (!g_nslots) return;
	strncpy(g_slot_title[0], t, sizeof(g_slot_title[0]) - 1);
	g_slot_title[0][sizeof(g_slot_title[0]) - 1] = 0;
}
const char *art_title(void) { return g_nslots ? g_slot_title[g_cur_slot] : ""; }
int art_slot_count(void) { return g_nslots; }
int art_active_slot(void) { return g_cur_slot; }
void art_select_slot(int idx) {
	if (idx >= 0 && idx < g_nslots) g_cur_slot = idx;
}

/* ---------- prim emitters ---------- */

static uint8_t c8(int c) {
	return (uint8_t)(c < 0 ? 0 : (c > 255 ? 255 : c));
}

static void emit_rect(uint8_t *b, int x0, int y0, int x1, int y1,
                      int r, int g, int bl) {
	POLY_F4 *p = (POLY_F4 *)b;
	setPolyF4(p);
	setRGB0(p, c8(r), c8(g), c8(bl));
	setXY4(p, x0, y0, x1, y0, x0, y1, x1, y1);
}

static void emit_grad(uint8_t *b, int r1, int g1, int b1,
                      int r2, int g2, int b2) {
	POLY_G4 *p = (POLY_G4 *)b;
	setPolyG4(p);
	setRGB0(p, c8(r1), c8(g1), c8(b1));
	setRGB1(p, c8(r1), c8(g1), c8(b1));
	setRGB2(p, c8(r2), c8(g2), c8(b2));
	setRGB3(p, c8(r2), c8(g2), c8(b2));
	setXY4(p, 0, 0, 320, 0, 0, 240, 320, 240);
}

static void emit_tri(uint8_t *b, int x1, int y1, int x2, int y2,
                     int x3, int y3, int r, int g, int bl) {
	POLY_F3 *p = (POLY_F3 *)b;
	setPolyF3(p);
	setRGB0(p, c8(r), c8(g), c8(bl));
	setXY3(p, x1, y1, x2, y2, x3, y3);
}

static void emit_line2(uint8_t *b, int x0, int y0, int x1, int y1,
                       int r, int g, int bl) {
	LINE_F2 *p = (LINE_F2 *)b;
	setLineF2(p);
	setRGB0(p, c8(r), c8(g), c8(bl));
	setXY2(p, x0, y0, x1, y1);
}

/* 12-gon unit circle Q10 (cos, sin) * 1024 for zero-float hardware disc fans */
static const int16_t DISC_COS[13] = {
	1024,  887,  512,    0, -512, -887,
	-1024, -887, -512,   0,  512,  887, 1024
};
static const int16_t DISC_SIN[13] = {
	   0,  512,  887, 1024,  887,  512,
	   0, -512, -887,-1024, -887, -512,    0
};

#define PUSH(PRIM_SIZE) do { \
		if (np < ART_MAX_PRIMS) { prims[np++] = b; } \
		b += (PRIM_SIZE); \
	} while (0)

uint8_t *art_emit_ops(const DrawOp *ops, int nart, uint32_t *ot_tail, uint8_t *buf) {
	uint8_t *prims[ART_MAX_PRIMS];
	int np = 0;
	uint8_t *b = buf;
	int cr = 255, cg = 255, cb = 255;
	int cleared = 0;

	if (!ops || nart < 0) nart = 0;

	for (int i = 0; i < nart; i++) {
		if (ops[i].op == DOP_CLEAR || ops[i].op == DOP_GRAD) {
			cleared = 1;
			break;
		}
	}

	if (!cleared) {
		emit_rect(b, 0, 0, 320, 240, 12, 20, 38);
		PUSH(sizeof(POLY_F4));
	}

	for (int i = 0; i < nart; i++) {
		const DrawOp *o = &ops[i];
		switch (o->op) {
		case DOP_CLEAR:
			cr = o->v[0]; cg = o->v[1]; cb = o->v[2];
			emit_rect(b, 0, 0, 320, 240, cr, cg, cb);
			PUSH(sizeof(POLY_F4));
			break;
		case DOP_GRAD:
			emit_grad(b, o->v[0], o->v[1], o->v[2], o->v[3], o->v[4], o->v[5]);
			PUSH(sizeof(POLY_G4));
			break;
		case DOP_COLOR:
			cr = o->v[0]; cg = o->v[1]; cb = o->v[2];
			break;
		case DOP_LINE:
			emit_line2(b, o->v[0], o->v[1], o->v[2], o->v[3], cr, cg, cb);
			PUSH(sizeof(LINE_F2));
			break;
		case DOP_BOX: {
			int x = o->v[0], y = o->v[1];
			int x2 = x + o->v[2], y2 = y + o->v[3];
			if (x2 > 320) x2 = 320;
			if (y2 > 240) y2 = 240;
			emit_rect(b, x, y, x2, y2, cr, cg, cb);
			PUSH(sizeof(POLY_F4));
			break;
		}
		case DOP_FRAME: {
			int x = o->v[0], y = o->v[1];
			int x2 = x + o->v[2], y2 = y + o->v[3];
			if (x2 > 320) x2 = 320;
			if (y2 > 240) y2 = 240;
			emit_line2(b,  x,  y, x2,  y, cr, cg, cb); PUSH(sizeof(LINE_F2));
			emit_line2(b, x2,  y, x2, y2, cr, cg, cb); PUSH(sizeof(LINE_F2));
			emit_line2(b, x2, y2,  x, y2, cr, cg, cb); PUSH(sizeof(LINE_F2));
			emit_line2(b,  x, y2,  x,  y, cr, cg, cb); PUSH(sizeof(LINE_F2));
			break;
		}
		case DOP_TRI:
			emit_tri(b, o->v[0], o->v[1], o->v[2], o->v[3], o->v[4], o->v[5],
			         cr, cg, cb);
			PUSH(sizeof(POLY_F3));
			break;
		case DOP_DISC: {
			int cx = o->v[0], cy = o->v[1], rad = o->v[2];
			if (rad < 1) rad = 1;
			if (rad <= 3) {
				emit_rect(b, cx - rad, cy - rad, cx + rad, cy + rad, cr, cg, cb);
				PUSH(sizeof(POLY_F4));
			} else {
				for (int s = 0; s < 12 && np < ART_MAX_PRIMS; s++) {
					int x1 = cx + ((rad * DISC_COS[s]) >> 10);
					int y1 = cy + ((rad * DISC_SIN[s]) >> 10);
					int x2 = cx + ((rad * DISC_COS[s + 1]) >> 10);
					int y2 = cy + ((rad * DISC_SIN[s + 1]) >> 10);
					emit_tri(b, cx, cy, x1, y1, x2, y2, cr, cg, cb);
					PUSH(sizeof(POLY_F3));
				}
			}
			break;
		}
		case DOP_DOT: {
			int x = o->v[0], y = o->v[1];
			emit_rect(b, x, y, x + 2, y + 2, cr, cg, cb);
			PUSH(sizeof(POLY_F4));
			break;
		}
		}
		if (np >= ART_MAX_PRIMS) break;
	}

	for (int i = np - 1; i >= 0; i--)
		addPrim(ot_tail, (void *)prims[i]);
	return b;
}

uint8_t *art_emit(uint32_t *ot_tail, uint8_t *buf) {
	const DrawOp *ops = g_nslots ? g_slots[g_cur_slot] : NULL;
	int nart = g_nslots ? g_slot_n[g_cur_slot] : 0;
	return art_emit_ops(ops, nart, ot_tail, buf);
}
