/* PSXGPT 3.1 - Native PS1 Disc-Swapped MoE AI + 410K Wikipedia RAG + Memory Card.
 *
 * Runtime Engine:
 *  - Slim ~200 KiB PSXCHAT.EXE streaming SHARED.EMB (~528 KiB) & EXPERTS.PAK (~855 KiB/expert)
 *  - VRAM (640 KiB) + SPU (384 KiB) L2 Expert Cache (~0.15s warm swaps, CRC32 verified)
 *  - Sony Memory Card 1-block (8 KiB) persistent profile, personal Factbook, & 6-slot Art Gallery
 *  - Factbook v4.0 (512B sentence-safe Wikipedia + #REDIRECT aliases)
 *  - Relocated font (320,0) & logo (320,256) leaving x=384..1023 100% free for L2 Cache
 */
#pragma GCC optimize("Os")
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include <psxapi.h>
#include <psxetc.h>
#include <psxgpu.h>
#include <psxpad.h>

#include "psxq.h"
#include "infer.h"
#include "bpe_v2.h"
#include "tools.h"
#include "factbook.h"
#include "art.h"
#include "sound.h"
#include "speech.h"
#include "ui_font.h"
#include "expert_loader.h"
#include "l2_cache.h"
#include "memcard.h"
#include "router.h"
#include "net_search.h"
#include "sampling_cfg.h"
#include "turn_engine.h"

extern const uint32_t logo_px[];
extern const uint32_t logo_clut[];
#define LOGO_W 200
#define LOGO_H 40
#define LOGO_IMG_X 320
#define LOGO_IMG_Y 256
#define LOGO_CLUT_X 320
#define LOGO_CLUT_Y 304
#define LOGO_PAGE_WORDS 64
#define LOGO_CROP_X 23
#define LOGO_CROP_Y 2
#define LOGO_CROP_W 160
#define LOGO_CROP_H 35

#define SCREEN_W 320
#define SCREEN_H 240
#define OT_LEN   16
#define PRIM_BUF 11776   /* 11.5 KiB/frame: guaranteed full-chat font + UI headroom (zero dropped glyphs!) */

/* Sony PS1 NTSC TRC Title-Safe Area */
#define SAFE_L   12
#define SAFE_R   308
#define SAFE_T   14
#define SAFE_B   226

#define MAX_GEN      SAMP_MAX_GEN
#define MAX_PAYLOAD  SAMP_MAX_PAYLOAD

/* OT depth slots (higher index draws FIRST = behind lower index) */
#define OT_BG     13
#define OT_FX     12
#define OT_PANEL  10
#define OT_KEYS    8
#define OT_LOGO    5
#define OT_TEXT    2
#define OT_ICONS   1

/* Text modulation colors (128 = 1.0x bright white on SPRT_8) */
#define COL_WHITE  132, 136, 144
#define COL_BRIGHT 152, 158, 168
#define COL_CYAN    56, 142, 166
#define COL_AMBER  158, 120,  42
#define COL_GREEN   58, 152,  92
#define COL_MUTED   78,  94, 118

typedef struct {
	DISPENV disp_env;
	DRAWENV draw_env;
	uint32_t ot[OT_LEN];
	uint8_t buf[PRIM_BUF];
} Frame;

typedef struct {
	Frame f[2];
	int active;
	uint8_t *next;
	uint8_t *end;
} Render;

static Render R;
static uint8_t g_pad_buff[2][34];
static int g_art_pending;
static int g_just_played_tune;
static volatile uint32_t g_vbl_count = 0;

/* Hardware 60 Hz VSync ISR: ticks clock AND drives SPU music/SFX at exact 60 Hz! */
static void on_vbl_tick(void) {
	g_vbl_count++;
	sound_vbl_tick();
}

/* ---------- GPU primitive helpers (compact TILE = 16 B!) ---------- */

static void begin_frame(void) {
	Frame *f = &R.f[R.active];
	R.next = f->buf;
	R.end  = f->buf + PRIM_BUF - 32;
}

static void draw_rect(int x0, int y0, int x1, int y1,
                      uint8_t r, uint8_t g, uint8_t b, int otidx) {
	if (x1 <= x0 || y1 <= y0) return;
	if (R.next + sizeof(TILE) > R.end) return;
	TILE *p = (TILE *)R.next;
	setTile(p);
	setRGB0(p, r, g, b);
	setXY0(p, x0, y0);
	setWH(p, x1 - x0, y1 - y0);
	addPrim(&R.f[R.active].ot[otidx], p);
	R.next += sizeof(TILE);
}

/* Compact 2-TILE bordered box (32 B vs 88 B for POLY_F4 + 4xLINE_F2!) */
static void draw_box_bordered(int x0, int y0, int x1, int y1,
                              uint8_t fr, uint8_t fg, uint8_t fb,
                              uint8_t br, uint8_t bg, uint8_t bb, int otidx) {
	/* Note: OT draws later-added prims FIRST within same slot, so add inner AFTER outer */
	draw_rect(x0 + 1, y0 + 1, x1 - 1, y1 - 1, fr, fg, fb, otidx);
	draw_rect(x0, y0, x1, y1, br, bg, bb, otidx);
}

static void draw_grad_v(int x0, int y0, int x1, int y1,
                        uint8_t r0, uint8_t g0, uint8_t b0,
                        uint8_t r1, uint8_t g1, uint8_t b1, int otidx) {
	if (R.next + sizeof(POLY_G4) > R.end) return;
	POLY_G4 *p = (POLY_G4 *)R.next;
	setPolyG4(p);
	setRGB0(p, r0, g0, b0);
	setRGB1(p, r0, g0, b0);
	setRGB2(p, r1, g1, b1);
	setRGB3(p, r1, g1, b1);
	setXY4(p, x0, y0, x1, y0, x0, y1, x1, y1);
	addPrim(&R.f[R.active].ot[otidx], p);
	R.next += sizeof(POLY_G4);
}

static void draw_grad_h(int x0, int y0, int x1, int y1,
                        uint8_t r0, uint8_t g0, uint8_t b0,
                        uint8_t r1, uint8_t g1, uint8_t b1, int otidx) {
	if (R.next + sizeof(POLY_G4) > R.end) return;
	POLY_G4 *p = (POLY_G4 *)R.next;
	setPolyG4(p);
	setRGB0(p, r0, g0, b0);
	setRGB1(p, r1, g1, b1);
	setRGB2(p, r0, g0, b0);
	setRGB3(p, r1, g1, b1);
	setXY4(p, x0, y0, x1, y0, x0, y1, x1, y1);
	addPrim(&R.f[R.active].ot[otidx], p);
	R.next += sizeof(POLY_G4);
}

static void draw_line(int x0, int y0, int x1, int y1,
                      uint8_t r, uint8_t g, uint8_t b, int otidx) {
	if (R.next + sizeof(LINE_F2) > R.end) return;
	LINE_F2 *p = (LINE_F2 *)R.next;
	setLineF2(p);
	setRGB0(p, r, g, b);
	setXY2(p, x0, y0, x1, y1);
	addPrim(&R.f[R.active].ot[otidx], p);
	R.next += sizeof(LINE_F2);
}

static void draw_border(int x0, int y0, int x1, int y1,
                        uint8_t r, uint8_t g, uint8_t b, int otidx) {
	int z = (otidx > 0) ? (otidx - 1) : 0;
	draw_line(x0, y0, x1, y0, r, g, b, z);
	draw_line(x1, y0, x1, y1, r, g, b, z);
	draw_line(x1, y1, x0, y1, r, g, b, z);
	draw_line(x0, y1, x0, y0, r, g, b, z);
}

static void draw_text_col(int x, int y, uint8_t r, uint8_t g, uint8_t b,
                          const char *text) {
	R.next = ui_font_draw(&R.f[R.active].ot[OT_TEXT], R.next, R.end,
	                      x, y, r, g, b, text);
}

static void draw_btn_cross(int x, int y) {
	draw_line(x, y, x + 5, y + 5, 90, 165, 255, OT_ICONS);
	draw_line(x + 5, y, x, y + 5, 90, 165, 255, OT_ICONS);
}
static void draw_btn_square(int x, int y) {
	draw_border(x, y, x + 5, y + 5, 235, 115, 190, OT_ICONS);
}
static void draw_btn_tri(int x, int y) {
	draw_line(x + 3, y, x, y + 5, 70, 225, 145, OT_ICONS);
	draw_line(x + 3, y, x + 6, y + 5, 70, 225, 145, OT_ICONS);
	draw_line(x, y + 5, x + 6, y + 5, 70, 225, 145, OT_ICONS);
}
static void draw_btn_circle(int x, int y) {
	draw_line(x + 1, y, x + 4, y, 245, 95, 95, OT_ICONS);
	draw_line(x + 1, y + 5, x + 4, y + 5, 245, 95, 95, OT_ICONS);
	draw_line(x, y + 1, x, y + 4, 245, 95, 95, OT_ICONS);
	draw_line(x + 5, y + 1, x + 5, y + 4, 245, 95, 95, OT_ICONS);
}

/* 0=Cross(blue), 1=Square(pink), 2=Triangle(green), 3=Circle(red) */
static void draw_btn_icon(int kind, int x, int y) {
	if (kind == 0)      draw_btn_cross(x, y);
	else if (kind == 1) draw_btn_square(x, y);
	else if (kind == 2) draw_btn_tri(x, y);
	else                draw_btn_circle(x, y);
}

static int draw_btn_hint(int x, int y, int kind, const char *txt,
                         uint8_t r, uint8_t g, uint8_t b) {
	draw_btn_icon(kind, x, y);
	int tx = x + ((kind == 2) ? 9 : 8);
	draw_text_col(tx, y, r, g, b, txt);
	return tx + (int)strlen(txt) * UI_FONT_ADV_X + 6;
}

static void setup_gpu(void) {
	SetDispMask(1);
	for (int i = 0; i < 2; i++) {
		SetDefDrawEnv(&R.f[i].draw_env, 0, i * SCREEN_H, SCREEN_W, SCREEN_H);
		SetDefDispEnv(&R.f[i].disp_env, 0, i * SCREEN_H, SCREEN_W, SCREEN_H);
		R.f[i].draw_env.isbg = 1;
		R.f[i].draw_env.r0 = 8;
		R.f[i].draw_env.g0 = 14;
		R.f[i].draw_env.b0 = 26;
		ClearOTagR(R.f[i].ot, OT_LEN);
	}
	R.active = 0;
	begin_frame();
	PutDispEnv(&R.f[0].disp_env);
}

static int g_fade_in = 0; /* 14..0 smooth PS1 hardware subtractive fade-in */

static void present(void) {
	Frame *draw = &R.f[R.active];
	Frame *disp = &R.f[R.active ^ 1];
	R.next = ui_font_finish_ot(&draw->ot[OT_TEXT], R.next, R.end);
	if (g_fade_in > 0 && R.next + sizeof(TILE) + sizeof(DR_TPAGE) <= R.end) {
		int v = g_fade_in * 18;
		if (v > 255) v = 255;
		TILE *ft = (TILE *)R.next;
		setTile(ft);
		setSemiTrans(ft, 1);
		setRGB0(ft, (uint8_t)v, (uint8_t)v, (uint8_t)v);
		setXY0(ft, 0, 0);
		setWH(ft, SCREEN_W, SCREEN_H);
		addPrim(&draw->ot[0], ft);
		R.next += sizeof(TILE);
		DR_TPAGE *ftp = (DR_TPAGE *)R.next;
		setDrawTPage(ftp, 0, 0, getTPage(0, 2, 0, 0)); /* abr=2 subtractive fade */
		addPrim(&draw->ot[0], ftp);
		R.next += sizeof(DR_TPAGE);
		g_fade_in--;
	}
	DrawSync(0);
	VSync(0);
	PutDispEnv(&disp->disp_env);
	DrawOTagEnv(&draw->ot[OT_LEN - 1], &draw->draw_env);
	R.active ^= 1;
	begin_frame();
	ClearOTagR(disp->ot, OT_LEN);
	speech_poll();
}

static void art_from_tools(void) {
	DrawOp dops[DRAW_MAX_OPS];
	int n = tools_draw_count();
	for (int i = 0; i < n; i++) dops[i] = *tools_draw_op(i);
	art_set(dops, n);
}

static uint16_t g_btn, g_btn_prev;
static uint32_t g_tick;
static int      g_rep_dir;
static int      g_rep_cnt;
static int      g_is_selftest = 0;

static void pad_poll(void) {
	const PADTYPE *p = (const PADTYPE *)g_pad_buff[0];
	g_btn_prev = g_btn;
	g_btn = (p->stat == 0 && p->type != PAD_ID_NONE) ? p->btn : 0xffff;
}
static int pressed(uint16_t m) {
	return ((~g_btn) & m) && !((~g_btn_prev) & m);
}
static int held(uint16_t m) { return ((~g_btn) & m) != 0; }

static int dpad_trig(uint16_t m) {
	if (pressed(m)) { g_rep_dir = (int)m; g_rep_cnt = 0; return 1; }
	if (held(m) && g_rep_dir == (int)m) {
		g_rep_cnt++;
		if (g_rep_cnt >= 14 && ((g_rep_cnt - 14) % 4) == 0) return 1;
	}
	return 0;
}

/* ---------- Permanent CRT-Safe Art View + 2-Slot Art Replay ---------- */

static char g_art_save_msg[28];

