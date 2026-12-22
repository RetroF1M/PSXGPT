/* PSXGPT 3.0 - Dynamic CD-ROM Expert Loader + L2 Cache Orchestrator.
 *
 * Boots from SHARED.EMB (~528 KiB locked in Main RAM) + EXPERTS.IDX +
 * EXPERTS.PAK, then hot-swaps .qexpert cartridges (~855 KiB) into Main RAM
 * via either VRAM+SPU L2 Cache (~0.15s) or 64-sector CD-ROM stream (~2.9s).
 */
#ifndef PSXGPT_EXPERT_LOADER_H
#define PSXGPT_EXPERT_LOADER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EXPERT_MAX_DIR         640
#define EXPERT_RAM_CACHE       8
#define EXPERT_FLAG_RESIDENT_L2 0x01u
#define EXPERT_FLAG_MANUAL_ONLY 0x02u
#define EXPERT_FLAG_CLASSIC_EMB 0x04u

typedef struct {
    uint16_t id;
    uint16_t flags;
    uint32_t lba_off;
    uint32_t byte_size;
    uint32_t crc32;
    char     name[16];
    char     tag[16];
} ExpertDirEntry;

typedef void (*ExpertProgressFn)(const char *label, uint32_t done, uint32_t total);

/* Initialize CD-ROM, load SHARED.EMB, parse EXPERTS.IDX, and load E00. Returns 0 on success. */
int expert_init(ExpertProgressFn cb);

/* Switch active specialist to target_id (by ID, 0..EXPERT_MAX_DIR-1).
 * Sets *was_l2_hit = 1 if served from VRAM+SPU L2 Cache, 0 if streamed from CD (or 0.0s same-id).
 * Returns 0 on success. */
int expert_switch(int target_id, ExpertProgressFn cb, int *was_l2_hit);

int expert_count(void);
int expert_active_id(void);
const ExpertDirEntry *expert_info(int idx);
const ExpertDirEntry *expert_find_by_id(int id);
uint32_t expert_shared_bytes(void);
uint32_t expert_active_bytes(void);
int      expert_uses_classic_emb(void);

#ifdef __cplusplus
}
#endif

#endif
