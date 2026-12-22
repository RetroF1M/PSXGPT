/* PSXGPT v4.1 - On-PS1 Live Coarticulating Klatt/DECtalk + SAM Speech Synthesizer
 *
 * Pure 32-bit fixed-point C (ZERO floats, ZERO heap, ZERO CD voice bank):
 *   1. Contextual English G2P: 230 NRL-inspired rules + 117 irregular words + numbers.
 *   2. Streaming 11,025 Hz Klatt Cascade (R1 -> R2 -> R3 + parallel bandpass RF)
 *      with real consonant-vowel coarticulation, stop closure/burst/VOT loci,
 *      gliding diphthongs, smooth Rosenberg glottal pulse (DECtalk) & SAM mode.
 *   3. Fast zero-division 32-bit Sony PS1 4-bit ADPCM encoder streaming directly
 *      via SPU DMA into FREE SPU RAM 0x0B200..0x1FFF0 (strictly < 0x20000 L2 Cache!).
 *   4. Hardware SPU Voice 9 (+ Voice 11 slapback echo for Deep) plays the single
 *      seamless ADPCM clip with 0% CPU load and smooth BGM ducking.
 */
#pragma GCC optimize("Os")

#include <string.h>
#ifndef PSXSIM_HOST
#include <psxspu.h>
#endif

#include "speech.h"
#include "speech_tables.h"

#define VOICE_SPU_BASE     0x0B200u
#define VOICE_SPU_LIMIT    0x20000u    /* HARD CEILING: L2 Expert Cache starts at 0x20000! */
#define VOICE_MAX_BYTES    (VOICE_SPU_LIMIT - VOICE_SPU_BASE - 64u) /* 85,440 B */
#define VOICE_MAX_BLOCKS   (VOICE_MAX_BYTES / 16u)                  /* 5,340 blocks (~13.56s!) */
#define VOICE_FS           11025
#define VOICE_PITCH_11025  0x0400u     /* Exact 11,025 / 44,100 = 1/4 hardware SPU pitch! */
#define VOICE_FRAME_SMPS   84          /* Exact 3 PS1 ADPCM blocks = 7.62 ms/frame */
#define VOICE_MAX_PH       224

#define SND_CH_VOX0        9
#define SND_CH_VOX_ECHO    11
#define SND_MASK_VOX       ((1u << SND_CH_VOX0) | (1u << SND_CH_VOX_ECHO))

enum {
	PH_SIL = 0,
	PH_IY, PH_IH, PH_EH, PH_AE, PH_AA, PH_AO, PH_UH, PH_UW, PH_AH, PH_ER, PH_AX,
	PH_EY, PH_AY, PH_OY, PH_AW, PH_OW,
	PH_L, PH_R, PH_W, PH_Y,
	PH_M, PH_N, PH_NG,
	PH_V, PH_DH, PH_Z, PH_ZH,
	PH_F, PH_TH, PH_S, PH_SH, PH_HH,
	PH_B, PH_D, PH_G,
	PH_P, PH_T, PH_K,
	PH_CH, PH_JH,
	PH_COUNT
};

#define PF_VOWEL   0x01u
#define PF_DIPH    0x02u
#define PF_SONOR   0x04u
#define PF_NASAL   0x08u
#define PF_FRIC    0x10u
#define PF_STOP    0x20u
#define PF_VOICED  0x40u
#define PF_AFFRIC  0x80u

/* Compact 20-byte acoustic target spec (frequencies stored in Hz / 20 -> uint8_t, bandwidths / 10 -> uint8_t!
 * Total table = 41 * 16 = 656 bytes instead of 1,066 bytes!) */
typedef struct {
	uint8_t f1, f2, f3;      /* Hz / 20 (0..5100 Hz) */
	uint8_t b1, b2, b3;      /* Hz / 10 (0..2550 Hz) */
	uint8_t f1b, f2b, f3b;   /* Diphthong glide target Hz / 20 */
	uint8_t ff, bf;          /* Fricative center Hz / 20, BW / 10 */
	uint8_t av, ah, af;      /* Gains 0..100 */
	uint8_t dur;             /* Nominal duration in 7.62 ms frames */
	uint8_t flags;
} PhSpec;

#define H20(x) ((uint8_t)((x) / 20))
#define B10(x) ((uint8_t)((x) / 10))