static void art_view_ex(int is_mc) {
	int cnt = is_mc ? memcard_gallery_count() : art_slot_count();
	if (cnt <= 0) return;
	int idx = 0;
	DrawOp mc_ops[DRAW_MAX_OPS];
	char mc_ttl[36];
	int mc_nops = 0;
	if (is_mc) {
		mc_nops = memcard_gallery_get(idx, mc_ttl, sizeof(mc_ttl), mc_ops, DRAW_MAX_OPS);
		if (mc_nops <= 0) return;
	}
	uint32_t frames = 0;
	g_art_save_msg[0] = 0;
	infer_log_append(is_mc ? "MC_GALLERY_VIEW" : "ART_VIEW");
	pad_poll();
	for (;;) {
		Frame *f = &R.f[R.active];
		begin_frame();
		R.next = is_mc ? art_emit_ops(mc_ops, mc_nops, &f->ot[OT_BG], R.next)
		               : art_emit(&f->ot[OT_BG], R.next);
		draw_rect(SAFE_L, SAFE_T, SAFE_R, SAFE_T + 14, 10, 16, 30, OT_PANEL);
		draw_border(SAFE_L, SAFE_T, SAFE_R, SAFE_T + 14, 58, 108, 192, OT_PANEL);
		const char *cur_ttl = is_mc ? mc_ttl : art_title();
		int cur_slot = is_mc ? idx : art_active_slot();
		if (is_mc || cnt > 1) {
			char tag[12];
			snprintf(tag, sizeof(tag), "%s %d/%d", is_mc ? "MC" : "ART", cur_slot + 1, cnt);
			if (is_mc) draw_text_col(SAFE_L + 4, SAFE_T + 3, COL_GREEN, tag);
			else       draw_text_col(SAFE_L + 4, SAFE_T + 3, COL_CYAN,  tag);
		} else {
			draw_text_col(SAFE_L + 5, SAFE_T + 3, COL_CYAN, "ART");
		}
		int tx = SAFE_L + ((is_mc || cnt > 1) ? 52 : 30);
		if (!is_mc && g_art_save_msg[0]) {
			draw_text_col(tx, SAFE_T + 3, COL_GREEN, g_art_save_msg);
		} else if (cur_ttl[0]) {
			char tbuf[26];
			int maxc = is_mc ? 23 : ((cnt > 1) ? 21 : 25);
			strncpy(tbuf, cur_ttl, (size_t)maxc);
			tbuf[maxc] = 0;
			draw_text_col(tx, SAFE_T + 3, COL_WHITE, tbuf);
		}
		if (is_mc) {
			if (cnt > 1) {
				draw_text_col(SAFE_R - 86, SAFE_T + 3, COL_AMBER, "L1/R1");
				draw_btn_hint(SAFE_R - 48, SAFE_T + 3, 3, "Back", COL_AMBER);
			} else {
				draw_btn_hint(SAFE_R - 48, SAFE_T + 3, 3, "Back", COL_AMBER);
			}
		} else if (cnt > 1) {
			int hx = SAFE_R - 116;
			draw_text_col(hx, SAFE_T + 3, COL_AMBER, "L1/R1");
			hx = draw_btn_hint(hx + 36, SAFE_T + 3, 2, "MC", COL_AMBER);
			draw_btn_hint(hx, SAFE_T + 3, 3, "Back", COL_AMBER);
		} else {
			int hx = draw_btn_hint(SAFE_R - 98, SAFE_T + 3, 2, "SaveMC", COL_AMBER);
			draw_btn_hint(hx, SAFE_T + 3, 3, "Back", COL_AMBER);
		}
		present();
		frames++;
		pad_poll();
		if (cnt > 1) {
			if (is_mc) {
				int next_idx = idx;
				if (pressed(PAD_L1)) next_idx = (idx + cnt - 1) % cnt;
				else if (pressed(PAD_R1)) next_idx = (idx + 1) % cnt;
				if (next_idx != idx) {
					idx = next_idx;
					mc_nops = memcard_gallery_get(idx, mc_ttl, sizeof(mc_ttl), mc_ops, DRAW_MAX_OPS);
					sound_sfx(SFX_MOVE);
				}
			} else if (pressed(PAD_L1) || pressed(PAD_R1)) {
				art_select_slot(art_active_slot() ^ 1);
				g_art_save_msg[0] = 0;
				sound_sfx(SFX_MOVE);
			}
		}
		if (!is_mc && pressed(PAD_TRIANGLE)) {
			DrawOp ops[DRAW_MAX_OPS];
			int n = art_count();
			for (int i = 0; i < n && i < DRAW_MAX_OPS; i++) {
				const DrawOp *op = art_op(i);
				if (op) ops[i] = *op;
			}
			if (memcard_gallery_save(art_title(), ops, n) == 0) {
				snprintf(g_art_save_msg, sizeof(g_art_save_msg), "Added to MC Gallery!");
				sound_sfx(SFX_SAVE);
			}
		}
		if (pressed(PAD_START) || pressed(PAD_CIRCLE) || pressed(PAD_CROSS)) {
			sound_sfx(SFX_DEL);
			break;
		}
		if (!is_mc && g_is_selftest && frames > 75) break;
	}
	infer_log_append(is_mc ? "MC_GALLERY_END" : "ART_END");
}

static void art_view(void) { art_view_ex(0); }

static void u32_to_str(char *out, uint32_t v) __attribute__((unused));
static void u32_to_str(char *out, uint32_t v) {
	char b[12];
	int n = 0;
	if (!v) b[n++] = '0';
	while (v) { b[n++] = (char)('0' + (v % 10)); v /= 10; }
	int i = 0;
	while (n) out[i++] = b[--n];
	out[i] = 0;
}

/* ================= Persistent Scrolling Chat Log ================= */

#define CHAT_MAX_LINES 48
#define CHAT_LINE_COLS 46
#define CHAT_VIS_LINES 10

enum {
	CL_MUTED = 0,
	CL_USER  = 1,
	CL_AI    = 2,
	CL_TOOL  = 3
};

static char    g_lines[CHAT_MAX_LINES][CHAT_LINE_COLS + 1];
static uint8_t g_lkind[CHAT_MAX_LINES];
static int     g_nlines = 0;
static int     g_scroll = 0;
static int     g_ai_start_line = 0;

static void chat_push_line(uint8_t kind, const char *txt) {
	if (g_nlines >= CHAT_MAX_LINES) {
		memmove(g_lines[0], g_lines[1], (CHAT_MAX_LINES - 1) * sizeof(g_lines[0]));
		memmove(&g_lkind[0], &g_lkind[1], (CHAT_MAX_LINES - 1) * sizeof(g_lkind[0]));
		g_nlines = CHAT_MAX_LINES - 1;
		/* CRITICAL 2.5 FIX: shift g_ai_start_line too so streaming never duplicates! */
		if (g_ai_start_line > 0) g_ai_start_line--;
	}
	strncpy(g_lines[g_nlines], txt, CHAT_LINE_COLS);
	g_lines[g_nlines][CHAT_LINE_COLS] = 0;
	g_lkind[g_nlines] = kind;
	g_nlines++;
	int max_sc = (g_nlines > CHAT_VIS_LINES) ? (g_nlines - CHAT_VIS_LINES) : 0;
	g_scroll = max_sc;
}

static void chat_push_wrapped(uint8_t kind, const char *prefix, const char *text) {
	char line[CHAT_LINE_COLS + 2];
	int col = 0;
	int first = 1;
	int plen = prefix ? (int)strlen(prefix) : 0;

	if (plen > 0) {
		memcpy(line, prefix, (size_t)plen);
		col = plen;
	}
	const char *p = text;
	while (*p) {
		while (*p == ' ') p++;
		if (!*p) break;
		char w[36];
		int wl = 0;
		while (*p && *p != ' ' && wl < 35) w[wl++] = *p++;
		w[wl] = 0;
		int need = (col > (first ? plen : 2)) ? (wl + 1) : wl;
		if (col + need > CHAT_LINE_COLS) {
			line[col] = 0;
			chat_push_line(kind, line);
			first = 0;
			line[0] = ' '; line[1] = ' ';
			col = 2;
		}
		if (col > (first ? plen : 2) && col < CHAT_LINE_COLS) line[col++] = ' ';
		for (int i = 0; i < wl && col < CHAT_LINE_COLS; i++) line[col++] = w[i];
	}
	if (col > 0) {
		line[col] = 0;
		chat_push_line(kind, line);
	}
}

static void chat_update_streaming_ai(const char *ans) {
	if (g_ai_start_line < 0) g_ai_start_line = 0;
	if (g_ai_start_line > g_nlines) g_ai_start_line = g_nlines;
	g_nlines = g_ai_start_line;
	if (!ans || !ans[0]) {
		chat_push_line(CL_AI, "AI: ...");
		return;
	}
	chat_push_wrapped(CL_AI, "AI: ", ans);
}

/* ================= Controller & UI State ================= */

#define ST_INPUT 0
#define ST_GEN   1

static char     g_input[96];
static int      g_inlen;
static char     g_answer[560];
static int      g_answer_len;
static char     g_status_msg[44];
static int      g_prog_cur = 0;
static int      g_prog_tot = 1;
static char     g_speed_str[18];
static int      g_state = ST_INPUT;
static int      g_kb = 10;
static int      g_kb_page = 0;  /* 0 = lowercase+digits, 1 = UPPER+symbols */
static int      g_drawer_open = 0;
static int      g_drawer_sel  = 0;
static int      g_menu_screen = 0; /* 0=Root, 1=PromptCats, 2=PromptList, 3=Brains, 4=Settings */
static int      g_menu_cat    = 0;
static int      g_mc_slot_prompt = 0; /* 1 = asking Slot 1 vs Slot 2 on first save */

/* Seamless AUTO routing + Show Brain Badge toggle */
static int      g_auto_route     = 1;
static int      g_show_badge     = 1;
static int      g_prev_route_cls = -1;
static int      g_last_pred_cls  = 0;

/* Rolling Multi-Turn KV Cache state (persists across turns until ctx budget) */
static uint32_t  g_kv_pos = 0;
static TurnState g_turn_state;

/* Live 2-word predictive autocomplete from BPE pieces (L1 / R1) */
#define N_SUGG 2
static int g_sugg_ids[N_SUGG];
static int g_sugg_cnt = 0;

/* 2-Page Keyboard (4x10 = 40 keys): act 0=char, 1=DEL, 2=GO, 4=Toggle SYM page */
#define KB_N 40
typedef struct { const char *lab; char ch; uint8_t act; } KKey;

static const KKey KB_PAGES[2][KB_N] = {
	{ /* Page 0: digits + lowercase QWERTY */
		{"1",'1',0},{"2",'2',0},{"3",'3',0},{"4",'4',0},{"5",'5',0},
		{"6",'6',0},{"7",'7',0},{"8",'8',0},{"9",'9',0},{"0",'0',0},
		{"q",'q',0},{"w",'w',0},{"e",'e',0},{"r",'r',0},{"t",'t',0},
		{"y",'y',0},{"u",'u',0},{"i",'i',0},{"o",'o',0},{"p",'p',0},
		{"a",'a',0},{"s",'s',0},{"d",'d',0},{"f",'f',0},{"g",'g',0},
		{"h",'h',0},{"j",'j',0},{"k",'k',0},{"l",'l',0},{"?",'?',0},
		{"z",'z',0},{"x",'x',0},{"c",'c',0},{"v",'v',0},{"b",'b',0},
		{"n",'n',0},{"m",'m',0},{"SYM",0,4},{"DEL",0,1},{"GO",0,2},
	},
	{ /* Page 1: symbols + UPPERCASE QWERTY */
		{"!",'!',0},{".",'.',0},{",",',',0},{"'",'\'',0},{"+",'+',0},
		{"-",'-',0},{"*",'*',0},{"/",'/',0},{"(",'(',0},{")",')',0},
		{"Q",'Q',0},{"W",'W',0},{"E",'E',0},{"R",'R',0},{"T",'T',0},
		{"Y",'Y',0},{"U",'U',0},{"I",'I',0},{"O",'O',0},{"P",'P',0},
		{"A",'A',0},{"S",'S',0},{"D",'D',0},{"F",'F',0},{"G",'G',0},
		{"H",'H',0},{"J",'J',0},{"K",'K',0},{"L",'L',0},{"=",'=',0},
		{"Z",'Z',0},{"X",'X',0},{"C",'C',0},{"V",'V',0},{"B",'B',0},
		{"N",'N',0},{"M",'M',0},{"abc",0,4},{"DEL",0,1},{"GO",0,2},
	},
};

/* Categorized Nested Menu definitions */
enum {
	MENU_ROOT        = 0,
	MENU_PROMPT_CATS = 1,
	MENU_PROMPT_LIST = 2,
	MENU_BRAINS      = 3,
	MENU_SETTINGS    = 4,
	MENU_JUKEBOX     = 5
};

static char g_last_tune_title[24] = "";

#define N_PROMPT_CATS     4
#define N_PROMPTS_PER_CAT 6

typedef struct {
	const char *cat_name;
	const char *short_hdr;
	const char *guide[3];
	const char *prompts[N_PROMPTS_PER_CAT];
	const char *hints[N_PROMPTS_PER_CAT];
} PromptCategory;

static const PromptCategory PROMPT_CATS[N_PROMPT_CATS] = {
	{
		"Art: Library, Freehand & Dream >",
		"Art Prompts",
		{
			"Library:  \"draw X\" (30,000+ shapes on CD)",
			"Freehand: \"neural draw X\" / \"draw X yourself\"",
			"Dream:    \"dream\" (AI paints & names it!)"
		},
		{
			"draw a dragon at sunset",
			"draw a cozy cottage on a sunny day",
			"neural draw a robot in space",
			"draw a cat yourself",
			"draw a castle at sunset from scratch",
			"dream art"
		},
		{
			"Art Library on CD (auto-tries AI on a miss!)",
			"Art Library on CD + sunny meadow backdrop",
			"AI Freehand: draws itself (zero CD files!)",
			"AI Freehand: \"yourself\" skips the library",
			"AI Freehand: \"from scratch\" skips library",
			"Dream Art: AI paints freely & names its art!"
		}
	},
	{
		"Sound: Library & AI Composer >",
		"Sound Prompts",
		{
			"Library:  \"play X music\" (21,000+ CD tunes)",
			"Composer: \"compose X\" / \"jam X\" (AI writes!)",
			"Jukebox:  Save up to 6 favorite tunes on MC!"
		},
		{
			"play boss battle music",
			"play a cheerful melody",
			"play a chill lofi beat",
			"compose spooky music",
			"compose a victory fanfare",
			"jam a sci-fi synth loop"
		},
		{
			"Music Library on CD + AI-invented song title",
			"Music Library on CD + AI-invented song title",
			"Music Library on CD + AI-invented song title",
			"AI Composer: writes brand-new notes live!",
			"AI Composer: writes a live victory fanfare!",
			"AI Jam: creates a live 16-note synth loop!"
		}
	},
	{
		"Wiki, Science & Exact Math >",
		"Wiki, Sci & Math",
		{
			"Wiki/Sci:   2.38M Wiki + 547 Science Guides",
			"Exact Math: Algebra (SOLVE), %, PEMDAS, Word",
			"Auto-routed across E00, E04 MATH & E05 SCI!"
		},
		{
			"solve 3x + 7 = 22",
			"what is 15% of 240?",
			"how do solar panels work?",
			"why is ocean water salty?",
			"who is stephen hawking?",
			"what is formula 1?"
		},
		{
			"E04 MATH: Step-by-step exact linear algebra",
			"E04 MATH: Exact percentages, discounts & PEMDAS",
			"E05 SCIENCE: Everyday science & tech guide",
			"E05 SCIENCE: Everyday nature & physics guide",
			"E00 + FACTBK.BIN: 2.38M Offline Wiki lookup",
			"E00 + FACTBK.BIN: 2.38M Offline Wiki lookup"
		}
	},
	{
		"General Chat, Memory & Web >",
		"Chat & Memory",
		{
			"E00 Brain:  Chat, naming, banter & quick math",
			"MC Memory:  \"my name is...\" / \"remember...\"",
			"Opt-In Web: Enable SIO1 Search in Settings!"
		},
		{
			"hello! nice to meet you",
			"suggest a fun name for my pet",
			"tell me a random fun joke",
			"what is 14 * 17?",
			"web what is the weather in tokyo?",
			"what did i ask you to remember?"
		},
		{
			"E00 GENERAL: Friendly PlayStation 1 chat",
			"E00 GENERAL: Creative pet/character naming",
			"E00 GENERAL: Playful retro jokes & banter",
			"E00 + CALC: Instant exact arithmetic (0 swap)",
			"Opt-In SIO1 Web: Live factual snippet (when ON)",
			"Memory Card: Persistent 8 KiB user recall"
		}
	}
};

