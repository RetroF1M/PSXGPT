#ifndef PSXGPT_SPEECH_H
#define PSXGPT_SPEECH_H

#include <stdint.h>

/* PSXGPT v4.1 On-PS1 Live Coarticulating Klatt/DECtalk + SAM Speech Synthesizer.
 *
 * Synthesizes continuous 11,025 Hz formant speech (3-resonator Klatt cascade +
 * parallel fricative resonator + contextual NRL English G2P) directly on the
 * PS1 CPU, encodes it on-the-fly to Sony PS1 4-bit ADPCM, and streams it via
 * DMA into FREE SPU RAM 0x0B200..0x1FFF0 (83.5 KiB = up to ~13.5 seconds,
 * strictly < 0x20000; NEVER touches the 384 KiB SPU L2 Expert Cache!).
 * Hardware SPU Voice 9 (+ Voice 11 subtle slapback for Deep) plays the stream
 * asynchronously with 0% CPU load and automatic smooth BGM ducking.
 */

enum {
	VOICE_OFF    = 0, /* Default OFF (opt-in in Settings) */
	VOICE_PAUL   = 1, /* 1984 DECtalk Male ("Perfect Paul" / Moonbase Alpha) */
	VOICE_BETTY  = 2, /* 1984 DECtalk Female ("Beautiful Betty") */
	VOICE_SAM    = 3, /* 1982 C64/Atari SAM buzz-formant robot */
	VOICE_DEEP   = 4, /* Low giant robot (Deep bass + subtle room echo) */
	VOICE_CHIP   = 5, /* High retro droid */
	VOICE_HAL    = 6, /* Smooth, calm vintage sci-fi computer (HAL 9000 style) */
	VOICE_CYBORG = 7, /* Metallic ring-mod synth + dual-voice detuned chorus */
	VOICE_COUNT  = 8
};

/* Initializes speech engine (no CD bank needed; keeps boot signature compatible). */
int  speech_load_from_cd(uint32_t *buf2048);
int  speech_is_loaded(void);

/* Runtime voice preset control (0=OFF .. 7=Cyborg). */
void speech_set_mode(int mode);
int  speech_get_mode(void);
const char *speech_mode_name(int mode);

/* Speak English text asynchronously via hardware SPU Voice 9 (no-op if OFF).
 * Text pointer must remain valid while speaking so long replies (>13s) can
 * seamlessly pause to take a breath, refill SPU RAM, and continue speaking! */
void speech_say(const char *text);
/* Speak short greeting when cycling voices in Settings. */
void speech_preview_current(void);
/* Immediately halt speech (and any queued breath continuations). */
void speech_stop(void);
int  speech_is_speaking(void);

/* Called from main loop each frame (present()) to seamlessly synthesize the
 * next sentence chunk after a short breath pause (never blocks VSync BGM!). */
void speech_poll(void);

/* Called from sound_vbl_tick() inside 60 Hz hardware VSync ISR. */
void speech_vbl_tick(void);

#endif