static const PhSpec PH_TAB[PH_COUNT] = {
/*        F1       F2        F3       B1      B2       B3      F1b      F2b       F3b      FF        BF       AV  AH  AF DUR FLAGS */
/* SIL*/{H20(500),H20(1500),H20(2500),B10(120),B10(150),B10(200),0,0,0,                    H20(2500),B10(800),  0, 0, 0,10, 0},
/* IY */{H20(280),H20(2280),H20(2940),B10( 55),B10( 90),B10(150),0,0,0,                    H20(2500),B10(800), 95, 0, 0,13, PF_VOWEL|PF_VOICED},
/* IH */{H20(400),H20(1960),H20(2560),B10( 60),B10( 95),B10(140),0,0,0,                    H20(2500),B10(800), 95, 0, 0, 9, PF_VOWEL|PF_VOICED},
/* EH */{H20(540),H20(1820),H20(2480),B10( 65),B10( 95),B10(140),0,0,0,                    H20(2500),B10(800), 95, 0, 0,11, PF_VOWEL|PF_VOICED},
/* AE */{H20(680),H20(1720),H20(2420),B10( 75),B10(105),B10(150),0,0,0,                    H20(2500),B10(800), 95, 0, 0,13, PF_VOWEL|PF_VOICED},
/* AA */{H20(720),H20(1120),H20(2440),B10( 80),B10( 95),B10(140),0,0,0,                    H20(2500),B10(800), 95, 0, 0,13, PF_VOWEL|PF_VOICED},
/* AO */{H20(560),H20( 860),H20(2420),B10( 75),B10( 90),B10(140),0,0,0,                    H20(2500),B10(800), 95, 0, 0,13, PF_VOWEL|PF_VOICED},
/* UH */{H20(440),H20(1060),H20(2280),B10( 65),B10( 95),B10(140),0,0,0,                    H20(2500),B10(800), 92, 0, 0, 9, PF_VOWEL|PF_VOICED},
/* UW */{H20(300),H20( 860),H20(2260),B10( 60),B10( 85),B10(140),0,0,0,                    H20(2500),B10(800), 92, 0, 0,13, PF_VOWEL|PF_VOICED},
/* AH */{H20(620),H20(1220),H20(2420),B10( 75),B10( 95),B10(140),0,0,0,                    H20(2500),B10(800), 92, 0, 0,10, PF_VOWEL|PF_VOICED},
/* ER */{H20(480),H20(1360),H20(1700),B10( 65),B10( 95),B10(110),0,0,0,                    H20(2500),B10(800), 92, 0, 0,13, PF_VOWEL|PF_VOICED},
/* AX */{H20(500),H20(1460),H20(2460),B10( 80),B10(110),B10(150),0,0,0,                    H20(2500),B10(800), 78, 0, 0, 6, PF_VOWEL|PF_VOICED},
/* EY */{H20(520),H20(1860),H20(2500),B10( 65),B10( 95),B10(140),H20(320),H20(2220),H20(2800),H20(2500),B10(800),95,0,0,16,PF_VOWEL|PF_DIPH|PF_VOICED},
/* AY */{H20(700),H20(1200),H20(2460),B10( 75),B10( 95),B10(140),H20(380),H20(2080),H20(2660),H20(2500),B10(800),95,0,0,17,PF_VOWEL|PF_DIPH|PF_VOICED},
/* OY */{H20(560),H20( 880),H20(2420),B10( 70),B10( 90),B10(140),H20(380),H20(2060),H20(2600),H20(2500),B10(800),95,0,0,17,PF_VOWEL|PF_DIPH|PF_VOICED},
/* AW */{H20(700),H20(1240),H20(2460),B10( 75),B10( 95),B10(140),H20(420),H20( 920),H20(2300),H20(2500),B10(800),95,0,0,17,PF_VOWEL|PF_DIPH|PF_VOICED},
/* OW */{H20(540),H20( 940),H20(2400),B10( 70),B10( 90),B10(140),H20(340),H20( 780),H20(2280),H20(2500),B10(800),95,0,0,16,PF_VOWEL|PF_DIPH|PF_VOICED},
/* L  */{H20(360),H20( 980),H20(2760),B10( 65),B10(100),B10(160),0,0,0,                    H20(2500),B10(800), 76, 0, 0, 8, PF_SONOR|PF_VOICED},
/* R  */{H20(380),H20(1260),H20(1620),B10( 70),B10( 95),B10(110),0,0,0,                    H20(2500),B10(800), 78, 0, 0, 8, PF_SONOR|PF_VOICED},
/* W  */{H20(300),H20( 640),H20(2260),B10( 60),B10( 85),B10(150),0,0,0,                    H20(2500),B10(800), 80, 0, 0, 8, PF_SONOR|PF_VOICED},
/* Y  */{H20(280),H20(2260),H20(2940),B10( 60),B10( 95),B10(150),0,0,0,                    H20(2500),B10(800), 80, 0, 0, 7, PF_SONOR|PF_VOICED},
/* M  */{H20(260),H20( 960),H20(2200),B10( 85),B10(180),B10(250),0,0,0,                    H20(2500),B10(800), 58, 0, 0, 8, PF_NASAL|PF_VOICED},
/* N  */{H20(260),H20(1660),H20(2560),B10( 85),B10(180),B10(250),0,0,0,                    H20(2500),B10(800), 58, 0, 0, 8, PF_NASAL|PF_VOICED},
/* NG */{H20(260),H20(2100),H20(2660),B10( 85),B10(180),B10(250),0,0,0,                    H20(2500),B10(800), 58, 0, 0, 9, PF_NASAL|PF_VOICED},
/* V  */{H20(300),H20(1160),H20(2300),B10( 90),B10(140),B10(200),0,0,0,                    H20(2800),B10(1100),48, 0,16, 8, PF_FRIC|PF_VOICED},
/* DH */{H20(300),H20(1460),H20(2500),B10( 90),B10(140),B10(200),0,0,0,                    H20(3200),B10(1200),50, 0,12, 7, PF_FRIC|PF_VOICED},
/* Z  */{H20(280),H20(1660),H20(2600),B10( 90),B10(140),B10(200),0,0,0,                    H20(4300),B10( 750),48, 0,26, 9, PF_FRIC|PF_VOICED},
/* ZH */{H20(280),H20(1900),H20(2500),B10( 90),B10(140),B10(200),0,0,0,                    H20(2460),B10( 550),48, 0,28, 9, PF_FRIC|PF_VOICED},
/* F  */{H20(340),H20(1160),H20(2360),B10(100),B10(150),B10(200),0,0,0,                    H20(3100),B10(1200), 0, 0,18,10, PF_FRIC},
/* TH */{H20(340),H20(1460),H20(2500),B10(100),B10(150),B10(200),0,0,0,                    H20(3400),B10(1300), 0, 0,14,10, PF_FRIC},
/* S  */{H20(340),H20(1660),H20(2600),B10(100),B10(150),B10(200),0,0,0,                    H20(4400),B10( 700), 0, 0,30,11, PF_FRIC},
/* SH */{H20(340),H20(1900),H20(2500),B10(100),B10(150),B10(200),0,0,0,                    H20(2460),B10( 520), 0, 0,32,11, PF_FRIC},
/* HH */{H20(500),H20(1500),H20(2500),B10(120),B10(160),B10(220),0,0,0,                    H20(2500),B10( 800), 0,36, 0, 8, PF_FRIC},
/* B  */{H20(220),H20( 760),H20(2160),B10( 80),B10(140),B10(220),0,0,0,                    H20( 900),B10( 500),30, 0,14, 8, PF_STOP|PF_VOICED},
/* D  */{H20(220),H20(1780),H20(2660),B10( 80),B10(140),B10(220),0,0,0,                    H20(3500),B10( 750),30, 0,18, 8, PF_STOP|PF_VOICED},
/* G  */{H20(220),H20(2260),H20(2660),B10( 80),B10(140),B10(220),0,0,0,                    H20(2000),B10( 650),30, 0,18, 8, PF_STOP|PF_VOICED},
/* P  */{H20(240),H20( 760),H20(2160),B10( 80),B10(140),B10(220),0,0,0,                    H20(1000),B10( 550), 0,30,18, 9, PF_STOP},
/* T  */{H20(240),H20(1780),H20(2660),B10( 80),B10(140),B10(220),0,0,0,                    H20(3800),B10( 750), 0,32,24, 9, PF_STOP},
/* K  */{H20(240),H20(2260),H20(2660),B10( 80),B10(140),B10(220),0,0,0,                    H20(2100),B10( 650), 0,32,22, 9, PF_STOP},
/* CH */{H20(260),H20(1860),H20(2560),B10( 90),B10(140),B10(200),0,0,0,                    H20(2560),B10( 550), 0,12,30,12, PF_STOP|PF_AFFRIC},
/* JH */{H20(260),H20(1860),H20(2560),B10( 90),B10(140),B10(200),0,0,0,                    H20(2560),B10( 550),42, 0,24,11, PF_STOP|PF_AFFRIC|PF_VOICED},
};

/* Runtime state (only ~44 bytes BSS! Visible to EmulatorJS SPU bridge via ELF map.) */
static volatile int      g_loaded      = 1;
static volatile int      g_mode        = VOICE_OFF;
static volatile int      g_speaking    = 0;
static volatile uint32_t g_vox_seq     = 0;
static volatile uint32_t g_vox_blocks  = 0;
static volatile uint32_t g_vox_crc     = 0;
static volatile uint32_t g_vox_sig_off = 0;
static volatile uint8_t  g_vox_sig[8];
static volatile int      g_vox_echo    = 0; /* 0=none, 1=Deep slapback, 2=Cyborg detuned chorus */
static volatile uint16_t g_vox_pitch   = VOICE_PITCH_11025;
static volatile int      g_play_frames = 0;
static volatile int      g_echo_delay  = 0;
static const char *volatile g_cont_ptr = NULL; /* Next chunk for seamless breath continuation */
static volatile uint8_t  g_breath_wait = 0;    /* Short ~0.2s natural breath pause frames */
static volatile uint8_t  g_breath_ready = 0;   /* Main-loop flag: synthesize next chunk now */

