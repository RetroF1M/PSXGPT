/* PSXGPT 3.0 - Split SHARED.EMB + EXPERTS.PAK CD Loader & L2 Cache Orchestrator. */
#pragma GCC optimize("Os")

#include <string.h>
#include <psxcd.h>

#include "expert_loader.h"
#include "bpe_v2.h"
#include "infer.h"
#include "l2_cache.h"
#include "psxq.h"

#define SECTOR_SIZE      2048u
#define CD_CHUNK_SECS    128u
#define SHARED_EMB_MAX   (265u * SECTOR_SIZE)  /* 542,720 B (530 KiB; SHARED.EMB = 540,940 B) */
#define EXPERT_SLOT_MAX  (428u * SECTOR_SIZE)  /* 876,544 B (856 KiB; .qexpert = 875,556 B) */
#define PSXE_MAGIC       0x45585350u           /* 'PSXE' */

static uint8_t g_shared_emb[SHARED_EMB_MAX] __attribute__((aligned(64)));
static uint8_t g_active_expert[EXPERT_SLOT_MAX] __attribute__((aligned(64)));
#ifdef BPE_DYNAMIC_ONLY
static uint8_t g_bpe_buf[BPE_BIN_MAX] __attribute__((aligned(64)));
#endif

static ExpertDirEntry g_experts[EXPERT_RAM_CACHE];
static ExpertDirEntry g_scratch_entry;
static int      g_n_experts   = 0;
static int      g_n_cached    = 0;
static int      g_active_id   = -1;
static int      g_shared_lba  = -1;
static uint32_t g_shared_size = 0;
static uint32_t g_active_size = 0;
static uint32_t g_active_crc  = 0;
static int      g_pak_lba     = -1;
static int      g_idx_lba     = -1;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static int cd_read_stream(int start_lba, uint8_t *dst, uint32_t byte_size,
                          const char *label, ExpertProgressFn cb) {
    uint32_t total_secs = (byte_size + SECTOR_SIZE - 1u) / SECTOR_SIZE;
    uint32_t sec_done = 0;
    while (sec_done < total_secs) {
        uint32_t nsec = total_secs - sec_done;
        if (nsec > CD_CHUNK_SECS) nsec = CD_CHUNK_SECS;
        CdlLOC loc;
        CdIntToPos(start_lba + (int)sec_done, &loc);
        int ok = 0;
        for (int attempt = 0; attempt < 3; attempt++) {
            CdControlB(CdlSetloc, &loc, NULL);
            if (CdRead((uint8_t)nsec, (uint32_t *)(dst + sec_done * SECTOR_SIZE), CdlModeSpeed) &&
                CdReadSync(0, NULL) >= 0) {
                ok = 1;
                break;
            }
            CdControlB(CdlPause, NULL, NULL);
        }
        if (!ok) return -2;
        sec_done += nsec;
        if (cb) {
            uint32_t b = sec_done * SECTOR_SIZE;
            if (b > byte_size) b = byte_size;
            cb(label, b, byte_size);
        }
    }
    return 0;
}

int expert_init(ExpertProgressFn cb) {
    l2_cache_init();
    if (!CdInit()) return -1;

    CdlFILE f;
    if (!CdSearchFile(&f, "SHARED.EMB")) return -2;
    if (f.size <= 0 || (uint32_t)f.size > SHARED_EMB_MAX) return -3;
    g_shared_lba  = CdPosToInt(&f.pos);
    g_shared_size = (uint32_t)f.size;
    if (cd_read_stream(g_shared_lba, g_shared_emb, g_shared_size,
                       "Loading Shared Embeddings...", cb) != 0)
        return -4;
    if (infer_init_shared(g_shared_emb, g_shared_size) != 0)
        return -5;

#ifdef BPE_DYNAMIC_ONLY
    if (!CdSearchFile(&f, "BPE31.BIN") || f.size <= 0 || (uint32_t)f.size > BPE_BIN_MAX)
        return -15;
    if (cd_read_stream(CdPosToInt(&f.pos), g_bpe_buf, (uint32_t)f.size, "Loading BPE v3.1...", cb) != 0)
        return -13;
    if (bpe_load_bin(g_bpe_buf, (uint32_t)f.size) != 0) return -14;
#endif

    if (!CdSearchFile(&f, "EXPERTS.IDX")) return -6;
    if (f.size < 16) return -7;
    g_idx_lba = CdPosToInt(&f.pos);
    uint8_t idx_buf[SECTOR_SIZE] __attribute__((aligned(64)));
    uint32_t first_bytes = (uint32_t)f.size;
    if (first_bytes > sizeof(idx_buf)) first_bytes = sizeof(idx_buf);
    if (cd_read_stream(g_idx_lba, idx_buf, first_bytes, NULL, NULL) != 0)
        return -8;
    if (rd32(idx_buf) != PSXE_MAGIC) return -9;
    uint32_t nexp = rd32(idx_buf + 8);
    if (nexp == 0) return -10;
    if (nexp > EXPERT_MAX_DIR) nexp = EXPERT_MAX_DIR;
    g_n_experts = (int)nexp;
    g_n_cached  = (g_n_experts > EXPERT_RAM_CACHE) ? EXPERT_RAM_CACHE : g_n_experts;

    for (int i = 0; i < g_n_cached; i++) {
        const uint8_t *p = idx_buf + 16u + (uint32_t)i * 48u;
        ExpertDirEntry *e = &g_experts[i];
        e->id        = rd16(p + 0);
        e->flags     = rd16(p + 2);
        e->lba_off   = rd32(p + 4);
        e->byte_size = rd32(p + 8);
        e->crc32     = rd32(p + 12);
        memcpy(e->name, p + 16, 16);
        e->name[15] = 0;
        memcpy(e->tag, p + 32, 16);
        e->tag[15] = 0;
    }

    if (!CdSearchFile(&f, "EXPERTS.PAK")) return -11;
    g_pak_lba = CdPosToInt(&f.pos);

    g_active_id = -1;
    int hit = 0;
    if (expert_switch(0, cb, &hit) != 0) return -12;
    return 0;
}