static int menu_item_count(void) {
	if (g_menu_screen == MENU_ROOT)        return 8;
	if (g_menu_screen == MENU_PROMPT_CATS) return N_PROMPT_CATS;
	if (g_menu_screen == MENU_PROMPT_LIST) return N_PROMPTS_PER_CAT;
	if (g_menu_screen == MENU_BRAINS)      return 2 + expert_count();
	if (g_menu_screen == MENU_SETTINGS)    return 9;
	if (g_menu_screen == MENU_JUKEBOX)     return 1 + memcard_jukebox_count();
	return 6;
}

static void update_suggestions(void) {
	g_sugg_cnt = 0;
	if (g_inlen == 0) return;
	int ws = g_inlen;
	while (ws > 0 && g_input[ws - 1] != ' ') ws--;
	int plen = g_inlen - ws;
	if (plen < 1 || plen > 16) return;
	const char *pref = g_input + ws;
	for (int i = 100; i < BPE_VOCAB_SIZE && g_sugg_cnt < N_SUGG; i++) {
		const char *p = bpe_piece((uint32_t)i);
		if (p[0] != ' ') continue;
		const char *w = p + 1;
		if (w[0] != pref[0]) continue;
		int wl = (int)strlen(w);
		if (wl > plen && strncmp(w, pref, (size_t)plen) == 0) {
			g_sugg_ids[g_sugg_cnt++] = i;
		}
	}
}

static void apply_suggestion(int slot) {
	if (slot < 0 || slot >= g_sugg_cnt) return;
	const char *w = bpe_piece((uint32_t)g_sugg_ids[slot]) + 1;
	int ws = g_inlen;
	while (ws > 0 && g_input[ws - 1] != ' ') ws--;
	int wl = (int)strlen(w);
	if (ws + wl + 2 >= (int)sizeof(g_input)) return;
	memcpy(g_input + ws, w, (size_t)wl);
	g_inlen = ws + wl;
	g_input[g_inlen++] = ' ';
	g_input[g_inlen] = 0;
	sound_sfx(SFX_TYPE);
	update_suggestions();
}

/* ---------- 60 FPS Animated Breathing Background & CRT-Safe Drawing ---------- */

/* Smooth integer triangle wave 0..amp..0 with period 256 frames */
static int tri_wave(uint32_t t, int amp) {
	int p = (int)(t & 255u);
	int v = (p < 128) ? p : (255 - p);
	return (v * amp) >> 7;
}

static void draw_text_centered(int y, uint8_t r, uint8_t g, uint8_t b, const char *text) {
	int w = (int)strlen(text) * UI_FONT_ADV_X;
	int x = (SCREEN_W - w) / 2;
	if (x < SAFE_L) x = SAFE_L;
	draw_text_col(x, y, r, g, b, text);
}

static void draw_animated_chat_bg(void) {
	/* Smooth 60 FPS color-cycling aurora gradient behind the chat UI (navy -> indigo -> teal) */
	int w1 = tri_wave(g_tick, 44);
	int w2 = tri_wave(g_tick + 85, 42);
	int w3 = tri_wave(g_tick + 170, 38);
	draw_grad_v(0, 0, SCREEN_W, SCREEN_H,
	            (uint8_t)(10 + (w2 >> 1)), (uint8_t)(14 + (w3 >> 1)), (uint8_t)(42 + w1),
	            (uint8_t)(22 + (w3 >> 1)), (uint8_t)(16 + (w1 >> 1)), (uint8_t)(62 + w2),
	            OT_BG);

	/* Subtle drifting twinkling micro-stars in the outer margins (behind panels!) */
	for (int i = 0; i < 14; i++) {
		int px = (int)(((uint32_t)(i * 71 + 7) + (g_tick >> 2)) % 320u);
		int py = (int)(((uint32_t)(i * 43 + 5) + (g_tick >> 3)) % 240u);
		if (px < SAFE_L || px > SAFE_R - 2 || py < SAFE_T || py > SAFE_B - 2) {
			uint8_t br = (uint8_t)(100 + tri_wave(g_tick * 3u + (uint32_t)(i * 37), 120));
			draw_rect(px, py, px + 2, py + 2, br, (uint8_t)(br + 24), 255, OT_FX);
		}
	}
}

/* Compact 9x7 pixel Internet/Globe status icon in header (zero VRAM, 100% GPU primitives).
 * OFF = muted grey globe | READY = bright green globe+arc | SEARCH = cyan | NO HW = amber/red slash */
static void draw_net_icon(int x, int y, int st) {
	uint8_t r = 74, g = 86, b = 110; /* OFF */
	if (st == NET_STATUS_READY)       { r = 72;  g = 232; b = 132; }
	else if (st == NET_STATUS_SEARCH) { r = 78;  g = 216; b = 250; }
	else if (st == NET_STATUS_OFFLINE){ r = 238; g = 112; b = 78;  }
	/* Globe ring + equator + meridian */
	draw_border(x, y, x + 6, y + 6, r, g, b, OT_TEXT);
	draw_line(x + 1, y + 3, x + 5, y + 3, r, g, b, OT_TEXT);
	draw_line(x + 3, y + 1, x + 3, y + 5, r, g, b, OT_TEXT);
	if (st == NET_STATUS_READY || st == NET_STATUS_SEARCH) {
		/* Active signal arc dots to the right of globe */
		draw_rect(x + 8, y + 2, x + 9, y + 4, r, g, b, OT_TEXT);
		if (st == NET_STATUS_READY || (g_tick & 8))
			draw_rect(x + 10, y + 1, x + 11, y + 5, r, g, b, OT_TEXT);
	} else if (st == NET_STATUS_OFFLINE) {
		/* Diagonal slash = ON but no working SIO1/Web bridge detected */
		draw_line(x, y + 6, x + 6, y, 250, 76, 68, OT_TEXT);
	}
}

static void draw_header(void) {
	int g1 = tri_wave(g_tick, 22);
	int g2 = tri_wave(g_tick + 96, 26);
	draw_grad_h(SAFE_L, SAFE_T, SAFE_R, SAFE_T + 13,
	            (uint8_t)(20 + (g2 >> 1)), (uint8_t)(46 + (g1 >> 1)), (uint8_t)(116 + g1),
	            (uint8_t)(14 + (g1 >> 2)), (uint8_t)(26 + (g2 >> 2)), (uint8_t)(66 + (g2 >> 1)), OT_PANEL);
	draw_border(SAFE_L, SAFE_T, SAFE_R, SAFE_T + 13,
	            (uint8_t)(64 + g2), (uint8_t)(118 + g1), 232, OT_PANEL);
	draw_text_col(SAFE_L + 5, SAFE_T + 3, COL_BRIGHT, "PSXGPT 4.1");

	int badge_x = SAFE_L + 69;
	if (g_show_badge || !g_auto_route) {
		const ExpertDirEntry *ex = expert_find_by_id(expert_active_id());
		char tag7[8], tag9[10], badge[20];
		const char *src = ex ? ex->tag : "BOOT";
		strncpy(tag7, src, 7); tag7[7] = 0;
		strncpy(tag9, src, 9); tag9[9] = 0;
		if (g_auto_route) {
			snprintf(badge, sizeof(badge), "[A:%s]", tag7);
			draw_text_col(badge_x, SAFE_T + 3, COL_CYAN, badge);
		} else {
			snprintf(badge, sizeof(badge), "[%s]", tag9);
			draw_text_col(badge_x, SAFE_T + 3, COL_AMBER, badge);
		}
		badge_x += (int)strlen(badge) * UI_FONT_ADV_X + 4;
	}

	if (memcard_is_loaded()) {
		char mcb[6];
		snprintf(mcb, sizeof(mcb), "MC%d", memcard_get_slot() + 1);
		draw_text_col(badge_x, SAFE_T + 3, COL_GREEN, mcb);
		badge_x += 22;
	} else if (memcard_has_save()) {
		draw_text_col(badge_x, SAFE_T + 3, COL_MUTED, "MC");
		badge_x += 16;
	}

	int voice_live = (g_state != ST_GEN && speech_is_speaking());
	int music_live = (g_state != ST_GEN && !voice_live && sound_is_playing());
	const char *st = (g_state == ST_GEN)
	    ? (g_status_msg[0] ? g_status_msg : "THINKING...")
	    : (music_live ? "PLAYING (Tri:Save)"
	    : (voice_live ? "SPEAKING (O:Stop)"
	    : (g_drawer_open ? "MENU"
	    : (g_just_played_tune && g_inlen == 0 ? "TUNE (Tri:Save)"
	    : (g_speed_str[0] ? g_speed_str : "READY")))));
	char st_fit[24];
	int max_chars = (136 - 8) / UI_FONT_ADV_X; /* 21 chars max inside 136px pill */
	if (max_chars > (int)sizeof(st_fit) - 1) max_chars = (int)sizeof(st_fit) - 1;
	int slen = (int)strlen(st);
	if (slen > max_chars) {
		memcpy(st_fit, st, (size_t)(max_chars - 2));
		st_fit[max_chars - 2] = '.';
		st_fit[max_chars - 1] = '.';
		st_fit[max_chars]     = 0;
	} else {
		memcpy(st_fit, st, (size_t)slen + 1);
	}
	int sw = (int)strlen(st_fit) * UI_FONT_ADV_X + 8;
	if (sw > 136) sw = 136;
	int px = SAFE_R - sw - 2;

	/* Place Globe + status cleanly AFTER brain badge & MC tag, yielding to wide status pill! */
	{
		int nst = net_search_status();
		int gx = badge_x + 2;
		if (gx + 9 < px) {
			draw_net_icon(gx, SAFE_T + 3, nst);
			const char *nlbl = (nst == NET_STATUS_READY) ? "NET"
			                 : (nst == NET_STATUS_SEARCH) ? "WEB"
			                 : (nst == NET_STATUS_OFFLINE) ? "NOHW" : NULL;
			if (nlbl && gx + 10 + (int)strlen(nlbl) * UI_FONT_ADV_X + 3 < px) {
				if (nst == NET_STATUS_READY)
					draw_text_col(gx + 10, SAFE_T + 3, COL_GREEN, nlbl);
				else if (nst == NET_STATUS_SEARCH)
					draw_text_col(gx + 10, SAFE_T + 3, COL_CYAN,  nlbl);
				else
					draw_text_col(gx + 10, SAFE_T + 3, COL_AMBER, nlbl);
			}
		}
	}
	if (g_state == ST_GEN || music_live || voice_live) {
		int p = tri_wave(g_tick * 4u, 28);
		if (music_live) {
			draw_rect(px, SAFE_T + 2, SAFE_R - 2, SAFE_T + 11,
			          22, (uint8_t)(82 + p), (uint8_t)(52 + (p >> 1)), OT_KEYS);
		} else if (voice_live) {
			draw_rect(px, SAFE_T + 2, SAFE_R - 2, SAFE_T + 11,
			          18, (uint8_t)(62 + (p >> 1)), (uint8_t)(104 + p), OT_KEYS);
		} else {
			draw_rect(px, SAFE_T + 2, SAFE_R - 2, SAFE_T + 11,
			          (uint8_t)(108 + p), (uint8_t)(68 + (p >> 1)), 16, OT_KEYS);
		}
	} else {
		draw_rect(px, SAFE_T + 2, SAFE_R - 2, SAFE_T + 11, 22, 46, 94, OT_KEYS);
	}
	draw_text_col(px + 4, SAFE_T + 3,
	              (g_state == ST_GEN) ? 164 : (music_live ? 92 : (voice_live ? 120 : 136)),
	              (g_state == ST_GEN) ? 136 : (music_live ? 168 : (voice_live ? 172 : 150)),
	              (g_state == ST_GEN) ?  52 : (music_live ? 112 : (voice_live ? 178 : 168)), st_fit);
}

static void draw_chat_log(void) {
	const int top = 30, bot = 123;
	/* Animated dark aurora gradient inside the chat panel + shifting luminous border */
	int b1 = tri_wave(g_tick, 56);
	int b2 = tri_wave(g_tick + 95, 64);
	int b3 = tri_wave(g_tick + 185, 52);
	draw_grad_v(SAFE_L + 1, top + 1, SAFE_R - 1, bot - 1,
	            (uint8_t)(8 + (b2 >> 3)),  (uint8_t)(14 + (b3 >> 3)), (uint8_t)(28 + (b1 >> 2)),
	            (uint8_t)(14 + (b3 >> 3)), (uint8_t)(18 + (b1 >> 3)), (uint8_t)(42 + (b2 >> 2)),
	            OT_PANEL);
	draw_border(SAFE_L, top, SAFE_R, bot,
	            (uint8_t)(48 + b2), (uint8_t)(88 + b1), (uint8_t)(164 + b3), OT_PANEL);

	int max_sc = (g_nlines > CHAT_VIS_LINES) ? (g_nlines - CHAT_VIS_LINES) : 0;
	if (g_scroll > max_sc) g_scroll = max_sc;
	if (g_scroll < 0) g_scroll = 0;

	int cy = top + 3;
	for (int i = 0; i < CHAT_VIS_LINES; i++) {
		int idx = g_scroll + i;
		if (idx >= g_nlines) break;
		uint8_t k = g_lkind[idx];
		if (k == CL_USER)
			draw_text_col(SAFE_L + 5, cy, COL_CYAN, g_lines[idx]);
		else if (k == CL_AI)
			draw_text_col(SAFE_L + 5, cy, COL_BRIGHT, g_lines[idx]);
		else if (k == CL_TOOL)
			draw_text_col(SAFE_L + 5, cy, COL_AMBER, g_lines[idx]);
		else
			draw_text_col(SAFE_L + 5, cy, COL_MUTED, g_lines[idx]);
		cy += UI_FONT_ADV_Y;
	}

	if (g_nlines > CHAT_VIS_LINES) {
		int track_h = bot - top - 6;
		int thumb_h = (track_h * CHAT_VIS_LINES) / g_nlines;
		if (thumb_h < 10) thumb_h = 10;
		int thumb_y = top + 3 + ((track_h - thumb_h) * g_scroll) / max_sc;
		draw_rect(SAFE_R - 4, top + 3, SAFE_R - 2, bot - 3, 24, 36, 62, OT_KEYS);
		draw_rect(SAFE_R - 4, thumb_y, SAFE_R - 2, thumb_y + thumb_h, 78, 146, 236, OT_KEYS);
	}
}