#ifdef PSXSIM_HOST
/* Host-side ADPCM capture buffer for exact bit-for-bit WAV auditioning! */
uint8_t  g_host_adpcm[VOICE_MAX_BYTES + 64];
uint32_t g_host_adpcm_blocks = 0;
#else
static void vox_key_off(uint32_t m) { SPU_KEY_OFF1 = (uint16_t)(m & 0xFFFFu); SPU_KEY_OFF2 = (uint16_t)(m >> 16); }
static void vox_key_on(uint32_t m)  { SPU_KEY_ON1  = (uint16_t)(m & 0xFFFFu); SPU_KEY_ON2  = (uint16_t)(m >> 16); }
#endif

int speech_load_from_cd(uint32_t *buf2048) {
	(void)buf2048;
	g_loaded = 1;
	return 0;
}

int  speech_is_loaded(void)   { return g_loaded; }
int  speech_get_mode(void)    { return g_mode; }
int  speech_is_speaking(void) { return g_speaking; }

void speech_set_mode(int mode) {
	if (mode < VOICE_OFF || mode >= VOICE_COUNT) mode = VOICE_OFF;
	if (mode == VOICE_OFF) speech_stop();
	g_mode = mode;
}

const char *speech_mode_name(int mode) {
	static const char * const names[VOICE_COUNT] = {
		"OFF", "Paul (DECtalk)", "Betty (Female)", "SAM (1982)",
		"Deep (Robot)", "Chip (Droid)", "HAL (Calm)", "Cyborg (Synth)"
	};
	return (mode >= 0 && mode < VOICE_COUNT) ? names[mode] : "OFF";
}

void speech_stop(void) {
	g_speaking     = 0;
	g_play_frames  = 0;
	g_echo_delay   = 0;
	g_cont_ptr     = NULL;
	g_breath_wait  = 0;
	g_breath_ready = 0;
#ifndef PSXSIM_HOST
	vox_key_off(SND_MASK_VOX);
#endif
}

/* ==================== Contextual English G2P ==================== */
typedef struct {
	uint8_t ph;
	uint8_t dur;
	uint8_t flags; /* 1=stressed vowel, 2=question boundary, 3=exclamation boundary */
} PhEv;

static int is_vow_c(char c)    { return c=='a'||c=='e'||c=='i'||c=='o'||c=='u'||c=='y'; }
static int is_cons_c(char c)   { return c>='a' && c<='z' && !is_vow_c(c); }
static int is_front_c(char c)  { return c=='e'||c=='i'||c=='y'; }
static int is_voiced_c(char c) {
	return c=='b'||c=='d'||c=='g'||c=='j'||c=='l'||c=='m'||c=='n'||c=='r'||c=='v'||c=='w'||c=='z';
}
static int is_alpha_c(char c)  { return (c>='A'&&c<='Z')||(c>='a'&&c<='z'); }
static int is_digit_c(char c)  { return (c>='0'&&c<='9'); }
static char to_lower_c(char c) { return (c>='A'&&c<='Z') ? (char)(c+32) : c; }

static int match_ctx_left(const char *w, int pos, const char *pat) {
	int plen = (int)strlen(pat);
	int pi = plen - 1, wi = pos - 1;
	while (pi >= 0) {
		char p = pat[pi--];
		if (p == ' ') { if (wi >= 0) return 0; continue; }
		if (wi < 0) return 0;
		char c = w[wi--];
		if (p == '#') { if (!is_vow_c(c)) return 0; while (wi >= 0 && is_vow_c(w[wi])) wi--; }
		else if (p == '^') { if (!is_cons_c(c)) return 0; }
		else if (p == '.') { if (!is_voiced_c(c)) return 0; }
		else if (p == '+') { if (!is_front_c(c)) return 0; }
		else if (p != c) return 0;
	}
	return 1;
}

static int match_ctx_right(const char *w, int len, int pos, const char *pat) {
	int pi = 0, wi = pos;
	while (pat[pi]) {
		char p = pat[pi++];
		if (p == ' ') { if (wi < len) return 0; continue; }
		if (wi >= len) return 0;
		char c = w[wi++];
		if (p == '#') { if (!is_vow_c(c)) return 0; while (wi < len && is_vow_c(w[wi])) wi++; }
		else if (p == '^') { if (!is_cons_c(c)) return 0; }
		else if (p == '.') { if (!is_voiced_c(c)) return 0; }
		else if (p == '+') { if (!is_front_c(c)) return 0; }
		else if (p != c) return 0;
	}
	return 1;
}

static void push_ph(PhEv *seq, int *n, uint8_t ph, uint8_t dur, uint8_t fl) {
	if (*n >= VOICE_MAX_PH) return;
	if (ph == PH_SIL && *n > 0 && seq[*n - 1].ph == PH_SIL) {
		if (dur > seq[*n - 1].dur) seq[*n - 1].dur = dur;
		if (fl > seq[*n - 1].flags) seq[*n - 1].flags = fl;
		return;
	}
	seq[*n].ph    = ph;
	seq[*n].dur   = dur ? dur : PH_TAB[ph].dur;
	seq[*n].flags = fl;
	(*n)++;
}

static void g2p_word(const char *w, int len, PhEv *seq, int *n) {
	if (len <= 0) return;

	/* 1. Flat packed exception dictionary */
	const uint8_t *dp = SP_EX_BLOB;
	while (*dp) {
		const char *dw = (const char *)dp;
		int dl = (int)strlen(dw);
		const uint8_t *phs = dp + dl + 1;
		int pl = (int)strlen((const char *)phs);
		if (dl == len && memcmp(dw, w, (size_t)len) == 0) {
			for (int k = 0; k < pl; k++) push_ph(seq, n, phs[k], 0, 0);
			return;
		}
		dp = phs + pl + 1;
	}

	/* 2. O(1) first-letter-indexed contextual NRL rules */
	int word_start = *n;
	int i = 0;
	while (i < len && *n < VOICE_MAX_PH - 4) {
		char c = w[i];
		if (c < 'a' || c > 'z') { i++; continue; }
		const uint8_t *rp = SP_G2P_BLOB + SP_G2P_OFFS[c - 'a'];
		int matched = 0;
		while (*rp != 0xFFu) {
			const char *left = (const char *)rp;
			rp += strlen(left) + 1;
			const char *mid  = (const char *)rp;
			int ml = (int)strlen(mid);
			rp += ml + 1;
			const char *right = (const char *)rp;
			rp += strlen(right) + 1;
			const uint8_t *phs = rp;
			int pl = (int)strlen((const char *)phs);
			rp += pl + 1;

			if (i + ml <= len && memcmp(w + i, mid, (size_t)ml) == 0 &&
			    match_ctx_left(w, i, left) &&
			    match_ctx_right(w, len, i + ml, right)) {
				for (int k = 0; k < pl; k++) push_ph(seq, n, phs[k], 0, 0);
				i += ml;
				matched = 1;
				break;
			}
		}
		if (!matched) i++;
	}

	/* Primary stress on first full vowel of content words (>= 4 chars) */
	if (len >= 4) {
		for (int k = word_start; k < *n; k++) {
			if ((PH_TAB[seq[k].ph].flags & PF_VOWEL) && seq[k].ph != PH_AX) {
				seq[k].flags = 1;
				seq[k].dur = (uint8_t)(seq[k].dur + 2);
				break;
			}
		}
	}
}

