/* PSXGPT 3.0 - On-console L2 Expert Cache (640 KiB VRAM + 384 KiB SPU RAM).
 *
 * Stores one complete ~855 KiB .qexpert binary entirely in unused PS1 hardware
 * memory (VRAM x=384..1023, y=0..511 + SPU RAM 0x20000..0x7FFFF), enabling
 * ~0.15s warm expert swaps with ZERO CD-ROM spin-up and bit-exact CRC32 check.
 */
#ifndef PSXGPT_L2_CACHE_H
#define PSXGPT_L2_CACHE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define L2_VRAM_BYTES (655360u)  /* 640 KiB: (384..895,0..511) + (896..1023,0..511) */
#define L2_SPU_ADDR   (0x20000u) /* Leaves 0x01010..0x1FFFF (124 KiB) for SOUND 3.0 */
#define L2_SPU_BYTES  (393216u)  /* 384 KiB */
#define L2_MAX_BYTES  (L2_VRAM_BYTES + L2_SPU_BYTES) /* 1,048,576 B = 1,024 KiB */

void l2_cache_init(void);
int  l2_cache_valid(void);
int  l2_cache_cached_id(void);
int  l2_cache_has(int expert_id);

/* Copy expert binary from Main RAM into VRAM + SPU RAM. Returns 0 on success. */
int  l2_cache_store(int expert_id, const uint8_t *buf, uint32_t size, uint32_t crc32);

/* Restore expert binary from VRAM + SPU RAM into dst (must have size rounded up to 64 B).
 * Verifies CRC32 against stored crc32. Returns 0 on success, -1 on miss/CRC error. */
int  l2_cache_restore(int expert_id, uint8_t *dst, uint32_t dst_cap,
                      uint32_t *out_size, uint32_t *out_crc);

#ifdef __cplusplus
}
#endif

#endif