static void kb_draw(void) {
	/* 4 rows x 10 cols using compact 2-TILE keys (32 B/key -> zero PRIM_BUF overflow!) */
	const KKey *keys = KB_PAGES[g_kb_page];
	for (int i = 0; i < KB_N; i++) {
		int col = i % 10, row = i / 10;
		int x = 15 + col * 29;
		int y = 155 + row * 14;
		int sel = (i == g_kb && g_state == ST_INPUT);
		if (sel) {
			draw_grad_v(x, y, x + 27, y + 12, 62, 132, 238, 36, 86, 176, OT_KEYS);
			draw_border(x, y, x + 27, y + 12, 165, 212, 255, OT_KEYS);
		} else if (keys[i].act == 2) {
			draw_box_bordered(x, y, x + 27, y + 12, 26, 94, 56, 54, 162, 98, OT_KEYS);
		} else if (keys[i].act == 1 || keys[i].act == 4) {
			draw_box_bordered(x, y, x + 27, y + 12, 60, 44, 24, 110, 82, 44, OT_KEYS);
		} else {
			draw_box_bordered(x, y, x + 27, y + 12, 20, 28, 48, 36, 50, 82, OT_KEYS);
		}
		int lw = (int)strlen(keys[i].lab) * UI_FONT_ADV_X;
		draw_text_col(x + (27 - lw) / 2 + 1, y + 3,
		              sel ? 165 : 130, sel ? 168 : 136, sel ? 175 : 148,
		              keys[i].lab);
	}
}

static void menu_label(int idx, char *buf, int bsz) {
	if (g_menu_screen == MENU_ROOT) {
		if (idx == 0) {
			snprintf(buf, (size_t)bsz, "Prompt Library > (Art/Sound/Wiki/Chat)");
		} else if (idx == 1) {
			const ExpertDirEntry *ex = expert_find_by_id(expert_active_id());
			snprintf(buf, (size_t)bsz, "Brains & Routing > [%s:%s]",
			         g_auto_route ? "AUTO" : "LOCK", ex ? ex->tag : "?");
		} else if (idx == 2) {
			snprintf(buf, (size_t)bsz, "Dream Art! (Procedural + Title)");
		} else if (idx == 3) {
			int nmc = memcard_gallery_count();
			if (nmc > 0) snprintf(buf, (size_t)bsz, "Saved Art Gallery (%d/%d)", nmc, MC_MAX_GALLERY);
			else if (art_slot_count() > 0) snprintf(buf, (size_t)bsz, "Recent Art (%d)", art_slot_count());
			else snprintf(buf, (size_t)bsz, "Saved Art Gallery (empty)");
		} else if (idx == 4) {
			int nj = memcard_jukebox_count();
			if (nj > 0) snprintf(buf, (size_t)bsz, "Saved Music Jukebox > (%d/%d)", nj, MC_MAX_JUKEBOX);
			else        snprintf(buf, (size_t)bsz, "Saved Music Jukebox > (empty)");
		} else if (idx == 5) {
			snprintf(buf, (size_t)bsz, "Settings > (MC / Audio / Context)");
		} else if (idx == 6) {
			snprintf(buf, (size_t)bsz, "New Chat / Reset Context");
		} else {
			snprintf(buf, (size_t)bsz, "Return to Start Screen");
		}
	} else if (g_menu_screen == MENU_PROMPT_CATS) {
		snprintf(buf, (size_t)bsz, "%s", PROMPT_CATS[idx % N_PROMPT_CATS].cat_name);
	} else if (g_menu_screen == MENU_PROMPT_LIST) {
		snprintf(buf, (size_t)bsz, "%s",
		         PROMPT_CATS[g_menu_cat % N_PROMPT_CATS].prompts[idx % N_PROMPTS_PER_CAT]);
	} else if (g_menu_screen == MENU_BRAINS) {
		if (idx == 0) {
			snprintf(buf, (size_t)bsz, "[Mode: %s]",
			         g_auto_route ? "AUTO (R0 Router)" : "MANUAL LOCK");
		} else if (idx == 1) {
			snprintf(buf, (size_t)bsz, "[Show Brain Badge: %s]",
			         g_show_badge ? "ON" : "OFF");
		} else {
			int ei = idx - 2;
			const ExpertDirEntry *e = expert_info(ei);
			if (e) {
				int act = ((int)e->id == expert_active_id());
				snprintf(buf, (size_t)bsz, "%cE%02u %-9s (%s)",
				         act ? '*' : ' ', (unsigned)e->id, e->tag,
				         (e->flags & EXPERT_FLAG_MANUAL_ONLY) ? "Manual" : "Auto/L2");
			} else {
				snprintf(buf, (size_t)bsz, "(Unknown Brain)");
			}
		}
	} else if (g_menu_screen == MENU_SETTINGS) {
		if (idx == 0) {
			snprintf(buf, (size_t)bsz, "[Save to Memory Card (Slot %d)]",
			         memcard_get_slot() + 1);
		} else if (idx == 1) {
			snprintf(buf, (size_t)bsz, "[MC Target: Slot %d (%s)]",
			         memcard_get_slot() + 1, memcard_get_slot() ? "bu10" : "bu00");
		} else if (idx == 2) {
			snprintf(buf, (size_t)bsz, "[Auto-Load MC on Boot: %s]",
			         memcard_get_autoload() ? "ON" : "OFF");
		} else if (idx == 3) {
			snprintf(buf, (size_t)bsz, "[Ambient BGM: %s]",
			         sound_is_bgm_on() ? "ON" : "OFF");
		} else if (idx == 4) {
			snprintf(buf, (size_t)bsz, "[SFX & Music: %s]",
			         sound_is_sfx_on() ? "ON" : "OFF");
		} else if (idx == 5) {
			snprintf(buf, (size_t)bsz, "[AI Voice: %s]",
			         speech_is_loaded() ? speech_mode_name(speech_get_mode()) : "No VOICE.BIN");
		} else if (idx == 6) {
			int nst = net_search_status();
			const char *ns = (nst == NET_STATUS_READY)   ? "ON (Connected)"
			               : (nst == NET_STATUS_OFFLINE) ? "ON (No Bridge)"
			               : "OFF";
			snprintf(buf, (size_t)bsz, "[Online Search: %s]", ns);
		} else if (idx == 7) {
			snprintf(buf, (size_t)bsz, "[New Chat / Reset Context]");
		} else {
			snprintf(buf, (size_t)bsz, "[About PSXGPT 4.1 Hardware]");
		}
	} else if (g_menu_screen == MENU_JUKEBOX) {
		if (idx == 0) {
			int dummy_sty = -1;
			if (sound_get_last_tune(&dummy_sty, NULL, NULL, 0) > 0) {
				const char *tt = g_last_tune_title[0] ? g_last_tune_title : "Last SPU Tune";
				snprintf(buf, (size_t)bsz, "[Last] %s", tt);
			} else {
				snprintf(buf, (size_t)bsz, "(No tune played yet)");
			}
		} else {
			char tt[24];
			int sty = -1;
			if (memcard_jukebox_get(idx - 1, tt, sizeof(tt), &sty, NULL, NULL, 0) > 0) {
				snprintf(buf, (size_t)bsz, "%d. %-21s [%s]", idx, tt,
				         sty >= 0 ? sound_style_name(sty) : "spu");
			} else {
				snprintf(buf, (size_t)bsz, "%d. (Empty)", idx);
			}
		}
	}
}

static void drawer_draw(void) {
	draw_box_bordered(SAFE_L, 126, SAFE_R, 211, 14, 22, 42, 68, 126, 216, OT_PANEL);
	if (g_mc_slot_prompt) {
		draw_text_col(SAFE_L + 8, 134, COL_AMBER, "First Memory Card Save");
		draw_text_col(SAFE_L + 8, 148, COL_BRIGHT, "Choose which Sony Memory Card Slot:");
		draw_btn_hint(SAFE_L + 14, 166, 0, "Save to Slot 1 (bu00:)", COL_CYAN);
		draw_btn_hint(SAFE_L + 14, 178, 3, "Save to Slot 2 (bu10:)", COL_GREEN);
		draw_btn_hint(SAFE_L + 14, 194, 2, "/ SELECT: Cancel", COL_MUTED);
		return;
	}
	int hx = SAFE_L + 5;
	if (g_menu_screen == MENU_ROOT) {
		draw_text_col(hx, 129, COL_AMBER, "Menu");
		hx = draw_btn_hint(hx + 34, 129, 0, "Open", COL_AMBER);
		draw_btn_hint(hx, 129, 3, "/SEL Close", COL_AMBER);
	} else if (g_menu_screen == MENU_PROMPT_CATS) {
		draw_text_col(hx, 129, COL_AMBER, "Prompt Library");
		hx = draw_btn_hint(hx + 94, 129, 0, "Open", COL_AMBER);
		draw_btn_hint(hx, 129, 3, "Back", COL_AMBER);
	} else if (g_menu_screen == MENU_PROMPT_LIST) {
		const char *sh = PROMPT_CATS[g_menu_cat % N_PROMPT_CATS].short_hdr;
		draw_text_col(hx, 129, COL_AMBER, sh);
		hx = draw_btn_hint(hx + (int)strlen(sh) * UI_FONT_ADV_X + 10, 129, 0, "Ask", COL_AMBER);
		draw_btn_hint(hx, 129, 3, "Back", COL_AMBER);
	} else if (g_menu_screen == MENU_BRAINS) {
		draw_text_col(hx, 129, COL_AMBER, "Brains & Routing");
		hx = draw_btn_hint(hx + 106, 129, 0, "Select", COL_AMBER);
		draw_btn_hint(hx, 129, 3, "Back", COL_AMBER);
	} else if (g_menu_screen == MENU_JUKEBOX) {
		draw_text_col(hx, 129, COL_AMBER, "Jukebox");
		hx = draw_btn_hint(hx + 50, 129, 0, "Play", COL_AMBER);
		hx = draw_btn_hint(hx, 129, 1, "Save", COL_AMBER);
		hx = draw_btn_hint(hx, 129, 2, "Del", COL_AMBER);
		draw_btn_hint(hx, 129, 3, "Back", COL_AMBER);
	} else {
		draw_text_col(hx, 129, COL_AMBER, "Settings");
		hx = draw_btn_hint(hx + 58, 129, 0, "Toggle", COL_AMBER);
		draw_btn_hint(hx, 129, 3, "Back", COL_AMBER);
	}

	int total = menu_item_count();
	int vis = 8;
	int top = g_drawer_sel - vis + 1;
	if (top < 0) top = 0;
	for (int v = 0; v < vis && (top + v) < total; v++) {
		int i = top + v;
		int y = 139 + v * 9;
		char lbl[44];
		menu_label(i, lbl, sizeof(lbl));
		if (i == g_drawer_sel) {
			draw_rect(SAFE_L + 3, y - 1, SAFE_R - 3, y + 7, 42, 92, 178, OT_KEYS);
			draw_text_col(SAFE_L + 6, y, COL_BRIGHT, ">");
			draw_text_col(SAFE_L + 15, y, COL_BRIGHT, lbl);
		} else {
			if (g_menu_screen == MENU_PROMPT_LIST)
				draw_text_col(SAFE_L + 15, y, COL_WHITE, lbl);
			else
				draw_text_col(SAFE_L + 15, y, COL_CYAN, lbl);
		}
	}
	if (g_menu_screen == MENU_PROMPT_CATS) {
		const PromptCategory *pc = &PROMPT_CATS[g_drawer_sel % N_PROMPT_CATS];
		draw_line(SAFE_L + 5, 177, SAFE_R - 5, 177, 42, 68, 120, OT_KEYS);
		draw_text_col(SAFE_L + 6, 180, COL_GREEN, pc->guide[0]);
		draw_text_col(SAFE_L + 6, 189, COL_WHITE, pc->guide[1]);
		draw_text_col(SAFE_L + 6, 198, COL_MUTED, pc->guide[2]);
	} else if (g_menu_screen == MENU_PROMPT_LIST) {
		const PromptCategory *pc = &PROMPT_CATS[g_menu_cat % N_PROMPT_CATS];
		draw_line(SAFE_L + 5, 195, SAFE_R - 5, 195, 42, 68, 120, OT_KEYS);
		draw_text_col(SAFE_L + 6, 199, COL_GREEN, pc->hints[g_drawer_sel % N_PROMPTS_PER_CAT]);
	}
}

static void draw_legend(void) {
	draw_box_bordered(SAFE_L, 214, SAFE_R, SAFE_B, 10, 16, 30, 36, 56, 94, OT_PANEL);
	if (g_state == ST_INPUT) {
		draw_btn_cross(SAFE_L + 4, 217);   draw_text_col(SAFE_L + 12, 217, COL_MUTED, "Key");
		draw_btn_square(SAFE_L + 36, 217); draw_text_col(SAFE_L + 44, 217, COL_MUTED, "Spc");
		if (g_inlen == 0 && (sound_is_playing() || g_just_played_tune)) {
			draw_btn_tri(SAFE_L + 68, 217); draw_text_col(SAFE_L + 77, 217, COL_GREEN, "MC!");
		} else {
			draw_btn_tri(SAFE_L + 68, 217); draw_text_col(SAFE_L + 77, 217, COL_MUTED, "Del");
		}
		if (speech_is_speaking()) {
			draw_btn_circle(SAFE_L + 101, 217); draw_text_col(SAFE_L + 109, 217, COL_AMBER, "Stop");
		} else {
			draw_btn_circle(SAFE_L + 101, 217); draw_text_col(SAFE_L + 109, 217, COL_MUTED, "Clr");
		}
		draw_text_col(SAFE_L + 136, 217, COL_CYAN,  "SEL:Menu");
		draw_text_col(SAFE_L + 190, 217, COL_MUTED, "L2/R2:Scr");
		draw_text_col(SAFE_L + 248, 217, COL_GREEN, "STR:Go");
	} else {
		static const char spin[4] = { '|', '/', '-', '\\' };
		char msg[52];
		snprintf(msg, sizeof(msg), "%c %s", spin[(g_tick >> 2) & 3],
		         g_status_msg[0] ? g_status_msg : "Generating on PS1 GTE...");
		draw_text_col(SAFE_L + 6, 217, COL_AMBER, msg);
	}
}