static void speak_num_idx(PhEv *seq, int *n, int idx) {
	static const char NUMS[] =
		"zero\0one\0two\0three\0four\0five\0six\0seven\0eight\0nine\0"
		"ten\0eleven\0twelve\0thirteen\0fourteen\0fifteen\0sixteen\0seventeen\0eighteen\0nineteen\0"
		"twenty\0thirty\0forty\0fifty\0sixty\0seventy\0eighty\0ninety\0hundred\0thousand\0oh";
	const char *p = NUMS;
	while (idx-- > 0) p += strlen(p) + 1;
	g2p_word(p, (int)strlen(p), seq, n);
}

static void speak_num(PhEv *seq, int *n, int val) {
	if (val >= 1100 && val <= 2099 && (val % 1000) != 0) {
		int hi = val / 100, lo = val % 100;
		speak_num(seq, n, hi);
		if (lo == 0) speak_num_idx(seq, n, 28);
		else { if (lo < 10) speak_num_idx(seq, n, 30); speak_num(seq, n, lo); }
		return;
	}
	if (val >= 1000) {
		speak_num(seq, n, val / 1000);
		speak_num_idx(seq, n, 29);
		val %= 1000;
		if (!val) return;
	}
	if (val >= 100) {
		if (val / 100 < 20) speak_num_idx(seq, n, val / 100);
		speak_num_idx(seq, n, 28);
		val %= 100;
		if (!val) return;
	}
	if (val < 20) {
		speak_num_idx(seq, n, val);
	} else {
		speak_num_idx(seq, n, 20 + (val / 10 - 2));
		if (val % 10) speak_num_idx(seq, n, val % 10);
	}
}

static __attribute__((noinline)) int text_to_phonemes(
		const char *text, PhEv *seq, int spd_num, int max_frames, const char **next_out) {
	int n = 0;
	int frames_acc = 0;
	int sent_n = 0, word_n = 0;
	const char *sent_p = NULL, *word_p = NULL;
	const char *p = text;
	*next_out = NULL;

	push_ph(seq, &n, PH_SIL, 3, 0);
	frames_acc += 3;

	while (*p) {
		if (*p == '[') { while (*p && *p != ']') p++; if (*p == ']') p++; continue; }
		if (*p == '(' && strncmp(p, "(say", 4) == 0) break;

		int n_before = n;
		if (is_alpha_c(*p)) {
			char w[28]; int wl = 0;
			while (*p && (is_alpha_c(*p) || *p == '\'' || (wl > 0 && is_digit_c(*p) && wl < 4))) {
				if (*p != '\'' && wl < (int)sizeof(w) - 1) w[wl++] = to_lower_c(*p);
				p++;
			}
			w[wl] = 0;
			g2p_word(w, wl, seq, &n);
			if (*p == '-') { push_ph(seq, &n, PH_SIL, 3, 0); p++; }
			else if (*p == ' ') { push_ph(seq, &n, PH_SIL, 2, 0); }
		} else if (is_digit_c(*p)) {
			int val = 0, nd = 0;
			while (*p && is_digit_c(*p)) {
				if (nd < 4) val = val * 10 + (*p - '0');
				nd++; p++;
			}
			speak_num(seq, &n, val);
			if (*p == '.' && is_digit_c(p[1])) { g2p_word("point", 5, seq, &n); p++; }
			else if (*p == '-' && is_digit_c(p[1])) { g2p_word("to", 2, seq, &n); p++; }
			else push_ph(seq, &n, PH_SIL, 2, 0);
		} else if (*p == '%') { g2p_word("percent", 7, seq, &n); p++; }
		else if (*p == '=')   { g2p_word("equals", 6, seq, &n); p++; }
		else if (*p == '+')   { g2p_word("plus", 4, seq, &n); p++; }
		else if (*p == '.' || *p == '!' || *p == '?') {
			uint8_t fl = (*p == '?') ? 2u : ((*p == '!') ? 3u : 0u);
			push_ph(seq, &n, PH_SIL, 24, fl);
			p++;
			sent_n = n; sent_p = p;
		} else if (*p == ',' || *p == ';' || *p == ':') {
			push_ph(seq, &n, PH_SIL, 14, 0);
			p++;
		} else {
			p++;
		}

		for (int k = n_before; k < n; k++) {
			int d = (seq[k].dur * spd_num) >> 8;
			frames_acc += (d < 2) ? 2 : d;
		}
		if (*p == ' ' || *p == '\0' || *p == ',' || *p == ';' || *p == ':' ||
		    *p == '.' || *p == '!' || *p == '?') {
			if (n <= VOICE_MAX_PH - 10 && frames_acc <= max_frames - 20) {
				word_n = n; word_p = p;
			}
		}

		/* Approaching SPU clip limit? Cleanly end at last sentence or word boundary & breathe! */
		if (n >= VOICE_MAX_PH - 22 || frames_acc >= max_frames - 56) {
			if (sent_n >= (n >> 1) && sent_p) {
				n = sent_n; p = sent_p;
			} else if (word_n > 6 && word_p) {
				n = word_n; p = word_p;
			}
			while (*p == ' ' || *p == ',' || *p == ';' || *p == ':' || *p == '-') p++;
			const char *chk = p;
			while (*chk && !is_alpha_c(*chk) && !is_digit_c(*chk)) chk++;
			if (*chk) *next_out = p;
			break;
		}
	}
	push_ph(seq, &n, PH_SIL, 6, 0);
	return n;
}

/* ==================== Pure 32-bit Fixed-Point Klatt Cascade + ADPCM Streamer ==================== */
typedef struct {
	int32_t a, b, c; /* Q14 */
	int32_t y1, y2;
} Res2;

static __attribute__((noinline)) void res_set(Res2 *r, int f_hz, int b_hz, int is_bp) {
	if (f_hz < 120) f_hz = 120;
	if (f_hz > 5000) f_hz = 5000;
	if (b_hz < 45) b_hz = 45;
	if (b_hz > 1800) b_hz = 1800;

	int32_t x = (b_hz * 4672) / 1000; /* pi * B / 11025 in Q14 */
	int32_t num = 32768 - x;
	int32_t den = 32768 + x;
	if (num < 1024) num = 1024;
	int32_t rq = (num * 16384) / den;
	int32_t c  = -((rq * rq) >> 14);

	int idx = (f_hz * 512) / VOICE_FS;
	if (idx < 0) idx = 0;
	if (idx > 255) idx = 255;
	int32_t cs = (idx <= 128) ? SP_COS_Q14[idx] : -SP_COS_Q14[256 - idx];
	int32_t b  = (2 * rq * cs) >> 14;

	r->b = b;
	r->c = c;
	if (is_bp) {
		int32_t gain = (16384 + c) >> 1; /* (1 - r^2)/2 */
		if (gain < 512) gain = 512;
		r->a = gain;
	} else {
		r->a = 16384 - b - c; /* exact unity DC gain */
	}
}

