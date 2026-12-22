/* PSXGPT 3.0 - Sony Memory Card (128 KiB, 1-block 8192 B save) driver.
 *
 * Uses PSn00bSDK BIOS APIs: InitCARD(1), StartCARD(), _bu_init(),
 * open(), read(), write(), erase(), close().
 * Never auto-writes every turn: reads on boot (configurable), writes only on
 * explicit memcard_save(slot).
 */
#ifndef PSXGPT_MEMCARD_H
#define PSXGPT_MEMCARD_H

#include <stdint.h>
#include "tools.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MC_FLAG_AUTOLOAD   0x01u
#define MC_FLAG_BGM        0x02u
#define MC_FLAG_SFX        0x04u
#define MC_FLAG_SLOT2       0x08u
#define MC_FLAG_HIDE_BADGE  0x10u
#define MC_FLAG_VOICE_SHIFT 5u
#define MC_FLAG_VOICE_MASK  0xE0u /* 3 bits: 0=OFF, 1=Paul..5=Chip, 6=HAL, 7=Cyborg */

#define MC_MAX_FACTS     16
#define MC_MAX_GALLERY   6
#define MC_GALLERY_OPS   34
#define MC_MAX_JUKEBOX   6
#define MC_JUKEBOX_NOTES 16

/* Initialize Memory Card state and store PAD buffers for safe BIOS IRQ handoff. */
void memcard_init(uint8_t *pad1, uint8_t *pad2);

/* Probe bu00: then bu10: on boot. Validates SC header + PM30 + CRC32.
 * If MC_FLAG_AUTOLOAD is enabled, activates loaded profile/facts/gallery.
 * Returns 0 if a valid save was found (and loaded if autoload=ON), -1 otherwise. */
int memcard_probe_and_autoload(void);

/* Write current 8192-byte save block to Slot 0 (bu00:) or Slot 1 (bu10:).
 * Returns 0 on success, negative on card/IO failure. */
int memcard_save(int slot);

/* Slot & autoload configuration */
int  memcard_has_save(void);
int  memcard_is_loaded(void);
int  memcard_get_slot(void);          /* 0 = Slot 1 (bu00:), 1 = Slot 2 (bu10:) */
void memcard_set_slot(int slot);
int  memcard_get_autoload(void);
void memcard_set_autoload(int on);
void memcard_set_audio_prefs(int bgm_on, int sfx_on);
int  memcard_get_saved_bgm(void);
int  memcard_get_saved_sfx(void);
int  memcard_get_show_badge(void);
void memcard_set_show_badge(int on);
int  memcard_get_saved_voice(void);
void memcard_set_voice_mode(int mode);

/* User profile & <mem> summary */
void memcard_set_user_name(const char *name);
const char *memcard_get_user_name(void);
void memcard_set_mem_summary(const char *summary);
const char *memcard_get_mem_summary(void);
uint32_t memcard_get_save_count(void);
void memcard_note_turn(int expert_id);

/* Personal Factbook Overlay (checked BEFORE 300K CD Wikipedia!) */
int memcard_fact_lookup(const char *nk, char *out, int outsz);
int memcard_fact_set(const char *key, const char *ans);
int memcard_fact_count(void);

/* 6-slot Permanent Saved Art Gallery (34 DrawOps per slot -> 512 B each) */
int memcard_gallery_save(const char *title, const DrawOp *ops, int n_ops);
int memcard_gallery_count(void);
int memcard_gallery_get(int idx, char *title_out, int tsz, DrawOp *ops_out, int max_ops);

/* 6-slot Permanent Saved Music Jukebox (72 B/slot inside McMetaProfile -> 0 extra MC blocks!) */
int memcard_jukebox_save(const char *title, int style, const uint16_t *freqs,
                         const uint8_t *durs, int n_notes);
int memcard_jukebox_count(void);
int memcard_jukebox_get(int idx, char *title_out, int tsz, int *style_out,
                        uint16_t *freqs_out, uint8_t *durs_out, int max_notes);
int memcard_jukebox_delete(int idx);

/* Rolling 1,280-byte plain-ASCII chat tail readable directly from .mcd on PC */
void memcard_append_chat(const char *line);

#ifdef __cplusplus
}
#endif

#endif