static void ui_frame(void) {
	g_tick++;
	begin_frame();
	draw_animated_chat_bg();
	draw_header();
	draw_chat_log();

	if (g_drawer_open && g_state == ST_INPUT) {
		drawer_draw();
	} else {
		/* Input box OR live progress bar (y=126..139) */
		draw_box_bordered(SAFE_L, 126, SAFE_R, 139,
		                  16, 26, 48,
		                  (g_state == ST_GEN) ? 168 : 68,
		                  (g_state == ST_GEN) ? 124 : 126,
		                  (g_state == ST_GEN) ?  42 : 220, OT_PANEL);
		if (g_state == ST_GEN) {
			int wmax = (SAFE_R - SAFE_L) - 4;
			int fill = g_prog_tot > 0 ? (wmax * g_prog_cur) / g_prog_tot : 0;
			if (fill > wmax) fill = wmax;
			if (fill > 2)
				draw_grad_h(SAFE_L + 2, 128, SAFE_L + 2 + fill, 137,
				            46, 108, 208, 72, 168, 245, OT_KEYS);
			draw_text_col(SAFE_L + 6, 129, COL_BRIGHT,
			              g_status_msg[0] ? g_status_msg : "Working...");
		} else {
			char ib[104];
			strncpy(ib, g_input, sizeof(ib) - 3);
			ib[sizeof(ib) - 3] = 0;
			if ((g_tick & 31) < 18) strcat(ib, "|");
			draw_text_col(SAFE_L + 4, 129, COL_CYAN, ">");
			int il = (int)strlen(ib);
			const char *show = (il > 44) ? (ib + il - 44) : ib;
			draw_text_col(SAFE_L + 13, 129, COL_BRIGHT, show);
		}

		/* Predictive autocomplete bar (y=141..152) */
		draw_box_bordered(SAFE_L, 141, SAFE_R, 152, 13, 21, 38, 34, 54, 92, OT_PANEL);
		if (g_sugg_cnt > 0 && g_state == ST_INPUT) {
			static const char * const tags[N_SUGG] = { "L1:", "R1:" };
			int sx = SAFE_L + 5;
			for (int s = 0; s < g_sugg_cnt && sx < SAFE_R - 40; s++) {
				const char *w = bpe_piece((uint32_t)g_sugg_ids[s]) + 1;
				draw_text_col(sx, 143, COL_AMBER, tags[s]);
				sx += 20;
				draw_text_col(sx, 143, COL_BRIGHT, w);
				sx += (int)strlen(w) * UI_FONT_ADV_X + 12;
			}
		} else {
			draw_text_col(SAFE_L + 5, 143, COL_MUTED,
			              g_kb_page ? "SYMBOLS & CAPS  |  L3 or abc for lowercase"
			                        : "L1/R1: Word | L3/SYM: Symbols | SEL: Menu");
		}
		kb_draw();
	}

	draw_legend();
	present();
}

/* ---------- 60 FPS Animated PS1-Era Title Screen ---------- */

/* 64-step fixed-point sin LUT (scale = 127) for smooth rotating Start Screen PS1 symbols */
static int ps_sin64(int a) {
	static const int8_t q[17] = {
		0, 12, 25, 37, 49, 60, 71, 81, 90, 98, 106, 112, 117, 122, 125, 126, 127
	};
	a &= 63;
	if (a < 16) return q[a];
	if (a < 32) return q[32 - a];
	if (a < 48) return -q[a - 32];
	return -q[64 - a];
}

static inline int ps_cos64(int a) { return ps_sin64(a + 16); }

/* Floating, rotating PlayStation 1 controller symbols (Start Screen ONLY, zero VRAM!) */
static void draw_ps_symbol(int kind, int cx, int cy, int r, int ang) {
	int s = ps_sin64(ang);
	int c = ps_cos64(ang);
	if (kind == 0) {
		/* Subtle glowing Blue Cross (X) — rotated 2 crossed diagonals */
		uint8_t cr = 64, cg = 118, cb = 205;
		int dx1 = (r * c - r * s) >> 7;
		int dy1 = (r * s + r * c) >> 7;
		int dx2 = (-r * c - r * s) >> 7;
		int dy2 = (-r * s + r * c) >> 7;
		draw_line(cx - dx1, cy - dy1, cx + dx1, cy + dy1, cr, cg, cb, OT_FX);
		draw_line(cx - dx2, cy - dy2, cx + dx2, cy + dy2, cr, cg, cb, OT_FX);
	} else if (kind == 1) {
		/* Subtle glowing Red Circle (O) — rotating 8-vertex ring */
		uint8_t cr = 196, cg = 66, cb = 74;
		int vx[8], vy[8];
		for (int k = 0; k < 8; k++) {
			int a = ang + k * 8;
			vx[k] = cx + ((r * ps_cos64(a)) >> 7);
			vy[k] = cy + ((r * ps_sin64(a)) >> 7);
		}
		for (int k = 0; k < 8; k++) {
			int n = (k + 1) & 7;
			draw_line(vx[k], vy[k], vx[n], vy[n], cr, cg, cb, OT_FX);
		}
	} else if (kind == 2) {
		/* Subtle glowing Pink Square ([]) — smoothly rotating 4-vertex square */
		uint8_t cr = 188, cg = 84, cb = 158;
		int vx[4], vy[4];
		for (int k = 0; k < 4; k++) {
			int a = ang + 8 + k * 16;
			vx[k] = cx + ((r * ps_cos64(a)) >> 7);
			vy[k] = cy + ((r * ps_sin64(a)) >> 7);
		}
		for (int k = 0; k < 4; k++) {
			int n = (k + 1) & 3;
			draw_line(vx[k], vy[k], vx[n], vy[n], cr, cg, cb, OT_FX);
		}
	} else {
		/* Subtle glowing Green Triangle (/\) — smoothly rotating equilateral triangle */
		uint8_t cr = 52, cg = 180, cb = 116;
		int vx[3], vy[3];
		int a0 = ang + 48; /* point up at ang=0 */
		int a1 = a0 + 21;
		int a2 = a0 + 43;
		vx[0] = cx + ((r * ps_cos64(a0)) >> 7); vy[0] = cy + ((r * ps_sin64(a0)) >> 7);
		vx[1] = cx + ((r * ps_cos64(a1)) >> 7); vy[1] = cy + ((r * ps_sin64(a1)) >> 7);
		vx[2] = cx + ((r * ps_cos64(a2)) >> 7); vy[2] = cy + ((r * ps_sin64(a2)) >> 7);
		draw_line(vx[0], vy[0], vx[1], vy[1], cr, cg, cb, OT_FX);
		draw_line(vx[1], vy[1], vx[2], vy[2], cr, cg, cb, OT_FX);
		draw_line(vx[2], vy[2], vx[0], vy[0], cr, cg, cb, OT_FX);
	}
}

static void title_info_screen(void) {
	int page = 0;
	const int npages = 5;
	for (;;) {
		g_tick++;
		begin_frame();
		int w = tri_wave(g_tick * 2u, 10);
		draw_grad_v(0, 0, SCREEN_W, SCREEN_H,
		            6, (uint8_t)(10 + (w >> 1)), (uint8_t)(24 + w),
		            14, (uint8_t)(24 + (w >> 1)), (uint8_t)(52 + w), OT_BG);

		draw_box_bordered(SAFE_L, SAFE_T, SAFE_R, SAFE_B, 10, 16, 30, 66, 126, 224, OT_PANEL);
		draw_grad_h(SAFE_L + 1, SAFE_T + 1, SAFE_R - 1, SAFE_T + 14, 20, 48, 114, 14, 28, 68, OT_PANEL);
		static const char *const HDRS[5] = {
			"PSXGPT 4.1 - About & Specs (1/5)",
			"PSXGPT 4.1 - How Art Works (2/5)",
			"PSXGPT 4.1 - Music, Math & MC (3/5)",
			"PSXGPT 4.1 - Retro SPU Voices (4/5)",
			"PSXGPT 4.1 - Web RAG & Credits (5/5)"
		};
		draw_text_centered(SAFE_T + 4, COL_BRIGHT, HDRS[page]);

		int y = SAFE_T + 20;
		if (page == 0) {
			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "MODEL & HARDWARE (PSXGPT 4.1):"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "6-Brain MoE | 1.4M active (~5.77M disc)"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "ALL-int8 | 4,096 BPE | R0 Router v3"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "PS1 33.8MHz R3000A + GTE (~2.5 tok/s)"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "2.38M Wiki + 547 Science | 1MB L2 Cache"); y += 13;

			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "SPECIALIST BRAINS (AUTO-ROUTED):"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Art/Music: 30K Shapes, Freehand, Dream, SPU"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Math/Sci:  Algebra/PEMDAS/%, Science Guide"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_MUTED,  "BGM:       \"the void\" by #wavemaker/centolos"); y += 13;

			draw_text_col(SAFE_L + 6, y, COL_AMBER,  "DISCLAIMER:"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_AMBER,  "Can give false info confidently. Treat as a"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_AMBER,  "retro LLM experiment, not a dependable AI."); y += 11;

			draw_line(SAFE_L + 6, y, SAFE_R - 6, y, 42, 68, 120, OT_PANEL); y += 5;
			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "CONTROLS:"); y += 9;
			int cx = SAFE_L + 8;
			cx = draw_btn_hint(cx, y, 0, "Key", COL_WHITE);
			cx = draw_btn_hint(cx, y, 1, "Spc", COL_WHITE);
			cx = draw_btn_hint(cx, y, 2, "Del", COL_WHITE);
			cx = draw_btn_hint(cx, y, 3, "Clr", COL_WHITE);
			draw_text_col(cx + 2, y, COL_GREEN, "START:Send"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_MUTED,  "SEL:Menu  L1/R1:Word  L2/R2:Scroll  L3:Sym");
		} else if (page == 1) {
			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "1. ART LIBRARY  [30,000+ Shapes on CD]"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_GREEN,  "Say: \"draw a dragon\", \"draw a cat at night\""); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Picks shapes from CD and sets colors & sky."); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_MUTED,  "If an object isn't on disc, PSXGPT tries"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_MUTED,  "to draw it from scratch by itself!"); y += 13;

			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "2. AI FREEHAND  [300 Objects, No Files!]"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_GREEN,  "Say: \"neural draw X\", \"draw X yourself\","); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_GREEN,  "     \"draw X from scratch\", \"by hand\""); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Instead of a library, the AI tries to sketch"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "the object itself from what it knows!"); y += 13;

			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "3. DREAM ART  [10 Styles, AI Imagination]"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_GREEN,  "Say: \"dream\", \"dream art\", \"abstract art\""); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "No files, no rules - PSXGPT takes over the"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "PS1 GPU, paints whatever it feels like,"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "and even invents its own title for it!"); y += 11;

			draw_line(SAFE_L + 6, y, SAFE_R - 6, y, 42, 68, 120, OT_PANEL); y += 4;
			int tx = SAFE_L + 8;
			draw_text_col(tx, y, COL_AMBER, "Tip: Press");
			draw_btn_hint(tx + 66, y, 2, "in Art View to save to MC!", COL_AMBER);
		} else if (page == 2) {
			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "1. MUSIC LIBRARY  [21,000+ Tunes on CD]"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_GREEN,  "Say: \"play boss music\", \"play chill beat\""); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Picks a tune from CD for your mood, plays it"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_MUTED,  "on the PS1 SPU, and invents a song title!"); y += 12;

			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "2. AI COMPOSER  [No Song Files!]"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_GREEN,  "Say: \"compose spooky music\", \"jam synth\""); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Writes brand-new notes & rhythms live, plays"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "them on the PS1 SPU, and names its creation!"); y += 12;

			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "3. MEMORY CARD  [1 Block = 8 KiB]"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Remembers your name (\"my name is...\"), 16"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "personal facts (\"remember...\"), 6 Saved Art"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "pieces, 6 Jukebox tunes, chat & audio prefs!"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_AMBER,  "Save anytime in Menu -> Settings (Slot 1/2)."); y += 12;

			draw_text_col(SAFE_L + 6, y, COL_CYAN,   "4. MATH & SCIENCE BRAINS"); y += 10;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "Brains trained on answering math and"); y += 9;
			draw_text_col(SAFE_L + 8, y, COL_WHITE,  "science questions (see Page 4 for Voice!).");
		} else {
			/* Pages 4/5 (Retro SPU Voices) & 5/5 (Web RAG & Credits), strictly <= 43 chars/line */
			typedef struct { uint8_t col; const char *txt; } InfoLine;
			static const InfoLine P4V[15] = {
				{ 1, "1. LIVE ON-PS1 SPEECH SYNTH  [OFF Default]" },
				{ 2, "Toggle: SEL -> Settings -> AI Voice" },
				{ 0, "7 Voices: Paul, Betty, SAM, Deep, Chip," },
				{ 0, "          HAL (Calm), Cyborg (Synth)" },
				{ 3, "Press O anytime to stop talking cleanly." },
				{ 1, "2. HOW IT WORKS ON A 1994 PLAYSTATION 1" },
				{ 0, "Zero voice files on CD! Pure 32-bit C runs" },
				{ 0, "a 231-rule English G2P + Klatt 3-formant" },
				{ 0, "synth at 11kHz, encodes Sony 4-bit ADPCM," },
				{ 0, "and streams via DMA into 83.5 KiB SPU RAM." },
				{ 0, "Long replies pause briefly to take a breath" },
				{ 0, "and refill SPU RAM while BGM stays ducked!" },
				{ 1, "3. VOICE REFERENCES (CLEAN-ROOM CODE):" },
				{ 0, "Klatt (1980) cascade formant math & NRL" },
				{ 3, "(1976) G2P rules; inspired by DECtalk/SAM." }
			};
			static const InfoLine P5[15] = {
				{ 1, "EXPERIMENTAL ONLINE TOOLS  [OFF by Default]" },
				{ 2, "Toggle: SEL -> Settings -> Online Search ON" },
				{ 0, "Globe: Grey=OFF  Green=NET  Amber=No Bridge" },
				{ 0, "Cmds: \"web X\" force, \"chat X\" offline, more" },
				{ 3, "Zero cloud LLM; falls back cleanly to CD." },
				{ 1, "BRIDGE TARGETS (115200 bps SIO1 / Mailbox):" },
				{ 0, "PCSX-Redux: SIO1 Server Raw + bridge.py" },
				{ 0, "Web: EmulatorJS RAM | PS1+ESP32 (untested)" },
				{ 1, "CREDITS & OPEN DATA SOURCES:" },
				{ 0, "Wiki CD: Simple Wikipedia (CC BY-SA 4.0)" },
				{ 0, "Science: Distilled locally w/ Qwen2.5-7B" },
				{ 0, "Math:    Synthetic data + C SOLVE/CALC" },
				{ 0, "APIs: Open-Meteo, ESPN, Wiki, ER-API," },
				{ 0, "      MealDB, FreeDict, TVMaze, OpenLib," },
				{ 3, "      DDG Instant, RSS | BGM: #wavemaker" }
			};
			const InfoLine *tbl = (page == 3) ? P4V : P5;
			for (int k = 0; k < 15; k++) {
				uint8_t r = 228, g = 232, b = 242;
				if (tbl[k].col == 1)      { r = 78;  g = 216; b = 250; }
				else if (tbl[k].col == 2) { r = 82;  g = 232; b = 136; }
				else if (tbl[k].col == 3) { r = 132; g = 148; b = 174; }
				draw_text_col(SAFE_L + (tbl[k].col == 1 ? 6 : 8), y, r, g, b, tbl[k].txt);
				y += (tbl[k].col == 1) ? 10 : 9;
				if (k == 4 || (page == 3 ? (k == 11) : (k == 7))) y += 3;
			}
		}

		draw_line(SAFE_L + 6, SAFE_B - 17, SAFE_R - 6, SAFE_B - 17, 42, 68, 120, OT_PANEL);
		draw_text_col(SAFE_L + 12, SAFE_B - 12, COL_CYAN, "</> or L1/R1: Page");
		draw_btn_hint(SAFE_R - 92, SAFE_B - 12, 3, "/SEL: Back", COL_GREEN);

		present();
		pad_poll();
		if (pressed(PAD_RIGHT) || pressed(PAD_R1)) {
			page = (page + 1) % npages;
			sound_sfx(SFX_MOVE);
		} else if (pressed(PAD_LEFT) || pressed(PAD_L1)) {
			page = (page + npages - 1) % npages;
			sound_sfx(SFX_MOVE);
		} else if (pressed(PAD_CIRCLE) || pressed(PAD_SELECT)) {
			sound_sfx(SFX_MOVE);
			return;
		}
	}
}