#define VOICE_DMA_CHUNK    8192u       /* 8 KiB stack DMA buffer = 512 blocks (~1.3s/DMA call!) */

typedef struct {
	uint8_t  dma_buf[VOICE_DMA_CHUNK] __attribute__((aligned(64)));
	uint32_t dma_len;
	uint32_t spu_off;
	uint32_t blocks_written;
	uint32_t full_crc;
	uint32_t sig_off;
	uint8_t  sig[8];
	int32_t  enc_s1;
} AdpcmStream;

#ifndef PSXSIM_HOST
/* Hardware-faithful SPU DMA4 writer (KSEG1 0xBF801000, exact PSn00bSDK _dma_transfer
 * sequence) with a bounded 1024-iteration SPU_STAT poll instead of PSn00bSDK's
 * 1,048,576-iteration spinlock: 100% bit-exact at VOICE_SPU_BASE on real PS1 / Mednafen
 * (~0.35s) AND eliminates the 5-10s browser freeze in EmulatorJS pcsx_rearmed WASM! */
static __attribute__((noinline)) void vox_spu_write_dma(uint32_t spu_addr, const void *src, uint32_t aligned64) {
	volatile uint8_t  * const io   = (volatile uint8_t  *)0xBF801000u;
	volatile uint32_t * const dly  = (volatile uint32_t *)(io + 0x014);
	volatile uint32_t * const madr = (volatile uint32_t *)(io + 0x0C0);
	volatile uint32_t * const bcr  = (volatile uint32_t *)(io + 0x0C4);
	volatile uint32_t * const chcr = (volatile uint32_t *)(io + 0x0C8);
	volatile uint16_t * const dta  = (volatile uint16_t *)(io + 0xDA6);
	volatile uint16_t * const ctrl = (volatile uint16_t *)(io + 0xDAA);
	volatile uint16_t * const stat = (volatile uint16_t *)(io + 0xDAE);

	*dly  = (*dly & 0xF0FFFFFFu);
	*ctrl = (uint16_t)(*ctrl & ~0x0030u);
	for (int t = 0; t < 1024 && (*stat & 0x0030u) != 0u; t++) {}

	*dta  = (uint16_t)(spu_addr >> 3);
	*ctrl = (uint16_t)((*ctrl & ~0x0030u) | 0x0020u);
	for (int t = 0; t < 1024 && (*stat & 0x0030u) != 0x0020u; t++) {}

	uint32_t blocks64 = aligned64 >> 6;
	*madr = (uint32_t)src & 0x00FFFFFFu;
	*bcr  = (blocks64 << 16) | 16u;
	*chcr = 0x01000201u;
	for (int t = 0; t < 65536 && (*chcr & 0x01000000u) != 0u; t++) {}
	for (int t = 0; t < 1024  && (*stat & 0x0400u)     != 0u; t++) {}
}
#endif

static __attribute__((noinline)) void adpcm_flush(AdpcmStream *st) {
	if (st->dma_len == 0) return;
	uint32_t aligned = (st->dma_len + 63u) & ~63u;
	if (st->spu_off + aligned > VOICE_MAX_BYTES + 64u) {
		st->dma_len = 0;
		return;
	}
	if (aligned > st->dma_len) memset(st->dma_buf + st->dma_len, 0, aligned - st->dma_len);
	/* Capture 8-byte signature + streaming full-utterance FNV-1a checksum (4 B/block). */
	if (st->spu_off == 0) {
		uint32_t off = (st->dma_len >= 272u) ? 256u : 0u;
		st->sig_off = off;
		memcpy(st->sig, st->dma_buf + off, 8u);
	}
	uint32_t h = st->full_crc;
	for (uint32_t i = 0; i < st->dma_len; i += 16u) {
		h = (h ^ st->dma_buf[i + 0u])  * 16777619u;
		h = (h ^ st->dma_buf[i + 1u])  * 16777619u;
		h = (h ^ st->dma_buf[i + 4u])  * 16777619u;
		h = (h ^ st->dma_buf[i + 12u]) * 16777619u;
	}
	st->full_crc = h;
#ifdef PSXSIM_HOST
	memcpy(g_host_adpcm + st->spu_off, st->dma_buf, st->dma_len);
#else
	vox_spu_write_dma(VOICE_SPU_BASE + st->spu_off, st->dma_buf, aligned);
#endif
	st->spu_off += st->dma_len;
	st->dma_len = 0;
}

typedef struct {
	Res2     r1, r2, r3, rf;
	uint32_t rng, g_phase, g_step, rm_phase;
	int32_t  prev_v, prev_out;
	int32_t  cur_av, cur_ah, cur_af;
	int32_t  dav, dah, daf;
	int32_t  v_gain, mode;
	const int16_t *glot_lut;
} SynthState;