static void decode_idx_entry(const uint8_t *p, ExpertDirEntry *e) {
    e->id        = rd16(p + 0);
    e->flags     = rd16(p + 2);
    e->lba_off   = rd32(p + 4);
    e->byte_size = rd32(p + 8);
    e->crc32     = rd32(p + 12);
    memcpy(e->name, p + 16, 16);
    e->name[15] = 0;
    memcpy(e->tag, p + 32, 16);
    e->tag[15] = 0;
}

const ExpertDirEntry *expert_find_by_id(int id) {
    for (int i = 0; i < g_n_cached; i++) {
        if ((int)g_experts[i].id == id) return &g_experts[i];
    }
    if (g_n_experts <= EXPERT_RAM_CACHE || g_idx_lba < 0) return NULL;
    uint8_t idx_buf[SECTOR_SIZE] __attribute__((aligned(64)));
    for (int idx = EXPERT_RAM_CACHE; idx < g_n_experts; ) {
        uint32_t off = 16u + (uint32_t)idx * 48u;
        int sec = (int)(off / SECTOR_SIZE);
        uint32_t in_sec = off % SECTOR_SIZE;
        if (cd_read_stream(g_idx_lba + sec, idx_buf, sizeof(idx_buf), NULL, NULL) != 0)
            return NULL;
        while (idx < g_n_experts && in_sec + 48u <= sizeof(idx_buf)) {
            decode_idx_entry(idx_buf + in_sec, &g_scratch_entry);
            if ((int)g_scratch_entry.id == id) return &g_scratch_entry;
            idx++;
            in_sec += 48u;
        }
    }
    return NULL;
}

int expert_switch(int target_id, ExpertProgressFn cb, int *was_l2_hit) {
    if (was_l2_hit) *was_l2_hit = 0;
    if (target_id == g_active_id && g_active_id >= 0) return 0;

    const ExpertDirEntry *target = expert_find_by_id(target_id);
    if (!target) return -1;
    if (target->byte_size < 64u || target->byte_size > EXPERT_SLOT_MAX) return -2;

    /* Preserve E00 in L2 cache whenever swapping away from it. */
    if (g_active_id >= 0) {
        if (g_active_id == 0 || !l2_cache_has(0)) {
            l2_cache_store(g_active_id, g_active_expert, g_active_size, g_active_crc);
        }
    }

    if (l2_cache_has(target_id)) {
        uint32_t rsz = 0, rcrc = 0;
        if (cb) cb("Warm Swap (L2 Cache)...", 1, 2);
        if (l2_cache_restore(target_id, g_active_expert, EXPERT_SLOT_MAX, &rsz, &rcrc) == 0 &&
            rsz == target->byte_size && rcrc == target->crc32 &&
            infer_bind_expert_verified(g_active_expert, rsz) == 0) {
            g_active_id   = target_id;
            g_active_size = rsz;
            g_active_crc  = rcrc;
            if (cb) cb("Warm Swap (L2 Cache)...", 2, 2);
            if (was_l2_hit) *was_l2_hit = 1;
            return 0;
        }
    }

    /* Cold CD-ROM stream */
    char lbl[40];
    strcpy(lbl, "Loading ");
    strncat(lbl, target->name, 20);
    strcat(lbl, "...");
    if (cd_read_stream(g_pak_lba + (int)target->lba_off, g_active_expert,
                       target->byte_size, lbl, cb) != 0)
        return -3;
    if (psxq_crc32(g_active_expert, target->byte_size - 4u) != target->crc32)
        return -4;
    if (infer_bind_expert_verified(g_active_expert, target->byte_size) != 0)
        return -5;

    g_active_id   = target_id;
    g_active_size = target->byte_size;
    g_active_crc  = target->crc32;
    return 0;
}

int expert_count(void) { return g_n_experts; }
int expert_active_id(void) { return g_active_id; }
const ExpertDirEntry *expert_info(int idx) {
    if (idx < 0 || idx >= g_n_cached) return NULL;
    return &g_experts[idx];
}
uint32_t expert_shared_bytes(void) { return g_shared_size; }
uint32_t expert_active_bytes(void) { return g_active_size; }
int      expert_uses_classic_emb(void) { return 0; }