static void title_screen(void) {
	uint32_t intro = 0;
	sound_sfx(SFX_BOOT);
	for (;;) {
		g_tick++;
		intro++;
		begin_frame();

		/* Breathing PS1 midnight-indigo sky */
		int w = tri_wave(g_tick * 2u, 14);
		draw_grad_v(0, 0, SCREEN_W, SCREEN_H,
		            6, (uint8_t)(10 + (w >> 1)), (uint8_t)(26 + w),
		            16, (uint8_t)(28 + (w >> 1)), (uint8_t)(60 + w), OT_BG);

		/* 24 floating, rotating, varied-size PS1 controller symbols (Start Screen ONLY!) */
		static const uint8_t sym_r[24] = {
			3, 4, 2, 5, 3, 6, 3, 4, 2, 5, 4, 3,
			6, 2, 4, 3, 5, 3, 4, 2, 5, 3, 6, 4
		};
		for (int i = 0; i < 24; i++) {
			int spd = 1 + (i % 3);
			int px = (int)(((uint32_t)(i * 37 + 13) + ((g_tick * (uint32_t)spd) >> 2)) % 336u) - 8;
			int bob = tri_wave(g_tick * 2u + (uint32_t)(i * 29), 14) - 7;
			int py = (int)(((uint32_t)(i * 23 + 11) + ((g_tick * (uint32_t)(4 - spd)) >> 3)) % 256u) - 8 + bob;
			int dir = (i & 1) ? 1 : -1;
			int rot_spd = 1 + (i % 2);
			int ang = (i * 11 + dir * (int)((g_tick * (uint32_t)rot_spd) >> 2)) & 63;
			draw_ps_symbol(i & 3, px, py, (int)sym_r[i], ang);
		}

		/* Eased logo entrance slide-in (frames 0..24) */
		int slide = (intro < 24) ? (int)((24 - intro) * (24 - intro) / 14) : 0;
		int lx = (SCREEN_W - LOGO_CROP_W) / 2;
		int ly = 56 - slide;

		/* Subtle pulsing glow accent frame behind logo */
		int pulse = tri_wave(g_tick * 3u, 50);
		draw_box_bordered(lx - 14, ly - 10, lx + LOGO_CROP_W + 14, ly + LOGO_CROP_H + 10,
		                  10, 18, 28,
		                  (uint8_t)(58 + (pulse >> 1)), (uint8_t)(118 + pulse), 232, OT_PANEL);

		SPRT *sp = (SPRT *)R.next;
		setSprt(sp);
		setClut(sp, LOGO_CLUT_X, LOGO_CLUT_Y);
		setWH(sp, LOGO_CROP_W, LOGO_CROP_H);
		setUV0(sp, LOGO_CROP_X, LOGO_CROP_Y);
		setRGB0(sp, 128, 128, 128);
		setXY0(sp, lx, ly);
		addPrim(&R.f[R.active].ot[OT_LOGO], sp);
		R.next += sizeof(SPRT);

		DR_TPAGE *tp = (DR_TPAGE *)R.next;
		setDrawTPage(tp, 0, 0, getTPage(0, 0, LOGO_IMG_X, LOGO_IMG_Y));
		addPrim(&R.f[R.active].ot[OT_LOGO], tp);
		R.next += sizeof(DR_TPAGE);

		draw_text_centered(116, COL_CYAN, "Multimodal Tiny LLM for PlayStation 1");
		draw_grad_h(48, 130, 272, 132, 20, 48, 108, 76, 168, 250, OT_PANEL);

		if ((g_tick & 31) < 22)
			draw_text_centered(150, COL_BRIGHT, "Press START to Begin");

		draw_line(104, 190, 216, 190, 34, 54, 96, OT_PANEL);
		draw_text_centered(198, 72, 88, 114, "Created by Ethan Friedman");
		draw_text_centered(212, 54, 68, 92,  "Press SELECT for Info & Specs");
		draw_text_col(SAFE_R - 62, 226, 44, 56, 82, "PSXGPT 4.1");

		present();
		pad_poll();
		if (pressed(PAD_SELECT)) {
			sound_sfx(SFX_MOVE);
			g_fade_in = 14;
			title_info_screen();
			g_fade_in = 14; /* fade back into Start Screen from About */
			continue;
		}
		if (pressed(PAD_START) || pressed(PAD_CROSS)) {
			sound_sfx(SFX_SEND);
			g_fade_in = 14; /* smooth fade into Chat from Start Screen */
			return;
		}
	}
}

/* ---------- Shared Turn Engine UI Callbacks (M0.1) ---------- */

static void swap_progress_cb(const char *label, uint32_t done, uint32_t total);
static uint32_t g_turn_t_gen0 = 0;
static uint32_t g_turn_t_sw0  = 0;
static uint32_t g_turn_t_sw1  = 0;
static int      g_turn_sw_seen = 0;

static void turn_cb_status(const char *msg, int cur, int tot) {
	if (msg) {
		strncpy(g_status_msg, msg, sizeof(g_status_msg) - 1);
		g_status_msg[sizeof(g_status_msg) - 1] = 0;
	}
	g_prog_cur = cur;
	g_prog_tot = tot > 0 ? tot : 1;
	ui_frame();
}

static void turn_cb_stream_ai(const char *partial_ans) {
	if (!partial_ans) return;
	int prev_len = g_answer_len;
	strncpy(g_answer, partial_ans, sizeof(g_answer) - 1);
	g_answer[sizeof(g_answer) - 1] = 0;
	g_answer_len = (int)strlen(g_answer);
	if (!g_is_selftest && g_state == ST_GEN && g_answer_len > prev_len) {
		sound_sfx(SFX_TOK_TICK);
		char disp[540];
		snprintf(disp, sizeof(disp), "%s%s", g_answer, ((g_tick >> 2) & 1) ? "_" : "");
		chat_update_streaming_ai(disp);
	} else {
		chat_update_streaming_ai(g_answer);
	}
}

static void turn_cb_tool_badge(const char *badge) {
	chat_push_line(CL_TOOL, badge);
	g_ai_start_line = g_nlines;
}

static void turn_cb_art_ready(const char *title) {
	art_from_tools();
	art_set_title(title);
	g_art_pending = 1;
}

static void turn_cb_gen_start(void) {
	g_turn_t_gen0 = g_vbl_count;
}

static void run_question(void) {
	chat_push_wrapped(CL_USER, "You: ", g_input);
	g_ai_start_line = g_nlines;
	g_answer[0] = 0;
	g_answer_len = 0;
	g_speed_str[0] = 0;

	g_turn_state.kv_pos         = g_kv_pos;
	g_turn_state.auto_route     = g_auto_route;
	g_turn_state.is_selftest    = g_is_selftest;
	g_turn_state.prev_route_cls = g_prev_route_cls;
	g_turn_state.last_pred_cls  = g_last_pred_cls;
	g_turn_state.cluster_k      = SAMP_CLUSTER_K_DEFAULT;

	static const TurnCallbacks cb = {
		turn_cb_status,
		turn_cb_stream_ai,
		turn_cb_tool_badge,
		swap_progress_cb,
		turn_cb_art_ready,
		turn_cb_gen_start
	};

	uint32_t rng_seed = g_is_selftest ? SAMP_SELFTEST_SEED
	                                  : (g_vbl_count ^ (g_tick << 7) ^ 0xA5A51234u);
	uint32_t vbl_salt = g_vbl_count;
	if (!g_is_selftest) {
		char sb[48];
		snprintf(sb, sizeof(sb), "LIVE_SEED %08x %08x", (unsigned)rng_seed, (unsigned)vbl_salt);
		infer_log_append(sb);
	}
	uint32_t t_turn0 = g_vbl_count;
	g_turn_t_gen0 = t_turn0;
	g_turn_t_sw0  = 0;
	g_turn_t_sw1  = 0;
	g_turn_sw_seen = 0;

	TurnResult res;
	if (!g_is_selftest && speech_get_mode() != VOICE_OFF) sound_hold_music(1);
	int trc = turn_run(&g_turn_state, g_input, rng_seed, vbl_salt, &cb, &res);

	g_kv_pos         = g_turn_state.kv_pos;
	g_prev_route_cls = g_turn_state.prev_route_cls;
	g_last_pred_cls  = g_turn_state.last_pred_cls;
	if (trc != 0) { sound_hold_music(0); return; }

	strncpy(g_answer, res.answer, sizeof(g_answer) - 1);
	g_answer[sizeof(g_answer) - 1] = 0;
	g_answer_len = (int)strlen(g_answer);

	uint32_t t_turn1 = g_vbl_count;
	uint32_t gen_vbl = t_turn1 - g_turn_t_gen0;
	if (gen_vbl > 0 && res.gen_toks > 0) {
		uint32_t tps10 = (res.gen_toks * 600u) / gen_vbl;
		snprintf(g_speed_str, sizeof(g_speed_str), "%u.%u tok/s",
		         (unsigned)(tps10 / 10u), (unsigned)(tps10 % 10u));
	}
	if (g_is_selftest) {
		uint32_t tot_vbl = t_turn1 - t_turn0;
		uint32_t sw_vbl  = g_turn_sw_seen ? (g_turn_t_sw1 - g_turn_t_sw0) : 0u;
		uint32_t pre_vbl = (g_turn_t_gen0 >= t_turn0 + sw_vbl)
		                   ? (g_turn_t_gen0 - t_turn0 - sw_vbl) : 0u;
		char lb[72];
		snprintf(lb, sizeof(lb), "LAT tot=%u sw=%u pre=%u dec=%u hit=%d pt=%u gt=%u",
		         (unsigned)tot_vbl, (unsigned)sw_vbl, (unsigned)pre_vbl,
		         (unsigned)gen_vbl, res.was_l2_hit,
		         (unsigned)res.prefill_toks, (unsigned)res.gen_toks);
		infer_log_append(lb);
	}

	{
		char log_a[128];
		memcpy(log_a, "A: ", 3);
		strncpy(log_a + 3, g_answer, 120);
		log_a[123] = 0;
		infer_log_append(log_a);
	}
	if (g_speed_str[0]) {
		infer_log_append("SPEED ");
		infer_log_append(g_speed_str);
	}
	/* Mirror conversation cleanly to PS1 TTY & Memory Card rolling ASCII tail */
	printf("[PSXGPT] You: %s\n", g_input);
	printf("[PSXGPT] AI: %s (%s)\n", g_answer, g_speed_str[0] ? g_speed_str : "fast");
	memcard_note_turn(expert_active_id());
	{
		char mcline[160];
		snprintf(mcline, sizeof(mcline), "U:%s", g_input);
		memcard_append_chat(mcline);
		snprintf(mcline, sizeof(mcline), "A:%s", g_answer);
		memcard_append_chat(mcline);
	}

	g_just_played_tune = 0;
	if (res.used_tool == TURN_TOOL_SOUND) {
		g_just_played_tune = 1;
		if (res.music_title[0]) {
			strncpy(g_last_tune_title, res.music_title, sizeof(g_last_tune_title) - 1);
			g_last_tune_title[sizeof(g_last_tune_title) - 1] = 0;
		}
	}
	if (g_answer[0]) chat_update_streaming_ai(g_answer);
	if (!g_is_selftest) {
		if (g_answer[0] && speech_get_mode() != VOICE_OFF) {
			/* Append artwork title onto persistent g_answer (after chat/MC log already saved)
			 * so speech_say() can breathe & continue arbitrarily long replies with 0 B extra RAM! */
			if (g_art_pending && res.art_title[0] && !strstr(g_answer, res.art_title)) {
				size_t al = strlen(g_answer);
				if (al + 3u < sizeof(g_answer)) {
					snprintf(g_answer + al, sizeof(g_answer) - al, " %s.", res.art_title);
				}
			}
			ui_frame(); /* Show completed text immediately before quick synth! */
			speech_say(g_answer);
			sound_hold_music(2);
		} else {
			sound_hold_music(0);
			if (!sound_is_playing()) sound_sfx(SFX_DONE);
		}
	}

	if (g_art_pending) {
		art_view();
		g_art_pending = 0;
	}
}

#ifdef PSXGPT_ENABLE_SELFTEST
static void run_qstr(const char *q, int keep_mem) {
	if (!keep_mem) {
		turn_reset_kv(&g_turn_state);
		g_kv_pos = 0;
	}
	strncpy(g_input, q, sizeof(g_input) - 1);
	g_input[sizeof(g_input) - 1] = 0;
	g_inlen = (int)strlen(g_input);
	g_state = ST_GEN;
	run_question();
	g_state = ST_INPUT;
}
#endif

static void swap_progress_cb(const char *label, uint32_t done, uint32_t total) {
	if (!g_turn_sw_seen) {
		g_turn_t_sw0 = g_vbl_count;
		g_turn_sw_seen = 1;
	}
	g_state = ST_GEN;
	g_prog_cur = (int)done;
	g_prog_tot = total ? (int)total : 1;
	strncpy(g_status_msg, label ? label : "Switching Brain...", sizeof(g_status_msg) - 1);
	g_status_msg[sizeof(g_status_msg) - 1] = 0;
	ui_frame();
	g_turn_t_sw1 = g_vbl_count;
}

static void do_expert_switch(int target_id) {
	if (expert_count() <= 1) {
		chat_push_line(CL_MUTED, "--- Only 1 expert on disc ---");
		return;
	}
	int prev_st = g_state;
	uint32_t t0 = g_vbl_count;
	int hit = 0;
	int rc = expert_switch(target_id, swap_progress_cb, &hit);
	uint32_t dt = g_vbl_count - t0;
	g_state = prev_st;
	g_status_msg[0] = 0;
	if (rc == 0) {
		g_kv_pos = 0;
		g_turn_state.kv_pos = 0;
		g_turn_state.name_in_kv = 0;
		const ExpertDirEntry *ex = expert_find_by_id(target_id);
		char msg[52];
		uint32_t ds10 = (dt * 10u) / 60u;
		snprintf(msg, sizeof(msg), "Brain -> %s (%s %u.%us)",
		         ex ? ex->tag : "?", hit ? "L2" : "CD",
		         (unsigned)(ds10 / 10u), (unsigned)(ds10 % 10u));
		chat_push_line(CL_TOOL, msg);
		sound_sfx(SFX_SWAP);
	} else {
		chat_push_line(CL_MUTED, "--- Expert switch failed ---");
		sound_sfx(SFX_DEL);
	}
}