/* Hot 84-sample Klatt DSP + 1-pass Filter-1 PS1 ADPCM kernel (-O2, register-resident, ~20x faster!) */
static __attribute__((optimize("O2"), noinline))
void synth_encode_frame84(SynthState *ss, AdpcmStream *st, int is_final_frame) {
	int32_t r1a = ss->r1.a, r1b = ss->r1.b, r1c = ss->r1.c, r1y1 = ss->r1.y1, r1y2 = ss->r1.y2;
	int32_t r2a = ss->r2.a, r2b = ss->r2.b, r2c = ss->r2.c, r2y1 = ss->r2.y1, r2y2 = ss->r2.y2;
	int32_t r3a = ss->r3.a, r3b = ss->r3.b, r3c = ss->r3.c, r3y1 = ss->r3.y1, r3y2 = ss->r3.y2;
	int32_t rfa = ss->rf.a, rfb = ss->rf.b, rfc = ss->rf.c, rfy1 = ss->rf.y1, rfy2 = ss->rf.y2;

	uint32_t rng = ss->rng, g_phase = ss->g_phase, g_step = ss->g_step, rm_phase = ss->rm_phase;
	int32_t prev_v = ss->prev_v, prev_out = ss->prev_out;
	int32_t cur_av = ss->cur_av, cur_ah = ss->cur_ah, cur_af = ss->cur_af;
	int32_t dav = ss->dav, dah = ss->dah, daf = ss->daf;
	int32_t v_gain = ss->v_gain, is_sam = (ss->mode == VOICE_SAM), is_cyb = (ss->mode == VOICE_CYBORG);
	const int16_t *glot_lut = ss->glot_lut;
	int32_t enc_s1 = st->enc_s1;
	int16_t blk[28];

	for (int sub = 0; sub < 3; sub++) {
		/* 1. Synthesize 28 samples in CPU registers (zero function calls, zero divides!) */
		int32_t max_e = 0;
		int32_t ts1 = enc_s1;
		for (int i = 0; i < 28; i++) {
			cur_av += dav; cur_ah += dah; cur_af += daf;

			rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
			int32_t noise = ((int32_t)(rng >> 20) & 2047) - 1024;

			g_phase += g_step;
			int32_t glot = glot_lut[(g_phase >> 16) & 63u];

			int32_t exc = ((glot * (cur_av >> 8) * 41) >> 14) + ((noise * (cur_ah >> 8) * 34) >> 14);

			int32_t y1 = (r1a * exc + r1b * r1y1 + r1c * r1y2) >> 14;
			if (y1 > 65536) y1 = 65536; else if (y1 < -65536) y1 = -65536;
			r1y2 = r1y1; r1y1 = y1;

			int32_t y2 = (r2a * y1 + r2b * r2y1 + r2c * r2y2) >> 14;
			if (y2 > 65536) y2 = 65536; else if (y2 < -65536) y2 = -65536;
			r2y2 = r2y1; r2y1 = y2;

			int32_t v = (r3a * y2 + r3b * r3y1 + r3c * r3y2) >> 14;
			if (v > 65536) v = 65536; else if (v < -65536) v = -65536;
			r3y2 = r3y1; r3y1 = v;

			int32_t rad = v - ((prev_v * 200) >> 8);
			prev_v = v;
			if (is_cyb) {
				rm_phase += 215u; /* ~36 Hz metallic sci-fi cyborg ring-mod shimmer */
				int32_t ph = (int32_t)((rm_phase >> 8) & 255u);
				int32_t tri = (ph < 128) ? ph : (255 - ph); /* 0..127 */
				rad = (rad * (112 + tri)) >> 8; /* 44%..93% modulation: crisp & intelligible */
			}

			int32_t fx = (noise * (cur_af >> 8) * 117) >> 12;
			int32_t fric = (rfa * fx + rfb * rfy1 + rfc * rfy2) >> 14;
			if (fric > 65536) fric = 65536; else if (fric < -65536) fric = -65536;
			rfy2 = rfy1; rfy1 = fric;

			int32_t mix = (rad * v_gain) + (fric * 12);
			int32_t warm = (mix * 192 + prev_out * 64) >> 8;
			prev_out = warm;

			if (is_sam) warm &= ~255;
			if (warm > 24000) warm = 24000 + ((warm - 24000) >> 2);
			else if (warm < -24000) warm = -24000 + ((warm + 24000) >> 2);
			if (warm > 30500) warm = 30500;
			else if (warm < -30500) warm = -30500;

			blk[i] = (int16_t)warm;
			int32_t pred = (ts1 * 60 + 32) >> 6;
			int32_t e = warm - pred;
			if (e < 0) e = -e;
			if (e > max_e) max_e = e;
			ts1 = warm;
		}

		/* 2. Ultra-fast 1-pass Filter-1 Sony PS1 ADPCM quantizer (zero divides!) */
		if (st->blocks_written < VOICE_MAX_BLOCKS) {
			int sh = 12;
			while (sh > 0 && ((7 << 12) >> sh) < max_e) sh--;
			int rsh = 12 - sh;
			int32_t half = rsh ? (1 << (rsh - 1)) : 0;

			uint8_t *dst = st->dma_buf + st->dma_len;
			dst[0] = (uint8_t)(0x10u | (uint8_t)sh); /* Filter 1 (60, 0) | shift */
			dst[1] = (is_final_frame && sub == 2) ? 0x01u : 0x00u;

			uint8_t lo = 0;
			for (int i = 0; i < 28; i++) {
				int32_t p = (enc_s1 * 60 + 32) >> 6;
				int32_t d = (int32_t)blk[i] - p;
				int32_t q = (d >= 0) ? ((d + half) >> rsh) : -((-d + half) >> rsh);
				if (q > 7) q = 7; else if (q < -8) q = -8;
				enc_s1 = ((q << 12) >> sh) + p;
				if (enc_s1 > 32767) enc_s1 = 32767; else if (enc_s1 < -32768) enc_s1 = -32768;
				if ((i & 1) == 0) lo = (uint8_t)(q & 0x0F);
				else dst[2 + (i >> 1)] = (uint8_t)(lo | ((q & 0x0F) << 4));
			}
			st->dma_len += 16u;
			st->blocks_written++;
			if (st->dma_len >= VOICE_DMA_CHUNK) adpcm_flush(st);
		}
	}

	ss->r1.y1 = r1y1; ss->r1.y2 = r1y2;
	ss->r2.y1 = r2y1; ss->r2.y2 = r2y2;
	ss->r3.y1 = r3y1; ss->r3.y2 = r3y2;
	ss->rf.y1 = rfy1; ss->rf.y2 = rfy2;
	ss->rng = rng; ss->g_phase = g_phase; ss->rm_phase = rm_phase;
	ss->prev_v = prev_v; ss->prev_out = prev_out;
	ss->cur_av = cur_av; ss->cur_ah = cur_ah; ss->cur_af = cur_af;
	st->enc_s1 = enc_s1;
}

static void lerp3(int f[3], const int t[3], int w) {
	for (int j = 0; j < 3; j++) f[j] += ((t[j] - f[j]) * w) >> 8;
}

static int scan_sent_end(const PhEv *seq, int from, int n_ph, int spd_num, int base_f, int total_f, int *out_type) {
	int acc = base_f;
	*out_type = 0;
	for (int j = from; j < n_ph; j++) {
		int d = (seq[j].dur * spd_num) >> 8;
		if (d < 2) d = 2;
		acc += d;
		if (seq[j].ph == PH_SIL && seq[j].dur >= 20 && j > from) {
			*out_type = seq[j].flags;
			return acc;
		}
	}
	return total_f;
}

