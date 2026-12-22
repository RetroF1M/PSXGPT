/* PSXGPT 3.5 SOUND engine - Hardware 60 Hz VSync-ISR SPU music + UI SFX + 4ch MOD BGM.
 *
 * SPU RAM layout:
 *   0x01010 .. 0x01AFF (~2.7 KiB): SOUND 3.0 waveform for PLAY_MUSIC / COMPOSE / UI SFX.
 *   0x01B00 .. 0x1FFFF (~121 KiB): Multi-instrument 4-channel ProTracker MOD ADPCM bank
 *                                  ("the void" by #wavemaker/centolos, ModArchive #132004).
 *   0x20000 .. 0x7FFFF (384 KiB):  L2 Expert Cache Part 2 (STRICTLY UNTOUCHED by sound.c!).
 */
#pragma GCC optimize("Os")

#include <string.h>
#include <psxcd.h>
#include <psxspu.h>
#include "sound.h"
#include "speech.h"

extern const uint8_t snd_data[];
extern const int      snd_data_len;

#define SND_SPURAM_ADDR 0x1010u  /* after psxspu's reserved first 4 KiB */
#define BGM_SPU_BASE    0x1B00u  /* start of MOD ADPCM bank (16-byte aligned) */
#define BGM_SPU_LIMIT   0x20000u /* HARD CEILING: L2 Expert Cache begins at 0x20000! */

#define SND_CH_MUSIC    0
#define SND_CH_SFX      1
#define SND_CH_HARM     2
#define SND_CH_BASS     3
#define SND_CH_PERC     4
#define SND_CH_BGM0     5        /* Voices 5, 6, 7, 8 dedicated to 4ch MOD BGM */
#define SND_MASK_MUSIC4 ((1u << SND_CH_MUSIC) | (1u << SND_CH_HARM) | (1u << SND_CH_BASS) | (1u << SND_CH_PERC))
#define SND_MASK_BGM4   (0x0Fu << SND_CH_BGM0)
#define SND_MAX_DUR     120

#define BGM_MAGIC        0x314D4250u /* 'PBM1' */
#define BGM_MAX_SAMPLES  16
#define BGM_MAX_ORDERS   128
#define BGM_MAX_PATTERNS 24
#define BGM_MAX_EFFECTS  64
#define BGM_PAT_MAX      4992

static volatile uint32_t g_frame;
static volatile int      g_ready;
static volatile int      g_sfx_on = 1;
static volatile int      g_bgm_on = 1;

/* Channel 0 + 2/3/4: Music / 4-Channel COMPOSE sequencer */
static volatile uint32_t g_next_frame;
static uint16_t          g_seq_freq[SND_MAX_NOTES];
static uint16_t          g_seq_dur[SND_MAX_NOTES];
static volatile int      g_seq_len;
static volatile int      g_seq_pos;
static volatile int      g_playing;
static volatile int      g_gap_frame;
static volatile int      g_play_delay;   /* pre-tune BGM fade-out + silence frames */
static volatile int      g_wait_speech;  /* 0=normal, 1=held until speech starts, 2=wait until speech ends */
static volatile int      g_defer_armed;  /* 1 while turn_run() is running with AI Voice ON */
static volatile int      g_play_style = -1;

/* Snapshot of last played tune for Memory Card Saved Music Jukebox */
static uint16_t          g_last_freq[SND_MAX_NOTES];
static uint8_t           g_last_dur[SND_MAX_NOTES];
static int               g_last_len   = 0;
static int               g_last_style = -1;

/* Channel 1: Tactile UI SFX mini-sequencer (up to 4 notes) */
static uint16_t          g_sfx_freq[4];
static uint16_t          g_sfx_dur[4];
static volatile int      g_sfx_len;
static volatile int      g_sfx_pos;
static volatile uint32_t g_sfx_next;
static volatile int      g_sfx_playing;

/* Channels 5..8: 4-Channel ProTracker MOD BGM Engine (loaded from BGM.BIN at boot) */
typedef struct {
	uint16_t spu_addr8; /* SPU RAM addr >> 3 */
	uint16_t n_blocks;  /* total 16-byte ADPCM blocks */
	uint8_t  vol;       /* default ProTracker volume 0..64 */
	int8_t   finetune;  /* -8..+7 */
	uint8_t  looped;    /* 1 if hardware-looped */
	uint8_t  lead_pad;  /* lead-in zero samples for 28-sample loop alignment */
} BgmSample;

typedef struct {
	uint16_t period;
	uint16_t porta_target;
	uint8_t  sample;       /* 1..16 (0 = none) */
	uint8_t  vol;          /* 0..64 */
	uint8_t  eff;
	uint8_t  param;
	uint8_t  porta_speed;
	uint8_t  vib_param;
	uint8_t  vib_pos;
	uint8_t  last_off;     /* effect 9xx memory */
} ModChan;

/* Standard ProTracker period table (48 notes: C-0..B-3, matches convert_mod_bgm.py) */
static const uint16_t PT_PERIODS[48] = {
	1712, 1616, 1525, 1440, 1357, 1281, 1209, 1141, 1077, 1017,  961,  907,
	 856,  808,  762,  720,  678,  640,  604,  570,  538,  508,  480,  453,
	 428,  404,  381,  360,  339,  320,  302,  285,  269,  254,  240,  226,
	 214,  202,  190,  180,  170,  160,  151,  143,  135,  127,  120,  113
};

static const uint8_t PT_SINE[32] = {
	  0,  24,  49,  74,  97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253,
	255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120,  97,  74,  49,  24
};

static BgmSample g_bgm_smps[BGM_MAX_SAMPLES];
static uint8_t   g_bgm_orders[BGM_MAX_ORDERS];
static uint16_t  g_bgm_pat_offs[BGM_MAX_PATTERNS];
static uint8_t   g_bgm_eff_tbl[BGM_MAX_EFFECTS * 2];
static uint8_t   g_bgm_pat_data[BGM_PAT_MAX];
static char      g_bgm_title[32];