static void do_memcard_save(int slot) {
	int prev_st = g_state;
	g_state = ST_GEN;
	g_prog_cur = 1; g_prog_tot = 2;
	snprintf(g_status_msg, sizeof(g_status_msg),
	         "Saving MC Slot %d - Do not remove!", slot + 1);
	ui_frame();
	memcard_set_audio_prefs(sound_is_bgm_on(), sound_is_sfx_on());
	int rc = memcard_save(slot);
	g_prog_cur = 2;
	ui_frame();
	g_state = prev_st;
	g_status_msg[0] = 0;
	if (rc == 0) {
		char msg[48];
		snprintf(msg, sizeof(msg), "Saved to Memory Card Slot %d (#%u)!",
		         slot + 1, (unsigned)memcard_get_save_count());
		chat_push_line(CL_TOOL, msg);
		sound_sfx(SFX_SAVE);
	} else {
		char msg[48];
		snprintf(msg, sizeof(msg), "MC Slot %d save error (%d)", slot + 1, rc);
		chat_push_line(CL_MUTED, msg);
		sound_sfx(SFX_DEL);
	}
}

static void save_last_tune_to_jukebox(void) {
	uint16_t jf[MC_JUKEBOX_NOTES];
	uint8_t  jd[MC_JUKEBOX_NOTES];
	int jsty = -1;
	int jn = sound_get_last_tune(&jsty, jf, jd, MC_JUKEBOX_NOTES);
	if (jn > 0) {
		const char *tt = g_last_tune_title[0] ? g_last_tune_title : "Saved SPU Tune";
		if (memcard_jukebox_save(tt, jsty, jf, jd, jn) == 0) {
			g_just_played_tune = 0;
			char jmsg[48];
			snprintf(jmsg, sizeof(jmsg), "Saved \"%s\" to Jukebox!", tt);
			chat_push_line(CL_TOOL, jmsg);
			sound_sfx(SFX_SAVE);
		}
	} else {
		sound_sfx(SFX_DEL);
	}
}

static void open_art_gallery(void) {
	if (memcard_gallery_count() > 0) {
		sound_sfx(SFX_SEND);
		art_view_ex(1);
	} else if (art_slot_count() > 0) {
		sound_sfx(SFX_SEND);
		art_view_ex(0);
	} else {
		sound_sfx(SFX_DEL);
	}
}

static void input_loop(void) {
	g_inlen = 0;
	g_input[0] = 0;
	g_drawer_open = 0;
	g_mc_slot_prompt = 0;
	g_state = ST_INPUT;
	update_suggestions();
	for (;;) {
		pad_poll();

		/* L2/R2 ALWAYS scroll persistent chat history */
		int max_sc = (g_nlines > CHAT_VIS_LINES) ? (g_nlines - CHAT_VIS_LINES) : 0;
		if (dpad_trig(PAD_L2) && g_scroll > 0) { g_scroll--; sound_sfx(SFX_MOVE); }
		if (dpad_trig(PAD_R2) && g_scroll < max_sc) { g_scroll++; sound_sfx(SFX_MOVE); }

		if (pressed(PAD_SELECT)) {
			g_drawer_open = !g_drawer_open;
			g_mc_slot_prompt = 0;
			if (g_drawer_open) {
				g_menu_screen = MENU_ROOT;
				g_drawer_sel  = 0;
			}
			sound_sfx(SFX_MOVE);
		}
		if (g_drawer_open) {
			if (g_mc_slot_prompt) {
				if (pressed(PAD_CROSS)) {
					g_mc_slot_prompt = 0;
					g_drawer_open = 0;
					do_memcard_save(0);
				} else if (pressed(PAD_CIRCLE)) {
					g_mc_slot_prompt = 0;
					g_drawer_open = 0;
					do_memcard_save(1);
				} else if (pressed(PAD_TRIANGLE)) {
					g_mc_slot_prompt = 0;
					sound_sfx(SFX_DEL);
				}
				ui_frame();
				continue;
			}
			int total = menu_item_count();
			if (g_drawer_sel >= total) g_drawer_sel = 0;
			if (dpad_trig(PAD_UP))   { g_drawer_sel = (g_drawer_sel + total - 1) % total; sound_sfx(SFX_MOVE); }
			if (dpad_trig(PAD_DOWN)) { g_drawer_sel = (g_drawer_sel + 1) % total; sound_sfx(SFX_MOVE); }
			if (pressed(PAD_SQUARE) && g_menu_screen == MENU_JUKEBOX) {
				save_last_tune_to_jukebox();
			} else if (pressed(PAD_TRIANGLE) && g_menu_screen == MENU_JUKEBOX && g_drawer_sel >= 1) {
				if (memcard_jukebox_delete(g_drawer_sel - 1) == 0) {
					sound_sfx(SFX_DEL);
					if (g_drawer_sel >= menu_item_count()) g_drawer_sel = menu_item_count() - 1;
				}
			} else if (pressed(PAD_CIRCLE) || pressed(PAD_TRIANGLE)) {
				sound_sfx(SFX_DEL);
				if (g_menu_screen == MENU_PROMPT_LIST) {
					g_menu_screen = MENU_PROMPT_CATS;
					g_drawer_sel  = g_menu_cat;
				} else if (g_menu_screen != MENU_ROOT) {
					int prev_root = (g_menu_screen == MENU_PROMPT_CATS) ? 0
					              : (g_menu_screen == MENU_BRAINS)      ? 1
					              : (g_menu_screen == MENU_JUKEBOX)     ? 4 : 5;
					g_menu_screen = MENU_ROOT;
					g_drawer_sel  = prev_root;
				} else {
					g_drawer_open = 0;
				}
			}
			if (pressed(PAD_CROSS) || pressed(PAD_START)) {
				if (g_menu_screen == MENU_ROOT) {
					if (g_drawer_sel == 0) {
						g_menu_screen = MENU_PROMPT_CATS;
						g_drawer_sel  = 0;
						sound_sfx(SFX_MOVE);
					} else if (g_drawer_sel == 1) {
						g_menu_screen = MENU_BRAINS;
						g_drawer_sel  = 0;
						sound_sfx(SFX_MOVE);
					} else if (g_drawer_sel == 2) {
						strncpy(g_input, "dream something", sizeof(g_input) - 1);
						g_input[sizeof(g_input) - 1] = 0;
						g_inlen = (int)strlen(g_input);
						g_drawer_open = 0;
						g_menu_screen = MENU_ROOT;
						g_drawer_sel  = 0;
						sound_sfx(SFX_SEND);
						goto send;
					} else if (g_drawer_sel == 3) {
						g_drawer_open = 0;
						open_art_gallery();
					} else if (g_drawer_sel == 4) {
						g_menu_screen = MENU_JUKEBOX;
						g_drawer_sel  = 0;
						sound_sfx(SFX_MOVE);
					} else if (g_drawer_sel == 5) {
						g_menu_screen = MENU_SETTINGS;
						g_drawer_sel  = 0;
						sound_sfx(SFX_MOVE);
					} else if (g_drawer_sel == 6) {
						g_drawer_open = 0;
						turn_reset_kv(&g_turn_state);
						g_kv_pos = 0;
						g_prev_route_cls = -1;
						chat_push_line(CL_MUTED, "--- Context reset (New Chat) ---");
						sound_sfx(SFX_DEL);
					} else {
						g_drawer_open = 0;
						g_menu_screen = MENU_ROOT;
						g_drawer_sel  = 0;
						g_fade_in     = 0; /* no fade from Chat -> Start Screen so logo slide-in shows */
						sound_sfx(SFX_MOVE);
						title_screen();
					}
				} else if (g_menu_screen == MENU_JUKEBOX) {
					if (g_drawer_sel == 0) {
						/* X replays last played tune directly WITHOUT saving to MC! */
						uint16_t jf[MC_JUKEBOX_NOTES];
						uint8_t  jd8[MC_JUKEBOX_NOTES];
						uint16_t jd16[MC_JUKEBOX_NOTES];
						int jsty = -1;
						int jn = sound_get_last_tune(&jsty, jf, jd8, MC_JUKEBOX_NOTES);
						if (jn > 0) {
							for (int k = 0; k < jn; k++) jd16[k] = (uint16_t)jd8[k];
							if (jsty >= 0) sound_play_compose(jsty, jf, jd16, jn);
							else           sound_play_seq(jf, jd16, jn);
						} else {
							sound_sfx(SFX_DEL);
						}
					} else {
						char tt[24];
						uint16_t jf[MC_JUKEBOX_NOTES];
						uint8_t  jd8[MC_JUKEBOX_NOTES];
						uint16_t jd16[MC_JUKEBOX_NOTES];
						int jsty = -1;
						int jn = memcard_jukebox_get(g_drawer_sel - 1, tt, sizeof(tt), &jsty, jf, jd8, MC_JUKEBOX_NOTES);
						if (jn > 0) {
							for (int k = 0; k < jn; k++) jd16[k] = (uint16_t)jd8[k];
							if (jsty >= 0) sound_play_compose(jsty, jf, jd16, jn);
							else           sound_play_seq(jf, jd16, jn);
							char jmsg[64];
							snprintf(jmsg, sizeof(jmsg), "Jukebox playing: \"%s\"", tt);
							chat_push_line(CL_TOOL, jmsg);
						} else {
							sound_sfx(SFX_DEL);
						}
					}
				} else if (g_menu_screen == MENU_PROMPT_CATS) {
					g_menu_cat    = g_drawer_sel % N_PROMPT_CATS;
					g_menu_screen = MENU_PROMPT_LIST;
					g_drawer_sel  = 0;
					sound_sfx(SFX_MOVE);
				} else if (g_menu_screen == MENU_PROMPT_LIST) {
					strncpy(g_input,
					        PROMPT_CATS[g_menu_cat % N_PROMPT_CATS].prompts[g_drawer_sel % N_PROMPTS_PER_CAT],
					        sizeof(g_input) - 1);
					g_input[sizeof(g_input) - 1] = 0;
					g_inlen = (int)strlen(g_input);
					g_drawer_open = 0;
					g_menu_screen = MENU_ROOT;
					g_drawer_sel  = 0;
					sound_sfx(SFX_SEND);
					goto send;
				} else if (g_menu_screen == MENU_BRAINS) {
					if (g_drawer_sel == 0) {
						g_auto_route = !g_auto_route;
						g_prev_route_cls = -1;
						sound_sfx(SFX_TYPE);
					} else if (g_drawer_sel == 1) {
						g_show_badge = !g_show_badge;
						memcard_set_show_badge(g_show_badge);
						sound_sfx(SFX_TYPE);
					} else {
						const ExpertDirEntry *e = expert_info(g_drawer_sel - 2);
						if (e) {
							g_auto_route  = 0;
							g_drawer_open = 0;
							g_menu_screen = MENU_ROOT;
							do_expert_switch((int)e->id);
						} else {
							sound_sfx(SFX_DEL);
						}
					}
				} else if (g_menu_screen == MENU_SETTINGS) {
					if (g_drawer_sel == 0) {
						if (!memcard_has_save()) {
							g_mc_slot_prompt = 1;
							sound_sfx(SFX_MOVE);
						} else {
							g_drawer_open = 0;
							do_memcard_save(memcard_get_slot());
						}
					} else if (g_drawer_sel == 1) {
						memcard_set_slot(memcard_get_slot() ^ 1);
						sound_sfx(SFX_TYPE);
					} else if (g_drawer_sel == 2) {
						memcard_set_autoload(!memcard_get_autoload());
						sound_sfx(SFX_TYPE);
					} else if (g_drawer_sel == 3) {
						sound_set_bgm(!sound_is_bgm_on());
						memcard_set_audio_prefs(sound_is_bgm_on(), sound_is_sfx_on());
						sound_sfx(SFX_TYPE);
					} else if (g_drawer_sel == 4) {
						sound_set_sfx(!sound_is_sfx_on());
						memcard_set_audio_prefs(sound_is_bgm_on(), sound_is_sfx_on());
						if (sound_is_sfx_on()) sound_sfx(SFX_TYPE);
					} else if (g_drawer_sel == 5) {
						int next_v = (speech_get_mode() + 1) % VOICE_COUNT;
						speech_set_mode(next_v);
						memcard_set_voice_mode(next_v);
						if (next_v == VOICE_OFF) sound_sfx(SFX_DEL);
						else { ui_frame(); speech_preview_current(); }
					} else if (g_drawer_sel == 6) {
						net_search_set_enabled(!net_search_is_enabled());
						if (!net_search_is_enabled()) {
							chat_push_line(CL_TOOL, "Online Search: OFF (100% Offline PS1)");
						} else if (net_search_status() == NET_STATUS_READY) {
							chat_push_line(CL_TOOL, "Online Search: CONNECTED (SIO1/Web Bridge)");
						} else {
							chat_push_line(CL_TOOL, "Online Search: ON (No SIO1/Web HW found)");
						}
						sound_sfx(SFX_TYPE);
					} else if (g_drawer_sel == 7) {
						g_drawer_open = 0;
						turn_reset_kv(&g_turn_state);
						g_kv_pos = 0;
						g_prev_route_cls = -1;
						chat_push_line(CL_MUTED, "--- Context reset (New Chat) ---");
						sound_sfx(SFX_DEL);
					} else {
						g_drawer_open = 0;
						chat_push_line(CL_TOOL, "PSXGPT 4.1 on Retail PS1 (2MiB RAM)");
						chat_push_line(CL_MUTED, "MIPS R3000A 33.8MHz + GTE (~2.5 tok/s int8)");
						chat_push_line(CL_MUTED, "6-Brain MoE | 2.38M Wiki | SPU Voice | SIO1");
						sound_sfx(SFX_SEND);
					}
				}
			}
			ui_frame();
			continue;
		}

		if (dpad_trig(PAD_UP))    { g_kb = (g_kb + KB_N - 10) % KB_N; sound_sfx(SFX_MOVE); }
		if (dpad_trig(PAD_DOWN))  { g_kb = (g_kb + 10) % KB_N; sound_sfx(SFX_MOVE); }
		if (dpad_trig(PAD_LEFT))  { g_kb = (g_kb + KB_N - 1) % KB_N; sound_sfx(SFX_MOVE); }
		if (dpad_trig(PAD_RIGHT)) { g_kb = (g_kb + 1) % KB_N; sound_sfx(SFX_MOVE); }

		if (pressed(PAD_L1)) apply_suggestion(0);
		if (pressed(PAD_R1)) apply_suggestion(1);
		if (pressed(PAD_L3) || pressed(PAD_R3)) { g_kb_page ^= 1; sound_sfx(SFX_MOVE); }

		if (pressed(PAD_CIRCLE)) {
			if (speech_is_speaking()) {
				speech_stop();
				sound_sfx(SFX_DEL);
			} else {
				if (g_inlen > 0) sound_sfx(SFX_DEL);
				g_inlen = 0; g_input[0] = 0; update_suggestions();
			}
		}
		if (pressed(PAD_TRIANGLE)) {
			if (g_inlen == 0 && (sound_is_playing() || g_just_played_tune)) {
				save_last_tune_to_jukebox();
			} else if (g_inlen > 0) {
				g_input[--g_inlen] = 0; sound_sfx(SFX_DEL); update_suggestions();
			}
		}
		if (pressed(PAD_SQUARE) && g_inlen > 0 && g_inlen < (int)sizeof(g_input) - 2) {
			g_input[g_inlen++] = ' '; g_input[g_inlen] = 0; sound_sfx(SFX_TYPE); update_suggestions();
		}
		if (pressed(PAD_CROSS)) {
			const KKey *k = &KB_PAGES[g_kb_page][g_kb];
			if (k->act == 1 && g_inlen > 0) {
				g_input[--g_inlen] = 0;
				sound_sfx(SFX_DEL);
				update_suggestions();
			} else if (k->act == 2) {
				if (g_inlen > 0) { sound_sfx(SFX_SEND); goto send; }
			} else if (k->act == 4) {
				g_kb_page ^= 1;
				sound_sfx(SFX_MOVE);
			} else if (k->act == 0 && g_inlen < (int)sizeof(g_input) - 2) {
				g_input[g_inlen++] = k->ch;
				g_input[g_inlen] = 0;
				sound_sfx(SFX_TYPE);
				update_suggestions();
			}
		}
		if (pressed(PAD_START) && g_inlen > 0) { sound_sfx(SFX_SEND); goto send; }
		ui_frame();
	}
send:
	speech_stop();
	while (g_inlen > 0 && g_input[g_inlen - 1] == ' ') g_input[--g_inlen] = 0;
}