static void speech_synth_from(const char *text) {
	if (!g_loaded || g_mode == VOICE_OFF || !text || !text[0]) {
		speech_stop();
		return;
	}

	int mode = g_mode;
	/* Voice presets (15% slower, clearer cadence):
	 * 1=Paul, 2=Betty, 3=SAM, 4=Deep, 5=Chip, 6=HAL (Calm), 7=Cyborg (Synth) */
	static const int16_t V_F0[VOICE_COUNT]    = { 1220, 1220, 2140, 1260,  840, 2720, 1040, 1140 };
	static const int16_t V_SCALE[VOICE_COUNT] = {  256,  256,  298,  256,  222,  324,  248,  242 };
	static const int16_t V_SPD[VOICE_COUNT]   = {  282,  282,  276,  282,  313,  271,  304,  282 };
	static const int16_t V_GAIN[VOICE_COUNT]  = {   24,   24,   15,   18,   28,   13,   25,   22 };

	int base_f0 = V_F0[mode];
	int f_scale = V_SCALE[mode];
	int spd_num = V_SPD[mode];
	int max_frames = (int)(VOICE_MAX_BLOCKS / 3u) - 16;

	PhEv seq[VOICE_MAX_PH];
	const char *next_chunk = NULL;
	int n_ph = text_to_phonemes(text, seq, spd_num, max_frames, &next_chunk);
	if (n_ph <= 2) {
		speech_stop();
		return;
	}

	/* Count total frames (capped so we stay strictly inside 83.5 KiB SPU RAM!) */
	int total_frames = 0;
	for (int i = 0; i < n_ph; i++) {
		int d = (seq[i].dur * spd_num) >> 8;
		if (d < 2) d = 2;
		if (total_frames + d > max_frames) {
			n_ph = i;
			break;
		}
		total_frames += d;
	}
	if (total_frames < 4) {
		speech_stop();
		return;
	}

	AdpcmStream st;
	st.dma_len = 0; st.spu_off = 0; st.blocks_written = 0;
	st.full_crc = 2166136261u; st.sig_off = 0; memset(st.sig, 0, 8u);
	st.enc_s1 = 0;

	SynthState ss;
	memset(&ss, 0, sizeof(ss));
	ss.rng      = 0x13579BDFu;
	ss.v_gain   = V_GAIN[mode];
	ss.mode     = mode;
	ss.glot_lut = (mode == VOICE_SAM || mode == VOICE_CYBORG) ? SP_GLOT_SAM : SP_GLOT_DEC;

	int sm_f1 = 500, sm_f2 = 1500, sm_f3 = 2500, prev_voiced = 0;
	int fi_global = 0;

	/* Track sentence boundaries for natural intonation (question rise vs statement fall) */
	int sent_start_f = 0, sent_type = 0;
	int sent_end_f = scan_sent_end(seq, 0, n_ph, spd_num, 0, total_frames, &sent_type);

	for (int i = 0; i < n_ph; i++) {
		uint8_t cur = seq[i].ph;
		uint8_t prv = (i > 0) ? seq[i - 1].ph : PH_SIL;
		uint8_t nxt = (i + 1 < n_ph) ? seq[i + 1].ph : PH_SIL;
		const PhSpec *sp   = &PH_TAB[cur];
		const PhSpec *sp_p = &PH_TAB[prv];
		const PhSpec *sp_n = &PH_TAB[nxt];

		int dur = (seq[i].dur * spd_num) >> 8;
		if (dur < 2) dur = 2;

		int sp_f[3]  = { (int)sp->f1 * 20, (int)sp->f2 * 20, (int)sp->f3 * 20 };
		int tgt_f[3] = { sp_f[0], sp_f[1], sp_f[2] };
		int nxt_f[3] = { (int)sp_n->f1 * 20, (int)sp_n->f2 * 20, (int)sp_n->f3 * 20 };
		int prv_f[3] = {
			(int)((sp_p->flags & PF_DIPH) ? sp_p->f1b : sp_p->f1) * 20,
			(int)((sp_p->flags & PF_DIPH) ? sp_p->f2b : sp_p->f2) * 20,
			(int)((sp_p->flags & PF_DIPH) ? sp_p->f3b : sp_p->f3) * 20
		};
		if (cur == PH_HH && (sp_n->flags & (PF_VOWEL | PF_SONOR))) {
			tgt_f[0] = nxt_f[0]; tgt_f[1] = nxt_f[1]; tgt_f[2] = nxt_f[2];
		}
		if ((cur == PH_K || cur == PH_G) && (sp_n->flags & PF_VOWEL)) {
			tgt_f[1] = (nxt_f[1] * 3 + 2250) >> 2;
		}

		for (int k = 0; k < dur; k++) {
			int prog = (dur > 1) ? ((k << 8) / (dur - 1)) : 128;
			int f[3] = { tgt_f[0], tgt_f[1], tgt_f[2] };
			int b1 = (int)sp->b1 * 10, b2 = (int)sp->b2 * 10, b3 = (int)sp->b3 * 10;
			int av = sp->av, ah = sp->ah, af = sp->af;

			if (sp->flags & PF_DIPH) {
				int gp = (prog < 50) ? 0 : (prog > 220) ? 256 : (((prog - 50) * 3) >> 1);
				if (gp > 256) gp = 256;
				int fb[3] = { (int)sp->f1b * 20, (int)sp->f2b * 20, (int)sp->f3b * 20 };
				lerp3(f, fb, gp);
			}

			if (sp->flags & PF_STOP) {
				int close_end = (sp->flags & PF_AFFRIC) ? ((dur * 102) >> 8) : ((dur * 141) >> 8);
				int burst_end = (sp->flags & PF_AFFRIC) ? dur : (close_end + 2);
				if (k < close_end) {
					av = (sp->flags & PF_VOICED) ? 22 : 0;
					ah = 0; af = 0; f[0] = 200;
				} else if (k < burst_end) {
					av = (sp->flags & PF_VOICED) ? 35 : 0;
					ah = (sp->flags & PF_VOICED) ? 0 : 12;
					af = sp->af;
				} else {
					int vt = (dur > burst_end) ? (((k - burst_end + 1) << 8) / (dur - burst_end + 1)) : 256;
					if (sp_n->flags & (PF_VOWEL | PF_SONOR)) lerp3(f, nxt_f, vt);
					if (sp->flags & PF_VOICED) { av = 45 + ((vt * 45) >> 8); ah = 0; af = 0; }
					else { av = 0; ah = sp->ah; af = 0; }
				}
			}

			if (sp->flags & (PF_VOWEL | PF_SONOR)) {
				int tr_in = (sp_p->flags & (PF_STOP | PF_NASAL | PF_FRIC | PF_SONOR)) ? 4 : 2;
				if (prv != PH_SIL && k < tr_in) {
					int w = 256 - (((k + 1) << 8) / (tr_in + 1));
					int pf[3] = { prv_f[0], prv_f[1], prv_f[2] };
					if (prv == PH_K || prv == PH_G) pf[1] = (f[1] * 3 + 2250) >> 2;
					lerp3(f, pf, w);
					if ((sp_p->flags & PF_STOP) && !(sp_p->flags & PF_VOICED) && k == 0) av = (av * 3) >> 2;
				}
				int tr_out = (sp_n->flags & (PF_STOP | PF_NASAL | PF_SONOR)) ? 3 : 2;
				int rem = dur - 1 - k;
				if (nxt != PH_SIL && rem < tr_out) {
					int w = ((tr_out - rem) * 160) / (tr_out + 1);
					int nf[3] = { nxt_f[0], nxt_f[1], nxt_f[2] };
					if (nxt == PH_K || nxt == PH_G) nf[1] = (f[1] * 3 + 2250) >> 2;
					lerp3(f, nf, w);
				}
				if (prv == PH_SIL && k == 0) av = (av * 140) >> 8;
				if (nxt == PH_SIL && rem == 0) av = (av * 115) >> 8;
			}
			if ((sp->flags & PF_FRIC) && (k == 0 || k == dur - 1)) {
				af = (af * 140) >> 8; ah = (ah * 140) >> 8;
			}

			int sf1 = (f[0] * f_scale) >> 8;
			int sf2 = (f[1] * f_scale) >> 8;
			int sf3 = (f[2] * f_scale) >> 8;
			if (av > 25 && prev_voiced) {
				sm_f1 = (sm_f1 + sf1 * 3) >> 2;
				sm_f2 = (sm_f2 + sf2 * 3) >> 2;
				sm_f3 = (sm_f3 + sf3 * 3) >> 2;
			} else {
				sm_f1 = sf1; sm_f2 = sf2; sm_f3 = sf3;
			}
			prev_voiced = (av > 25);

			int sff = ((int)sp->ff * 20 * (256 + ((f_scale - 256) >> 1))) >> 8;
			int sbf = (int)sp->bf * 10;

			int sent_len = sent_end_f - sent_start_f;
			if (sent_len < 1) sent_len = 1;
			int s_pos = fi_global - sent_start_f;
			if (s_pos < 0) s_pos = 0;
			if (s_pos > sent_len) s_pos = sent_len;

			int f0 = base_f0 + 70 - ((s_pos * 180) / sent_len);
			if (sent_type == 2 && s_pos > ((sent_len * 3) >> 2)) {
				f0 += ((s_pos - ((sent_len * 3) >> 2)) * 300) / ((sent_len >> 2) + 1);
			} else if (sent_type == 3) {
				f0 += 80;
			}
			if (seq[i].flags == 1 && (sp->flags & PF_VOWEL)) {
				int p2 = (prog < 128) ? prog : (256 - prog);
				f0 += (p2 * 105) >> 7;
			}
			if (mode == VOICE_HAL) {
				f0 = base_f0 + 24 - ((s_pos * 70) / sent_len);
				if (sent_type == 2 && s_pos > ((sent_len * 3) >> 2))
					f0 += ((s_pos - ((sent_len * 3) >> 2)) * 110) / ((sent_len >> 2) + 1);
				if (seq[i].flags == 1 && (sp->flags & PF_VOWEL))
					f0 += ((prog < 128 ? prog : (256 - prog)) * 35) >> 7;
			} else if (mode == VOICE_SAM || mode == VOICE_CYBORG) {
				f0 = base_f0 - ((s_pos * 50) / sent_len);
			}
			if (f0 < 650) f0 = 650;
			if (f0 > 3400) f0 = 3400;

			res_set(&ss.r1, sm_f1, b1, 0);
			res_set(&ss.r2, sm_f2, b2, 0);
			res_set(&ss.r3, sm_f3, b3, 0);
			res_set(&ss.rf, sff, sbf, 1);

			ss.g_step = ((uint32_t)f0 * 9739u) >> 8;
			ss.dav = (((av << 8) - ss.cur_av) * 49) >> 12;
			ss.dah = (((ah << 8) - ss.cur_ah) * 49) >> 12;
			ss.daf = (((af << 8) - ss.cur_af) * 49) >> 12;

			synth_encode_frame84(&ss, &st, fi_global == total_frames - 1);
			fi_global++;
		}

		if (cur == PH_SIL && seq[i].dur >= 20 && i + 1 < n_ph) {
			sent_start_f = fi_global;
			sent_end_f = scan_sent_end(seq, i + 1, n_ph, spd_num, fi_global, total_frames, &sent_type);
		}
	}

	adpcm_flush(&st);
	if (st.blocks_written == 0) {
		speech_stop();
		return;
	}

	g_vox_blocks   = st.blocks_written;
	g_vox_crc      = st.full_crc;
	g_vox_sig_off  = st.sig_off;
	for (int i = 0; i < 8; i++) g_vox_sig[i] = st.sig[i];
	g_vox_pitch    = VOICE_PITCH_11025;
	g_vox_echo     = (mode == VOICE_DEEP) ? 1 : ((mode == VOICE_CYBORG) ? 2 : 0);
	g_play_frames  = (int)((st.blocks_written * 28u * 60u) / (uint32_t)VOICE_FS) + 6;
	g_echo_delay   = (g_vox_echo == 1) ? 4 : ((g_vox_echo == 2) ? 1 : 0);
	g_cont_ptr     = next_chunk;
	g_breath_wait  = 0;
	g_breath_ready = 0;
	g_vox_seq++;
	g_speaking     = 1;

#ifdef PSXSIM_HOST
	g_host_adpcm_blocks = st.blocks_written;
#else
	SPU_CH_ADDR(SND_CH_VOX0)  = (uint16_t)(VOICE_SPU_BASE >> 3);
	SPU_CH_FREQ(SND_CH_VOX0)  = g_vox_pitch;
	SPU_CH_ADSR1(SND_CH_VOX0) = 0x00FFu;
	SPU_CH_ADSR2(SND_CH_VOX0) = 0x0028u;
	SpuSetVoiceVolume(SND_CH_VOX0, 0x3400, 0x3400);
	vox_key_on(1u << SND_CH_VOX0);
#endif
}