static uint16_t  g_bgm_n_smp;
static uint16_t  g_bgm_song_len;
static uint16_t  g_bgm_n_pat;
static uint16_t  g_bgm_n_eff;
static uint16_t  g_bgm_pat_bytes;
static uint8_t   g_bgm_init_speed = 6;
static uint8_t   g_bgm_init_bpm   = 125;
static volatile int g_bgm_loaded  = 0;

static ModChan   g_mod_ch[4];
static uint8_t   g_mod_ord;
static uint8_t   g_mod_row;
static uint8_t   g_mod_tick;
static uint8_t   g_mod_speed;
static uint8_t   g_mod_bpm;
static uint8_t   g_mod_skip;
static uint16_t  g_mod_ptr;
static uint16_t  g_mod_tick_acc;
static volatile int      g_mod_active;
static volatile uint8_t  g_mod_fade;     /* 0..16 smooth fade-in/fade-out gain */
static volatile uint8_t  g_mod_fade_div; /* slows fade-in to ~0.5s (32 frames) */
static volatile uint8_t  g_vox_duck = 16;/* 16=100% BGM, 5=~31% BGM while AI Voice speaks */
static volatile uint8_t  g_vox_hold = 0; /* post-speech hold frames before BGM swells back */
static volatile uint32_t g_bgm_resume_at;

static inline void spu_key_off(uint32_t mask) {
	SPU_KEY_OFF1 = (uint16_t)(mask & 0xFFFFu);
	SPU_KEY_OFF2 = (uint16_t)(mask >> 16);
}

static inline void spu_key_on(uint32_t mask) {
	SPU_KEY_ON1 = (uint16_t)(mask & 0xFFFFu);
	SPU_KEY_ON2 = (uint16_t)(mask >> 16);
}

