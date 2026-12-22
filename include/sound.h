#ifndef PSXG_SOUND_H
#define PSXG_SOUND_H

#include <stdint.h>

/* PSXGPT 3.5 SOUND engine - 4-Channel Hardware 60 Hz VSync-ISR SPU + 4ch MOD BGM.
 *
 * SPU RAM 0x01010..0x1FFFF (124 KiB) is strictly reserved for SOUND 3.0 +
 * multi-channel lo-fi SPU tracker BGM (never touches 0x20000+ L2 Expert Cache!).
 *
 * Channel 0:    Lead melody (PLAY_MUSIC & COMPOSE lead, true 60 Hz timing)
 * Channel 1:    Tactile UI SFX, boot, swap, & save chimes
 * Channel 2:    Harmony / Arpeggio voice (COMPOSE)
 * Channel 3:    Warm Bassline voice (COMPOSE)
 * Channel 4:    Soft Percussion / Shimmer Chime (COMPOSE)
 * Channels 5-8: 4-Channel ProTracker MOD Lo-Fi Ambient BGM (auto-ducks on tunes)
 */

#define SND_MAX_NOTES 16

enum {
	SFX_MOVE = 0,
	SFX_TYPE = 1,
	SFX_DEL  = 2,
	SFX_SEND = 3,
	SFX_DONE = 4,
	SFX_BOOT = 5,
	SFX_SWAP = 6,
	SFX_SAVE = 7,
	SFX_TOK_TICK = 8
};

enum {
	SND_STYLE_HAPPY = 0,
	SND_STYLE_FANFARE = 1,
	SND_STYLE_VICTORY = 2,
	SND_STYLE_BOSS = 3,
	SND_STYLE_LULLABY = 4,
	SND_STYLE_CHILL = 5,
	SND_STYLE_SAD = 6,
	SND_STYLE_SPOOKY = 7,
	SND_STYLE_RETRO = 8,
	SND_STYLE_SCIFI = 9,
	SND_STYLE_ADVENTURE = 10,
	SND_STYLE_JAZZ = 11
};

void sound_init(void);
void sound_play(int freq_hz, int dur_frames);
void sound_play_seq(const uint16_t *freqs, const uint16_t *durs, int count);
void sound_play_compose(int style, const uint16_t *freqs, const uint16_t *durs, int count);
void sound_sfx(int sfx_id);
void sound_vbl_tick(void);  /* called from hardware 60 Hz VSyncCallback ISR! */
void sound_tick(void);      /* compatibility no-op */
int  sound_is_playing(void);
void sound_hold_music(int state); /* 0=run, 1=arm defer before turn/speech, 2=play 0.25s after speech ends */
void sound_set_mute(int mute);
int  sound_is_muted(void);
void sound_set_bgm(int on);
int  sound_is_bgm_on(void);
int  sound_bgm_loaded(void);
const char *sound_bgm_title(void);
int  sound_last_style(void);
int  sound_get_last_tune(int *style_out, uint16_t *freqs_out, uint8_t *durs_out, int max_notes);
const char *sound_style_name(int style);
void sound_set_sfx(int on);
int  sound_is_sfx_on(void);

#endif