#ifdef PSXGPT_ENABLE_SELFTEST
static void test_draw_v2_native(void) {
	char ans[160];
	int arc = tools_exec(
	    "DRAW2 bg desert c red box 26 33 17 10 box 44 36 8 7 c sky box 47 37 4 3 "
	    "c black disc 30 43 3 disc 38 43 3 disc 48 43 3",
	    ans, sizeof(ans));
	infer_log_append("TEST_DRAW_V2 ");
	infer_log_append(ans);
	if (arc == 0) {
		art_from_tools();
		art_set_title("PSXGPT 2.5.1 Red Truck");
		art_view();
	}
}

static void test_sound_v2_native(void) {
	char ans[160];
	(void)tools_exec("PLAY_MUSIC C5 8 E5 8 G5 8 C6 16", ans, sizeof(ans));
	infer_log_append("TEST_SOUND_V2 ");
	infer_log_append(ans);
	for (int i = 0; i < 50; i++) ui_frame();
}

static void test_v3_media_native(void) {
	static const struct { const char *cmd; const char *title; } snaps[5] = {
		{ "DREAM synthwave cyber 42", "DREAM 3: Synthwave" },
		{ "DREAM mandala gold 13",    "DREAM 6: Mandala"   },
		{ "DREAM neoncity cyber 21",  "DREAM 15: NeonCity" },
		{ "DREAM rpgmap forest 77",   "DREAM 18: RPG Map"  },
		{ "DRAW2 bg day c red box 19 39 8 4 box 25 36 3 3 box 27 37 2 2 box 19 43 1 3 box 22 43 1 3 box 24 43 1 3 c tan tri 25 36 24 34 26 36 tri 26 36 27 34 27 36 c black disc 27 37 1 c cream box 48 37 15 10 c blue tri 47 37 64 37 56 30 c brown box 54 42 3 5", "Red Goat & Blue House" },
	};
	char ans[160], lb[64];
	for (int i = 0; i < 5; i++) {
		int rc = tools_exec(snaps[i].cmd, ans, sizeof(ans));
		int nops = tools_draw_count();
		if (i == 0) {
			snprintf(lb, sizeof(lb), "TEST_DREAM_V3 rc=%d ops=%d ans=%s", rc, nops, ans);
			infer_log_append(lb);
		}
		if (rc == 0 && nops > 0) {
			art_from_tools();
			art_set_title(snaps[i].title);
			snprintf(lb, sizeof(lb), "ART_SNAP_%d", i);
			infer_log_append(lb);
			art_view();
		}
	}
	int crc = tools_exec("COMPOSE boss E4 6 E4 6 G4 6 Bb4 6 A4 6 G4 6 F#4 6 E4 14", ans, sizeof(ans));
	snprintf(lb, sizeof(lb), "TEST_COMPOSE_V3 rc=%d ans=%s", crc, ans);
	infer_log_append(lb);
	for (int i = 0; i < 60; i++) ui_frame();
}
#endif

static void boot_status(const char *line1, const char *line2,
                        uint32_t done, uint32_t total) {
	begin_frame();
	draw_grad_v(0, 0, SCREEN_W, SCREEN_H, 8, 14, 30, 18, 30, 60, OT_BG);
	draw_text_col(SAFE_L + 8, SAFE_T + 8, COL_BRIGHT, "PSXGPT 4.1");
	draw_text_col(SAFE_L + 8, SAFE_T + 26, COL_CYAN, line1);
	if (line2) draw_text_col(SAFE_L + 8, SAFE_T + 40, COL_WHITE, line2);
	if (total > 0) {
		int bx0 = SAFE_L + 8, bx1 = SAFE_R - 8;
		int by0 = SAFE_T + 60, by1 = SAFE_T + 72;
		draw_box_bordered(bx0, by0, bx1, by1, 14, 22, 42, 62, 118, 210, OT_PANEL);
		int bw = bx1 - bx0 - 4;
		uint32_t fill = (done * (uint32_t)bw) / total;
		if (fill > (uint32_t)bw) fill = (uint32_t)bw;
		if (fill > 2u) {
			draw_grad_h(bx0 + 2, by0 + 2, bx0 + 2 + (int)fill, by1 - 2,
			            46, 108, 208, 72, 168, 245, OT_KEYS);
		}
	}
	present();
}

static void boot_load_progress(const char *label, uint32_t done, uint32_t total) {
	char sub[48];
	snprintf(sub, sizeof(sub), "%u / %u KiB",
	         (unsigned)(done / 1024u), (unsigned)(total / 1024u));
	boot_status(label ? label : "Loading CD assets...", sub, done, total);
}

#ifdef PSXGPT_ENABLE_SELFTEST
static void run_phase2_selftest(void) {
	infer_log_append("SELFTEST_BEGIN");

	if (router_is_ready()) {
		char rb[48];
		snprintf(rb, sizeof(rb), "ROUTER_READY sz=%u", (unsigned)router_bytes());
		infer_log_append(rb);
	} else {
		infer_log_append("ROUTER_FAIL");
	}

	/* 1) Bit-exact 16-vector parity suite against data/router/parity_vectors.json */
	static const struct { const char *text; int prev; } p2_vecs[16] = {
		{ "Remember my favorite color is emerald green",         -1 },
		{ "I feel stressed before my big exam, any advice?",     -1 },
		{ "Tell me a clean joke about computers",                -1 },
		{ "Who discovered penicillin?",                          -1 },
		{ "Solve 3x + 7 = 22",                                   -1 },
		{ "Why is the sky blue?",                                -1 },
		{ "Explain pointers in C with a tiny example",           -1 },
		{ "Draw a guitar",                                       -1 },
		{ "Play a guitar melody",                                -1 },
		{ "Draw a cozy ramen stall at night",                    -1 },
		{ "How to make ramen at home",                           -1 },
		{ "Explain Formula 1 pit stop strategy",                 -1 },
		{ "Who are you and how much RAM does a PS1 have?",       -1 },
		{ "Give me 5 cool demo prompts to try on PSXGPT 3.1",    -1 },
		{ "What is the capital of Japan?",                       -1 },
		{ "Tell me another one",                                  2 },
	};
	for (int i = 0; i < 16; i++) {
		RouterResult rr;
		int pred = router_predict(p2_vecs[i].text, p2_vecs[i].prev, &rr);
		char vb[64];
		snprintf(vb, sizeof(vb), "P2V %d c=%d l=%d m=%d",
		         i, pred, (int)rr.logits[pred], (int)rr.margin);
		infer_log_append(vb);
	}

	/* 2) Live AUTO-routed PSXGPT 4.0 CHIMERA verification (all 6 brains: E00..E05) */
	static const char * const batch1_qs[10] = {
		"hello!",
		"what is 14 times 6?",
		"what is a thermometer?",
		"who are you?",
		"what version are you?",
		"who is stephen hawking?",
		"draw a red rocket at night",
		"compose spooky music",
		"solve 4x + 5 = 29",
		"how do magnets attract metal?",
	};
	for (int i = 0; i < 10; i++) {
		g_prev_route_cls = -1;
		g_auto_route = 1;
		run_qstr(batch1_qs[i], 0);
		char ab[72];
		const ExpertDirEntry *ex = expert_find_by_id(expert_active_id());
		snprintf(ab, sizeof(ab), "AUTO_ASK %d id=%d tag=%s",
		         i, expert_active_id(), ex ? ex->tag : "?");
		infer_log_append(ab);
	}
	test_draw_v2_native();
	test_sound_v2_native();
	test_v3_media_native();
	{
		char out[520];
		int rc = factbook_lookup("formula 1", out, sizeof(out));
		char logb[80];
		if (rc == 0)
			snprintf(logb, sizeof(logb), "FBV4 formula1 len=%d", (int)strlen(out));
		else
			snprintf(logb, sizeof(logb), "FBV4 formula1 MISS");
		infer_log_append(logb);
	}

	/* 3) ID-based swaps: active -> E00 (fast 256-LUT single-CRC L2) -> E22 (D4 CLASSIC25 + live test) -> E00 (L2) */
	if (expert_active_id() == 0 && expert_find_by_id(1) != NULL) {
		int hit0 = 0;
		(void)expert_switch(1, swap_progress_cb, &hit0);
	}
	{
		uint32_t t0 = g_vbl_count;
		int hit = 0;
		int rc = expert_switch(0, swap_progress_cb, &hit);
		uint32_t dt = g_vbl_count - t0;
		char sb[64];
		snprintf(sb, sizeof(sb), "SWAP_E00_L2 rc=%d hit=%d vbl=%u", rc, hit, (unsigned)dt);
		infer_log_append(sb);
	}

	const ExpertDirEntry *e03 = expert_find_by_id(3);
	if (e03) {
		uint32_t t0 = g_vbl_count;
		int hit = 0;
		int rc = expert_switch(3, swap_progress_cb, &hit);
		uint32_t dt = g_vbl_count - t0;
		char sb[64];
		snprintf(sb, sizeof(sb), "SWAP_E03 rc=%d hit=%d vbl=%u", rc, hit, (unsigned)dt);
		infer_log_append(sb);

		t0 = g_vbl_count;
		hit = 0;
		rc = expert_switch(0, swap_progress_cb, &hit);
		dt = g_vbl_count - t0;
		snprintf(sb, sizeof(sb), "SWAP_E00_L2B rc=%d hit=%d vbl=%u", rc, hit, (unsigned)dt);
		infer_log_append(sb);

		g_auto_route = 1;
		run_qstr("who are you?", 0);
		infer_log_append("E00_ROUNDTRIP_DONE");
	}

	infer_log_append("SELFTEST_END");
	infer_log_append("CHAT_END");
}
#endif

int main(void) {
	ResetGraph(0);
	VSyncCallback(on_vbl_tick);
	setup_gpu();
	ui_font_init();

	memset(g_pad_buff, 0xff, sizeof(g_pad_buff));
	EnterCriticalSection();
	InitPAD(g_pad_buff[0], 34, g_pad_buff[1], 34);
	StartPAD();
	ChangeClearPAD(0);
	ExitCriticalSection();
	memcard_init(g_pad_buff[0], g_pad_buff[1]);
	g_btn = g_btn_prev = 0xffff;

	{
		RECT rc = { LOGO_CLUT_X, LOGO_CLUT_Y, 16, 1 };
		RECT ri = { LOGO_IMG_X, LOGO_IMG_Y, LOGO_PAGE_WORDS, LOGO_H };
		LoadImage(&rc, logo_clut);
		LoadImage(&ri, logo_px);
		DrawSync(0);
	}
	for (int i = 0; i < 24; i++) { pad_poll(); VSync(0); }
	g_is_selftest = held(PAD_SELECT) && held(PAD_START);

	boot_status("Booting PSXGPT 4.1...", "Streaming SHARED.EMB + BPE31 + E00", 0, 100);
	int rc = expert_init(boot_load_progress);
	if (rc) {
		char err[40];
		snprintf(err, sizeof(err), "Error code: %d", rc);
		boot_status("CD Expert Loader FAILED", err, 0, 0);
		for (;;) VSync(0);
	}

	infer_seed(SAMP_SELFTEST_SEED);
	infer_set_temperature_q16(SAMP_TEMP_DECISION_Q16);
	infer_set_cluster_k(SAMP_CLUSTER_K_DEFAULT);  /* Fast 256/4096 clustered decode */
	turn_state_init(&g_turn_state);

	int rrc = router_init();
	(void)rrc;
	int frc = factbook_init();
	(void)tools_objects_init();
	(void)tools_melodies_init();
	(void)tools_science_init();
	sound_init();
	int mrc = memcard_probe_and_autoload();
	sound_set_bgm(memcard_get_saved_bgm());
	sound_set_sfx(memcard_get_saved_sfx());
	speech_set_mode(memcard_get_saved_voice());
	g_show_badge = memcard_get_show_badge();

	infer_log_append(frc ? "FACTBOOK_FAIL" : "FACTBOOK_OK");
	infer_log_append(sound_bgm_loaded() ? "BGM_MOD_OK" : "BGM_MOD_FAIL");
	infer_log_append(speech_is_loaded() ? "VOICE_OK" : "VOICE_FAIL");
	if (mrc == 0) {
		char ml[64];
		snprintf(ml, sizeof(ml), "MC_REBOOT_OK slot=%d saves=%u",
		         memcard_get_slot(), (unsigned)memcard_get_save_count());
		infer_log_append(ml);
	}

	chat_push_line(CL_MUTED, "Welcome to PSXGPT 4.1 on PlayStation!");
	if (mrc == 0) {
		char mmsg[48];
		const char *un = memcard_get_user_name();
		if (un && un[0])
			snprintf(mmsg, sizeof(mmsg), "MC Slot %d loaded (%s)!", memcard_get_slot() + 1, un);
		else
			snprintf(mmsg, sizeof(mmsg), "MC Slot %d profile loaded!", memcard_get_slot() + 1);
		chat_push_line(CL_TOOL, mmsg);
	} else {
		chat_push_line(CL_MUTED, "6-Brain AI | 2.38M Wiki | Math/Sci | 30K Art");
	}
	chat_push_line(CL_MUTED, "SEL: Menu/Brains | L3/SYM: Sym | L2/R2: Scr");

	infer_log_append("CHAT_BEGIN");

#ifdef PSXGPT_ENABLE_SELFTEST
	if (g_is_selftest) {
		run_phase2_selftest();
	} else
#endif
	{
		title_screen();
	}

	for (;;) {
		input_loop();
		if (g_inlen == 0) continue;
		infer_log_append("Q_BEGIN ");
		infer_log_append(g_input);
		g_state = ST_GEN;
		run_question();
		g_state = ST_INPUT;
	}
}