static uint16_t rd16_le(const uint8_t *p) {
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32_le(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int cd_read_sectors(int lba, int count, uint32_t *dst) {
	CdlLOC loc;
	CdIntToPos(lba, &loc);
	CdControlB(CdlSetloc, &loc, NULL);
	if (!CdRead((uint8_t)count, dst, CdlModeSpeed)) return -1;
	if (CdReadSync(0, NULL) < 0) return -2;
	return 0;
}

static void bgm_reset_song(void) {
	memset(g_mod_ch, 0, sizeof(g_mod_ch));
	g_mod_ord      = 0;
	g_mod_row      = 0;
	g_mod_tick     = 0;
	g_mod_speed    = g_bgm_init_speed ? g_bgm_init_speed : 6;
	g_mod_bpm      = g_bgm_init_bpm   ? g_bgm_init_bpm   : 125;
	g_mod_skip     = 0;
	g_mod_ptr      = (g_bgm_song_len > 0 && g_bgm_n_pat > 0)
	                 ? g_bgm_pat_offs[g_bgm_orders[0] % g_bgm_n_pat] : 0;
	g_mod_tick_acc = 0;
	g_mod_fade     = 0;
}

static void bgm_pause_duck(void) {
	if (g_ready) {
		for (int ch = 0; ch < 4; ch++) {
			SpuSetVoiceVolume(SND_CH_BGM0 + ch, 0, 0);
		}
		spu_key_off(SND_MASK_BGM4);
	}
	g_mod_active   = 0;
	g_mod_fade     = 0;
	g_mod_fade_div = 0;
}

/* Stream BGM.BIN from CD-ROM using caller's stack-local 8 KiB (4-sector) buffer (0 B BSS). */
static int bgm_load_from_cd(uint32_t *buf2048) {
	g_bgm_loaded = 0;
	g_bgm_title[0] = 0;

	CdlFILE f;
	if (!CdSearchFile(&f, "BGM.BIN")) return -1;
	if (f.size < 2048) return -2;
	int base_lba = CdPosToInt(&f.pos);

	/* Read first 4 sectors (8 KiB) in one burst: covers header + all of Section 1! */
	uint32_t first_secs = ((uint32_t)f.size + 2047u) >> 11;
	if (first_secs > 4u) first_secs = 4u;
	if (cd_read_sectors(base_lba, (int)first_secs, buf2048) != 0) return -3;
	const uint8_t *h = (const uint8_t *)buf2048;
	if (rd32_le(h + 0) != BGM_MAGIC) return -4;

	uint16_t n_smp     = rd16_le(h + 4);
	uint16_t song_len  = rd16_le(h + 6);
	uint16_t n_pat     = rd16_le(h + 8);
	uint16_t n_eff     = rd16_le(h + 10);
	uint16_t init_spd  = rd16_le(h + 12);
	uint16_t init_bpm  = rd16_le(h + 14);
	uint32_t pat_bytes = rd32_le(h + 16);
	uint32_t adpcm_sz  = rd32_le(h + 20);
	uint32_t adpcm_off = rd32_le(h + 24);
	uint32_t spu_base  = rd32_le(h + 28);

	/* Hard safety checks: never overflow RAM structs or SPU L2 Expert Cache (0x20000)! */
	if (n_smp == 0 || n_smp > BGM_MAX_SAMPLES) return -5;
	if (song_len == 0 || song_len > BGM_MAX_ORDERS) return -6;
	if (n_pat == 0 || n_pat > BGM_MAX_PATTERNS) return -7;
	if (n_eff > BGM_MAX_EFFECTS) return -8;
	if (pat_bytes == 0 || pat_bytes > BGM_PAT_MAX) return -9;
	if (spu_base < BGM_SPU_BASE || adpcm_sz == 0 ||
	    spu_base + adpcm_sz > BGM_SPU_LIMIT) return -10;
	if ((adpcm_off & 2047u) != 0u || adpcm_off + adpcm_sz > (uint32_t)f.size) return -11;

	memcpy(g_bgm_title, h + 32, 31);
	g_bgm_title[31] = 0;

	g_bgm_n_smp      = n_smp;
	g_bgm_song_len   = song_len;
	g_bgm_n_pat      = n_pat;
	g_bgm_n_eff      = n_eff;
	g_bgm_pat_bytes  = (uint16_t)pat_bytes;
	g_bgm_init_speed = (uint8_t)(init_spd ? init_spd : 6);
	g_bgm_init_bpm   = (uint8_t)(init_bpm ? init_bpm : 125);

	/* Copy sequential bytes from Section 1 (first 4 sectors already resident in buf2048!) */
	uint32_t buf_bytes = first_secs * 2048u;
	uint32_t cur_sec   = first_secs;
	uint32_t cur_pos   = 64u;
	const uint8_t *sb  = (const uint8_t *)buf2048;

	struct { uint8_t *dst; uint32_t len; } chunks[5] = {
		{ (uint8_t *)g_bgm_smps,     (uint32_t)n_smp * sizeof(BgmSample) },
		{ g_bgm_orders,              BGM_MAX_ORDERS },
		{ (uint8_t *)g_bgm_pat_offs, (uint32_t)n_pat * 2u },
		{ g_bgm_eff_tbl,             (uint32_t)n_eff * 2u },
		{ g_bgm_pat_data,            pat_bytes }
	};
	for (int ci = 0; ci < 5; ci++) {
		uint32_t rem = chunks[ci].len;
		uint8_t *out = chunks[ci].dst;
		while (rem > 0) {
			if (cur_pos >= buf_bytes) {
				if (cd_read_sectors(base_lba + (int)cur_sec, 1, buf2048) != 0)
					return -12;
				cur_sec++;
				buf_bytes = 2048u;
				cur_pos   = 0;
			}
			uint32_t avail = buf_bytes - cur_pos;
			uint32_t take  = (rem < avail) ? rem : avail;
			memcpy(out, sb + cur_pos, take);
			out     += take;
			cur_pos += take;
			rem     -= take;
		}
	}

	/* Stream Section 2 (PS1 SPU ADPCM bank) in fast 4-sector (8 KiB) bursts into SPU RAM! */
	uint32_t adpcm_sec = adpcm_off >> 11;
	uint32_t done = 0;
	SpuSetTransferMode(SPU_TRANSFER_BY_DMA);
	while (done < adpcm_sz) {
		uint32_t rem_bytes = adpcm_sz - done;
		uint32_t nsec = (rem_bytes + 2047u) >> 11;
		if (nsec > 4u) nsec = 4u;
		if (cd_read_sectors(base_lba + (int)adpcm_sec, (int)nsec, buf2048) != 0)
			return -13;
		uint32_t chunk = nsec * 2048u;
		if (chunk > rem_bytes) chunk = rem_bytes;
		uint32_t aligned = (chunk + 63u) & ~63u;
		if (spu_base + done + aligned > BGM_SPU_LIMIT) return -14;
		SpuSetTransferStartAddr(spu_base + done);
		SpuWrite(buf2048, aligned);
		SpuIsTransferCompleted(SPU_TRANSFER_WAIT);
		done      += chunk;
		adpcm_sec += nsec;
	}

	bgm_reset_song();
	g_bgm_loaded = 1;
	return 0;
}

void sound_init(void) {
	SpuInit();
	uint32_t buf[2048] __attribute__((aligned(64))); /* 8 KiB stack-local at boot: 0 B BSS */
	memset(buf, 0, 2816u);
	memcpy(buf, snd_data, snd_data_len < 2816 ? snd_data_len : 2816);
	SpuSetTransferMode(SPU_TRANSFER_BY_DMA);
	SpuSetTransferStartAddr(SND_SPURAM_ADDR);
	SpuWrite(buf, 2816u);
	SpuIsTransferCompleted(SPU_TRANSFER_WAIT);

	/* Load custom 4-channel MOD BGM into SPU RAM 0x01B00..0x0B17F (below L2 Cache!) */
	(void)bgm_load_from_cd(buf);
	/* Load 3-timbre DECtalk/SAM ADPCM voice bank into SPU RAM 0x0B200..0x1FFFF! */
	(void)speech_load_from_cd(buf);

	g_seq_len = 0;
	g_seq_pos = 0;
	g_playing = 0;
	g_gap_frame = 0;
	g_play_delay = 0;
	g_wait_speech = 0;
	g_sfx_len = 0;
	g_sfx_pos = 0;
	g_sfx_playing = 0;
	g_mod_active = 0;
	g_mod_fade = 0;
	g_mod_fade_div = 0;
	g_vox_duck = 16;
	g_vox_hold = 0;
	g_bgm_resume_at = g_frame + 50;
	g_bgm_on = 1;
	g_sfx_on = 1;
	g_ready = 1;
}

static void start_voice_raw(int ch, uint16_t freq_hz, int16_t vol, uint16_t adsr1, uint16_t adsr2) {
	if (freq_hz < 20) {
		spu_key_off(1u << ch);
		return;
	}
	if (freq_hz > 3200) freq_hz = 3200;
	uint32_t rate = (uint32_t)freq_hz * 200u;
	SpuSetVoicePitch(ch, getSPUSampleRate(rate));
	SpuSetVoiceStartAddr(ch, SND_SPURAM_ADDR);
	SpuSetVoiceVolume(ch, vol, vol);
	SPU_CH_ADSR1(ch) = adsr1;
	SPU_CH_ADSR2(ch) = adsr2;
	spu_key_on(1u << ch);
}

static void start_voice(int ch, uint16_t freq_hz, int16_t vol, uint16_t adsr1, uint16_t adsr2) {
	if (ch == SND_CH_SFX || g_playing) {
		if (!g_sfx_on) return;
	} else {
		if (!g_bgm_on) return;
	}
	start_voice_raw(ch, freq_hz, vol, adsr1, adsr2);
}

static uint16_t compose_harm_hz(int style, uint16_t f, int pos) {
	if (f < 20) return 0;
	switch (style) {
	case SND_STYLE_BOSS:
	case SND_STYLE_SAD:
	case SND_STYLE_ADVENTURE:
		return (uint16_t)((pos & 1) ? ((f * 3u) / 2u) : ((f * 6u) / 5u));
	case SND_STYLE_SPOOKY:
		return (uint16_t)((pos & 1) ? ((f * 8u) / 5u) : ((f * 45u) / 32u));
	case SND_STYLE_SCIFI:
		return (uint16_t)((pos & 1) ? (f * 2u) : ((f * 4u) / 3u));
	case SND_STYLE_JAZZ:
		return (uint16_t)((pos & 1) ? ((f * 6u) / 5u) : ((f * 9u) / 5u));
	default:
		return (uint16_t)((pos & 1) ? ((f * 3u) / 2u) : ((f * 5u) / 4u));
	}
}

static void start_music_note(uint16_t freq_hz, uint16_t dur_frames) {
	if (dur_frames < 1) dur_frames = 1;
	if (dur_frames > SND_MAX_DUR) dur_frames = SND_MAX_DUR;
	if (freq_hz >= 20) {
		uint32_t kon = 0;
		uint16_t f = (freq_hz > 3200) ? 3200 : freq_hz;
		SpuSetVoicePitch(SND_CH_MUSIC, getSPUSampleRate((uint32_t)f * 200u));
		SpuSetVoiceStartAddr(SND_CH_MUSIC, SND_SPURAM_ADDR);
		SpuSetVoiceVolume(SND_CH_MUSIC, 0x1500, 0x1500);
		SPU_CH_ADSR1(SND_CH_MUSIC) = 0x00ff;
		SPU_CH_ADSR2(SND_CH_MUSIC) = 0x0000;
		kon |= (1u << SND_CH_MUSIC);

		if (g_play_style >= 0) {
			uint16_t fh = compose_harm_hz(g_play_style, f, g_seq_pos);
			if (fh >= 20) {
				if (fh > 3200) fh = 3200;
				SpuSetVoicePitch(SND_CH_HARM, getSPUSampleRate((uint32_t)fh * 200u));
				SpuSetVoiceStartAddr(SND_CH_HARM, SND_SPURAM_ADDR);
				SpuSetVoiceVolume(SND_CH_HARM, 0x0900, 0x0900);
				SPU_CH_ADSR1(SND_CH_HARM) = 0x14ff;
				SPU_CH_ADSR2(SND_CH_HARM) = 0x0008;
				kon |= (1u << SND_CH_HARM);
			}
			if ((g_seq_pos & 1) == 0) {
				uint16_t fb = (uint16_t)(f >> 1);
				if (fb < 65) fb = (uint16_t)(fb << 1);
				if (fb > 3200) fb = 3200;
				SpuSetVoicePitch(SND_CH_BASS, getSPUSampleRate((uint32_t)fb * 200u));
				SpuSetVoiceStartAddr(SND_CH_BASS, SND_SPURAM_ADDR);
				SpuSetVoiceVolume(SND_CH_BASS, 0x0C80, 0x0C80);
				SPU_CH_ADSR1(SND_CH_BASS) = 0x08ff;
				SPU_CH_ADSR2(SND_CH_BASS) = 0x0006;
				kon |= (1u << SND_CH_BASS);
			}
			if (g_play_style != SND_STYLE_LULLABY && g_play_style != SND_STYLE_SAD) {
				uint16_t fp = (g_seq_pos & 1) ? 1480 : 196;
				if (g_play_style == SND_STYLE_BOSS || g_play_style == SND_STYLE_RETRO ||
				    (g_seq_pos & 1) == 0) {
					SpuSetVoicePitch(SND_CH_PERC, getSPUSampleRate((uint32_t)fp * 200u));
					SpuSetVoiceStartAddr(SND_CH_PERC, SND_SPURAM_ADDR);
					SpuSetVoiceVolume(SND_CH_PERC, 0x0680, 0x0680);
					SPU_CH_ADSR1(SND_CH_PERC) = 0x00df;
					SPU_CH_ADSR2(SND_CH_PERC) = 0x0000;
					kon |= (1u << SND_CH_PERC);
				}
			}
		}
		/* Single atomic KEY_ON for all active compose voices (zero KEY_OFF/KEY_ON race!) */
		spu_key_on(kon);
	}
	g_next_frame = g_frame + (uint32_t)dur_frames;
	g_playing = 1;
	g_gap_frame = 0;
}

static void play_seq_internal(int style, const uint16_t *freqs, const uint16_t *durs, int count) {
	if (!g_ready || !g_sfx_on || !freqs || !durs || count <= 0) return;
	if (count > SND_MAX_NOTES) count = SND_MAX_NOTES;
	speech_stop();
	g_playing = 0;
	g_wait_speech = (g_defer_armed && speech_get_mode() != VOICE_OFF) ? 1 : 0;
	spu_key_off(SND_MASK_MUSIC4);
	for (int i = 0; i < count; i++) {
		uint16_t d = durs[i] ? durs[i] : 8;
		if (d > SND_MAX_DUR) d = SND_MAX_DUR;
		g_seq_freq[i]  = freqs[i];
		g_seq_dur[i]   = d;
		g_last_freq[i] = freqs[i];
		g_last_dur[i]  = (uint8_t)d;
	}
	g_last_len   = count;
	g_last_style = style;
	g_play_style = style;
	g_seq_len = count;
	g_seq_pos = 0;
	g_gap_frame = 0;
	if (g_mod_active && g_bgm_on) {
		/* Smooth 16-frame BGM fade-out + 12-frame silence gap (~0.47s) before tune plays */
		g_play_delay = 28;
		g_playing = 1;
	} else {
		/* Always allow 2 VBlanks after KEY_OFF so SPU latches clean silence before note 0! */
		bgm_pause_duck();
		g_play_delay = 2;
		g_playing = 1;
	}
}

void sound_play_seq(const uint16_t *freqs, const uint16_t *durs, int count) {
	play_seq_internal(-1, freqs, durs, count);
}

void sound_play_compose(int style, const uint16_t *freqs, const uint16_t *durs, int count) {
	if (style < 0 || style > SND_STYLE_JAZZ) style = SND_STYLE_HAPPY;
	play_seq_internal(style, freqs, durs, count);
}

void sound_play(int freq_hz, int dur_frames) {
	uint16_t f = (uint16_t)(freq_hz < 0 ? 0 : (freq_hz > 3000 ? 3000 : freq_hz));
	uint16_t d = (uint16_t)(dur_frames < 1 ? 1 : (dur_frames > SND_MAX_DUR ? SND_MAX_DUR : dur_frames));
	sound_play_seq(&f, &d, 1);
}

void sound_sfx(int sfx_id) {
	if (!g_ready || !g_sfx_on) return;
	g_sfx_playing = 0;
	int n = 0;
	switch (sfx_id) {
	case SFX_MOVE:
		g_sfx_freq[0] = 740;  g_sfx_dur[0] = 2; n = 1;
		break;
	case SFX_TYPE:
		g_sfx_freq[0] = 1175; g_sfx_dur[0] = 2; n = 1;
		break;
	case SFX_DEL:
		g_sfx_freq[0] = 392;  g_sfx_dur[0] = 3; n = 1;
		break;
	case SFX_SEND:
		g_sfx_freq[0] = 587;  g_sfx_dur[0] = 3;
		g_sfx_freq[1] = 880;  g_sfx_dur[1] = 4; n = 2;
		break;
	case SFX_DONE:
		g_sfx_freq[0] = 659;  g_sfx_dur[0] = 4;
		g_sfx_freq[1] = 988;  g_sfx_dur[1] = 6; n = 2;
		break;
	case SFX_BOOT:
		g_sfx_freq[0] = 392;  g_sfx_dur[0] = 6;
		g_sfx_freq[1] = 523;  g_sfx_dur[1] = 6;
		g_sfx_freq[2] = 659;  g_sfx_dur[2] = 6;
		g_sfx_freq[3] = 1047; g_sfx_dur[3] = 14; n = 4;
		g_bgm_resume_at = g_frame + 48;
		break;
	case SFX_SWAP:
		g_sfx_freq[0] = 523;  g_sfx_dur[0] = 3;
		g_sfx_freq[1] = 784;  g_sfx_dur[1] = 5; n = 2;
		break;
	case SFX_SAVE:
		g_sfx_freq[0] = 523;  g_sfx_dur[0] = 4;
		g_sfx_freq[1] = 659;  g_sfx_dur[1] = 4;
		g_sfx_freq[2] = 1047; g_sfx_dur[2] = 8; n = 3;
		break;
	case SFX_TOK_TICK: {
		static const uint16_t ticks[4] = { 510, 555, 595, 535 };
		static uint8_t ti = 0;
		g_sfx_freq[0] = ticks[(ti++) & 3u];
		g_sfx_dur[0]  = 1;
		n = 1;
		break;
	}
	default:
		return;
	}
	g_sfx_len = n;
	g_sfx_pos = 0;
	{
		uint16_t vol = (sfx_id == SFX_TOK_TICK) ? 0x0780
		             : (sfx_id == SFX_MOVE)     ? 0x0780 : 0x0D00;
		start_voice(SND_CH_SFX, g_sfx_freq[0], vol, 0x00ff, 0x0000);
	}
	g_sfx_next = g_frame + g_sfx_dur[0];
	g_sfx_playing = 1;
}

void sound_set_sfx(int on) {
	g_sfx_on = on ? 1 : 0;
	if (!g_sfx_on && g_ready) {
		speech_stop();
		g_playing = 0;
		g_play_delay = 0;
		g_wait_speech = 0;
		g_sfx_playing = 0;
		spu_key_off(SND_MASK_MUSIC4 | (1u << SND_CH_SFX));
	}
}

int sound_is_sfx_on(void) { return g_sfx_on; }

void sound_set_mute(int mute) {
	sound_set_sfx(!mute);
	if (mute) sound_set_bgm(0);
}

int sound_is_muted(void) { return !g_sfx_on && !g_bgm_on; }

void sound_set_bgm(int on) {
	g_bgm_on = on ? 1 : 0;
	if (!g_bgm_on) {
		bgm_pause_duck();
	} else if (g_ready && !g_playing) {
		if (g_bgm_resume_at < g_frame) g_bgm_resume_at = g_frame;
	}
}

int sound_is_bgm_on(void) { return g_bgm_on; }
int sound_bgm_loaded(void) { return g_bgm_loaded; }
const char *sound_bgm_title(void) { return g_bgm_loaded ? g_bgm_title : ""; }
int sound_last_style(void) { return g_last_style; }

int sound_get_last_tune(int *style_out, uint16_t *freqs_out, uint8_t *durs_out, int max_notes) {
	if (g_last_len <= 0) return 0;
	if (style_out) *style_out = g_last_style;
	if (max_notes <= 0) return g_last_len;
	int n = g_last_len;
	if (n > max_notes) n = max_notes;
	if (freqs_out) memcpy(freqs_out, g_last_freq, (size_t)n * sizeof(uint16_t));
	if (durs_out)  memcpy(durs_out,  g_last_dur,  (size_t)n);
	return n;
}

const char *sound_style_name(int style) {
	static const char * const names[12] = {
		"happy", "fanfare", "victory", "boss", "lullaby", "chill",
		"sad", "spooky", "retro", "scifi", "adventure", "jazz"
	};
	if (style < 0 || style >= 12) return "chill";
	return names[style];
}

/* ===== 4-Channel ProTracker MOD SPU Engine (runs in 60 Hz VSync ISR) ===== */

static inline uint16_t mod_period_to_spu_pitch(int period) {
	if (period < 113) period = 113;
	if (period > 1712) period = 1712;
	/* PAL Amiga clock 3,546,895 Hz -> PS1 SPU pitch = (3546895 * 4096) / (44100 * period) */
	uint32_t p = (329435u + ((uint32_t)period >> 1)) / (uint32_t)period;
	if (p > 0x3FFFu) p = 0x3FFFu;
	return (uint16_t)p;
}

static inline void mod_apply_vol(int ch_idx, int vol64) {
	int v = (vol64 < 0) ? 0 : (vol64 > 64 ? 64 : vol64);
	int fade = (int)g_mod_fade; /* 0..16 */
	int duck = (int)g_vox_duck; /* 5..16 (31%..100% smooth voice ducking) */
	/* Warm cozy ambient mix: main ear 0x0880 @ vol=64, cross ear 44% (soft Amiga LRRL) */
	int main_v  = (v * fade * duck * 34) >> 8;
	int cross_v = (v * fade * duck * 15) >> 8;
	int voice = SND_CH_BGM0 + ch_idx;
	if (ch_idx == 0 || ch_idx == 3) {
		SpuSetVoiceVolume(voice, (int16_t)main_v, (int16_t)cross_v);
	} else {
		SpuSetVoiceVolume(voice, (int16_t)cross_v, (int16_t)main_v);
	}
}

static void mod_apply_vol_slide(ModChan *c, uint8_t p) {
	int up = p >> 4;
	int dn = p & 0x0F;
	int v = (int)c->vol + (up ? up : -dn);
	if (v < 0) v = 0;
	if (v > 64) v = 64;
	c->vol = (uint8_t)v;
}

static void mod_apply_tone_porta(ModChan *c) {
	if (c->porta_target == 0 || c->period == 0) return;
	int cur = (int)c->period;
	int tgt = (int)c->porta_target;
	int spd = (int)c->porta_speed;
	if (cur < tgt) {
		cur += spd;
		if (cur > tgt) cur = tgt;
	} else if (cur > tgt) {
		cur -= spd;
		if (cur < tgt) cur = tgt;
	}
	c->period = (uint16_t)cur;
}

static void mod_seek_pattern(uint8_t ord, uint8_t target_row) {
	if (g_bgm_song_len == 0 || g_bgm_n_pat == 0) return;
	g_mod_ord = (uint8_t)(ord % g_bgm_song_len);
	uint8_t pat = g_bgm_orders[g_mod_ord];
	if (pat >= g_bgm_n_pat) pat = 0;
	g_mod_ptr  = g_bgm_pat_offs[pat];
	g_mod_row  = 0;
	g_mod_skip = 0;

	/* Fast-forward packed row stream if Pattern Break requests row > 0 */
	while (g_mod_row < target_row && g_mod_row < 64 && g_mod_ptr < g_bgm_pat_bytes) {
		if (g_mod_skip > 0) {
			g_mod_skip--;
			g_mod_row++;
			continue;
		}
		while (g_mod_ptr < g_bgm_pat_bytes) {
			uint8_t b = g_bgm_pat_data[g_mod_ptr++];
			if (b < 0x40u) {
				g_mod_skip = b;
				break;
			} else if (b >= 0x80u) {
				if (b & 0x10u) g_mod_ptr++;
				if (b & 0x08u) g_mod_ptr++;
				if (b & 0x04u) g_mod_ptr++;
			}
		}
		g_mod_row++;
	}
}

static void mod_step_row(void) {
	uint8_t note_idx[4] = { 0, 0, 0, 0 };
	uint8_t smp_idx[4]  = { 0, 0, 0, 0 };
	uint8_t eff_cmd[4]  = { 0, 0, 0, 0 };
	uint8_t eff_prm[4]  = { 0, 0, 0, 0 };

	if (g_mod_skip > 0) {
		g_mod_skip--;
	} else {
		while (g_mod_ptr < g_bgm_pat_bytes) {
			uint8_t b = g_bgm_pat_data[g_mod_ptr++];
			if (b < 0x40u) {
				g_mod_skip = b;
				break;
			} else if (b < 0x80u) {
				int ch = (b >> 4) & 3;
				uint8_t ei = b & 0x0Fu;
				if (ei < g_bgm_n_eff) {
					eff_cmd[ch] = g_bgm_eff_tbl[ei * 2u];
					eff_prm[ch] = g_bgm_eff_tbl[ei * 2u + 1u];
				}
			} else {
				int ch = (b >> 5) & 3;
				if ((b & 0x10u) && g_mod_ptr < g_bgm_pat_bytes)
					note_idx[ch] = g_bgm_pat_data[g_mod_ptr++];
				if ((b & 0x08u) && g_mod_ptr < g_bgm_pat_bytes)
					smp_idx[ch]  = g_bgm_pat_data[g_mod_ptr++];
				if ((b & 0x04u) && g_mod_ptr < g_bgm_pat_bytes) {
					uint8_t ei = g_bgm_pat_data[g_mod_ptr++];
					if (ei < g_bgm_n_eff) {
						eff_cmd[ch] = g_bgm_eff_tbl[ei * 2u];
						eff_prm[ch] = g_bgm_eff_tbl[ei * 2u + 1u];
					}
				}
			}
		}
	}

	uint32_t key_on_mask = 0;
	int jump_ord = -1;
	int break_row = -1;

	for (int ch = 0; ch < 4; ch++) {
		ModChan *c = &g_mod_ch[ch];
		uint8_t ni = note_idx[ch];
		uint8_t si = smp_idx[ch];
		uint8_t ef = eff_cmd[ch];
		uint8_t pr = eff_prm[ch];
		c->eff   = ef;
		c->param = pr;

		if (si > 0 && si <= g_bgm_n_smp) {
			c->sample = si;
			c->vol    = g_bgm_smps[si - 1].vol;
		}

		uint16_t per = (ni > 0 && ni <= 48) ? PT_PERIODS[ni - 1] : 0;

		if (ef == 0x09u && pr != 0) {
			c->last_off = pr;
		}

		int is_porta = (ef == 0x03u || ef == 0x05u);
		if (ef == 0x03u && pr != 0) c->porta_speed = pr;
		if (ef == 0x04u) {
			if (pr & 0xF0u) c->vib_param = (uint8_t)((c->vib_param & 0x0Fu) | (pr & 0xF0u));
			if (pr & 0x0Fu) c->vib_param = (uint8_t)((c->vib_param & 0xF0u) | (pr & 0x0Fu));
		}

		int trigger = 0;
		if (per != 0) {
			if (is_porta) {
				c->porta_target = per;
			} else {
				c->period  = per;
				c->vib_pos = 0;
				trigger    = 1;
			}
		}

		/* Tick-0 effects */
		if (ef == 0x0Cu) {
			c->vol = (pr > 64u) ? 64u : pr;
		} else if (ef == 0x0Bu) {
			jump_ord = (int)pr;
		} else if (ef == 0x0Du) {
			break_row = (int)((pr >> 4) * 10u + (pr & 0x0Fu));
		} else if (ef == 0x0Fu) {
			if (pr > 0 && pr < 32u) g_mod_speed = pr;
			else if (pr >= 32u)     g_mod_bpm   = pr;
		} else if (ef == 0x0Eu) {
			uint8_t sub = pr >> 4;
			uint8_t val = pr & 0x0Fu;
			if (sub == 0x1u) {
				int np = (int)c->period - (int)val;
				c->period = (uint16_t)(np < 113 ? 113 : np);
			} else if (sub == 0x2u) {
				int np = (int)c->period + (int)val;
				c->period = (uint16_t)(np > 856 ? 856 : np);
			} else if (sub == 0xAu) {
				int nv = (int)c->vol + (int)val;
				c->vol = (uint8_t)(nv > 64 ? 64 : nv);
			} else if (sub == 0xBu) {
				int nv = (int)c->vol - (int)val;
				c->vol = (uint8_t)(nv < 0 ? 0 : nv);
			}
		}

		int voice = SND_CH_BGM0 + ch;
		if (trigger && c->sample > 0 && c->sample <= g_bgm_n_smp) {
			const BgmSample *s = &g_bgm_smps[c->sample - 1];
			uint16_t addr8 = s->spu_addr8;
			if (ef == 0x09u) {
				uint32_t smp_off = (uint32_t)c->last_off * 256u + (uint32_t)s->lead_pad;
				uint32_t blk = (smp_off + 14u) / 28u;
				if (blk >= (uint32_t)s->n_blocks) {
					blk = (s->n_blocks > 0) ? (uint32_t)(s->n_blocks - 1u) : 0u;
				}
				addr8 = (uint16_t)(addr8 + (uint16_t)(blk << 1));
			}
			SPU_CH_ADDR(voice)  = addr8;
			SPU_CH_ADSR1(voice) = 0x00FFu; /* instant attack, max sustain level */
			SPU_CH_ADSR2(voice) = 0x0028u; /* infinite sustain, crisp ~20ms exp release (RR=8) */
			SPU_CH_FREQ(voice)  = mod_period_to_spu_pitch((int)c->period);
			mod_apply_vol(ch, (int)c->vol);
			key_on_mask |= (1u << voice);
		} else if (c->period > 0) {
			SPU_CH_FREQ(voice) = mod_period_to_spu_pitch((int)c->period);
			mod_apply_vol(ch, (int)c->vol);
		}
	}

	if (key_on_mask) {
		spu_key_on(key_on_mask);
	}

	/* Advance pattern row / order */
	if (jump_ord >= 0 || break_row >= 0) {
		uint8_t next_ord = (jump_ord >= 0) ? (uint8_t)jump_ord : (uint8_t)(g_mod_ord + 1u);
		uint8_t next_row = (break_row >= 0 && break_row < 64) ? (uint8_t)break_row : 0u;
		mod_seek_pattern(next_ord, next_row);
	} else {
		g_mod_row++;
		if (g_mod_row >= 64u) {
			mod_seek_pattern((uint8_t)(g_mod_ord + 1u), 0u);
		}
	}
}

static void mod_step_tick(void) {
	if (g_mod_tick == 0) {
		mod_step_row();
	} else {
		for (int ch = 0; ch < 4; ch++) {
			ModChan *c = &g_mod_ch[ch];
			int voice = SND_CH_BGM0 + ch;
			int eff_period = (int)c->period;

			switch (c->eff) {
			case 0x01u: /* Portamento up */
				if (c->period > 0) {
					int np = (int)c->period - (int)c->param;
					c->period = (uint16_t)(np < 113 ? 113 : np);
					eff_period = (int)c->period;
				}
				break;
			case 0x02u: /* Portamento down */
				if (c->period > 0) {
					int np = (int)c->period + (int)c->param;
					c->period = (uint16_t)(np > 856 ? 856 : np);
					eff_period = (int)c->period;
				}
				break;
			case 0x03u: /* Tone portamento */
				mod_apply_tone_porta(c);
				eff_period = (int)c->period;
				break;
			case 0x04u: /* Vibrato */
			case 0x06u: { /* Vibrato + volume slide */
				int spd = c->vib_param >> 4;
				int dep = c->vib_param & 0x0F;
				int delta = ((int)PT_SINE[c->vib_pos & 31u] * dep) >> 7;
				eff_period = (c->vib_pos & 32u) ? (eff_period - delta) : (eff_period + delta);
				c->vib_pos = (uint8_t)((c->vib_pos + spd) & 63u);
				if (c->eff == 0x06u) mod_apply_vol_slide(c, c->param);
				break;
			}
			case 0x05u: /* Tone portamento + volume slide */
				mod_apply_tone_porta(c);
				eff_period = (int)c->period;
				mod_apply_vol_slide(c, c->param);
				break;
			case 0x0Au: /* Volume slide */
				mod_apply_vol_slide(c, c->param);
				break;
			case 0x0Eu: /* Note cut ECx */
				if ((c->param >> 4) == 0xCu && g_mod_tick == (c->param & 0x0Fu)) {
					c->vol = 0;
				}
				break;
			default:
				break;
			}

			if (c->period > 0) {
				SPU_CH_FREQ(voice) = mod_period_to_spu_pitch(eff_period);
				mod_apply_vol(ch, (int)c->vol);
			}
		}
	}

	g_mod_tick++;
	if (g_mod_tick >= g_mod_speed) {
		g_mod_tick = 0;
	}
}

void sound_vbl_tick(void) {
	g_frame++;
	if (!g_ready) return;

	/* Channels 9..11: On-PS1 DECtalk/SAM hardware speech synthesizer + smooth BGM ducking */
	speech_vbl_tick();
	{
		uint8_t prev_duck = g_vox_duck;
		if (speech_is_speaking()) {
			g_vox_hold = 20;
			if (g_vox_duck > 3u) g_vox_duck -= 2u;
			else if (g_vox_duck > 2u) g_vox_duck = 2u;
		} else if (g_vox_hold > 0) {
			g_vox_hold--;
		} else if (g_vox_duck < 16u && (g_frame & 1u) == 0u) {
			g_vox_duck++;
		}
		if (g_vox_duck != prev_duck && g_mod_active) {
			for (int ch = 0; ch < 4; ch++) {
				if (g_mod_ch[ch].period > 0) mod_apply_vol(ch, (int)g_mod_ch[ch].vol);
			}
		}
	}

	/* Channels 0 + 2/3/4: PLAY_MUSIC / 4ch COMPOSE sequencer at exact 60 Hz */
	if (g_playing) {
		if (g_wait_speech == 1) {
			/* Held cleanly while speech_say() synthesizes music announcement */
		} else if (g_wait_speech == 2) {
			if (!speech_is_speaking()) {
				g_wait_speech = 0;
				g_play_delay = 15; /* 0.25s clean breath after voice finishes before melody starts */
			}
		} else if (g_play_delay > 0) {
			g_play_delay--;
			if (g_play_delay == 0) {
				bgm_pause_duck();
				start_music_note(g_seq_freq[0], g_seq_dur[0]);
			}
		} else if (g_gap_frame) {
			g_gap_frame = 0;
			if (g_seq_pos < g_seq_len) {
				start_music_note(g_seq_freq[g_seq_pos], g_seq_dur[g_seq_pos]);
			} else {
				g_playing = 0;
				g_play_style = -1;
				g_bgm_resume_at = g_frame + 90; /* 1.5s clean silence before BGM fades back in */
			}
		} else if (g_frame >= g_next_frame) {
			spu_key_off(SND_MASK_MUSIC4);
			g_seq_pos++;
			if (g_seq_pos < g_seq_len) {
				g_gap_frame = 1;
			} else {
				g_playing = 0;
				g_play_style = -1;
				g_bgm_resume_at = g_frame + 90; /* 1.5s clean silence before BGM fades back in */
			}
		}
	}

	/* Channel 1: Tactile UI SFX sequencer at exact 60 Hz */
	if (g_sfx_playing && g_frame >= g_sfx_next) {
		spu_key_off(1u << SND_CH_SFX);
		g_sfx_pos++;
		if (g_sfx_pos < g_sfx_len) {
			start_voice(SND_CH_SFX, g_sfx_freq[g_sfx_pos], 0x0D00, 0x00ff, 0x0000);
			g_sfx_next = g_frame + g_sfx_dur[g_sfx_pos];
		} else {
			g_sfx_playing = 0;
		}
	}

	/* Channels 5..8: 4-Channel ProTracker MOD Lo-Fi BGM (auto-ducks during PLAY_MUSIC/COMPOSE) */
	if (g_playing && g_wait_speech == 0 && g_play_delay > 0 && g_mod_active) {
		/* Smooth 16-frame fade-out before composed tune starts */
		if (g_mod_fade > 0) {
			g_mod_fade--;
			for (int ch = 0; ch < 4; ch++) {
				if (g_mod_ch[ch].period > 0) mod_apply_vol(ch, (int)g_mod_ch[ch].vol);
			}
			if (g_mod_fade == 0) {
				bgm_pause_duck();
			} else {
				g_mod_tick_acc = (uint16_t)(g_mod_tick_acc + (uint16_t)g_mod_bpm * 2u);
				while (g_mod_tick_acc >= 300u) {
					g_mod_tick_acc = (uint16_t)(g_mod_tick_acc - 300u);
					mod_step_tick();
				}
			}
		} else {
			bgm_pause_duck();
		}
	} else if (g_bgm_loaded && g_bgm_on && (!g_playing || g_wait_speech != 0) && g_frame >= g_bgm_resume_at) {
		if (!g_mod_active) {
			g_mod_active   = 1;
			g_mod_fade     = 0;
			g_mod_fade_div = 0;
			g_mod_tick_acc = 0;
			/* Smoothly re-enter any active looped ambient pads from fade=0 */
			uint32_t re_mask = 0;
			for (int ch = 0; ch < 4; ch++) {
				ModChan *c = &g_mod_ch[ch];
				if (c->period > 0 && c->vol > 0 && c->sample > 0 && c->sample <= g_bgm_n_smp) {
					const BgmSample *s = &g_bgm_smps[c->sample - 1];
					if (s->looped) {
						int voice = SND_CH_BGM0 + ch;
						SPU_CH_ADDR(voice)  = s->spu_addr8;
						SPU_CH_ADSR1(voice) = 0x00FFu;
						SPU_CH_ADSR2(voice) = 0x0028u;
						SPU_CH_FREQ(voice)  = mod_period_to_spu_pitch((int)c->period);
						SpuSetVoiceVolume(voice, 0, 0);
						re_mask |= (1u << voice);
					}
				}
			}
			if (re_mask) spu_key_on(re_mask);
		}
		if (g_mod_fade < 16u) {
			g_mod_fade_div++;
			if (g_mod_fade_div >= 2u) { /* ~0.53s silky fade-in */
				g_mod_fade_div = 0;
				g_mod_fade++;
				for (int ch = 0; ch < 4; ch++) {
					if (g_mod_ch[ch].period > 0) mod_apply_vol(ch, (int)g_mod_ch[ch].vol);
				}
			}
		}
		/* Exact ProTracker timing on 60 Hz NTSC VBlank: tick rate = (BPM * 2) / 5 Hz */
		g_mod_tick_acc = (uint16_t)(g_mod_tick_acc + (uint16_t)g_mod_bpm * 2u);
		while (g_mod_tick_acc >= 300u) {
			g_mod_tick_acc = (uint16_t)(g_mod_tick_acc - 300u);
			mod_step_tick();
		}
	} else if (g_mod_active) {
		bgm_pause_duck();
	}
}

void sound_tick(void) {}
int sound_is_playing(void) { return g_playing; }
void sound_hold_music(int state) {
	if (state == 1) {
		g_defer_armed = 1;
		if (g_playing) {
			g_wait_speech = 1;
			g_play_delay = 18;
			spu_key_off(SND_MASK_MUSIC4);
		}
	} else if (state == 2) {
		g_defer_armed = 0;
		if (!g_playing) { g_wait_speech = 0; return; }
		g_wait_speech = speech_is_speaking() ? 2 : 0;
		if (!g_wait_speech && g_play_delay < 2) g_play_delay = 2;
	} else {
		g_defer_armed = 0;
		g_wait_speech = 0;
	}
}