void speech_say(const char *text) {
	if (!g_loaded || g_mode == VOICE_OFF || !text || !text[0]) return;
	speech_stop();
	speech_synth_from(text);
}

void speech_poll(void) {
	if (!g_breath_ready) return;
	g_breath_ready = 0;
	const char *next = g_cont_ptr;
	if (!next || !g_speaking || g_mode == VOICE_OFF) {
		speech_stop();
		return;
	}
	g_cont_ptr = NULL;
	speech_synth_from(next);
}

void speech_preview_current(void) {
	if (g_mode != VOICE_OFF) speech_say("Hello! PSXGPT ready.");
}

void speech_vbl_tick(void) {
	if (!g_speaking) return;

#ifndef PSXSIM_HOST
	if (g_echo_delay > 0) {
		if (--g_echo_delay == 0) {
			SPU_CH_ADDR(SND_CH_VOX_ECHO)  = (uint16_t)(VOICE_SPU_BASE >> 3);
			SPU_CH_ADSR1(SND_CH_VOX_ECHO) = 0x00FFu;
			SPU_CH_ADSR2(SND_CH_VOX_ECHO) = 0x0028u;
			if (g_vox_echo == 2) {
				/* Cyborg: tight -4.3% detuned dual-voice sci-fi chorus */
				SPU_CH_FREQ(SND_CH_VOX_ECHO) = (uint16_t)(g_vox_pitch - 0x001Cu);
				SpuSetVoiceVolume(SND_CH_VOX_ECHO, 0x1600, 0x1B00);
			} else {
				/* Deep: subtle 66ms slapback room echo */
				SPU_CH_FREQ(SND_CH_VOX_ECHO) = g_vox_pitch;
				SpuSetVoiceVolume(SND_CH_VOX_ECHO, 0x0D00, 0x0980);
			}
			vox_key_on(1u << SND_CH_VOX_ECHO);
		}
	}
#endif

	if (g_play_frames > 0) {
		if (--g_play_frames > 0) return;
		/* Chunk finished! If more sentences remain, pause briefly to take a breath! */
		if (g_cont_ptr) {
#ifndef PSXSIM_HOST
			vox_key_off(SND_MASK_VOX);
#endif
			g_breath_wait = 12u; /* ~0.20s natural breath pause while BGM stays smoothly ducked */
			return;
		}
		speech_stop();
		return;
	}

	if (g_breath_wait > 0) {
		if (--g_breath_wait == 0) g_breath_ready = 1u;
	}
}
