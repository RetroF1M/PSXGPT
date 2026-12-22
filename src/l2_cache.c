/* PSXGPT 3.0 - VRAM (640 KiB) + SPU RAM (384 KiB) L2 Expert Cache. */
#pragma GCC optimize("Os")

#include <string.h>
#include <psxgpu.h>
#include <psxspu.h>

#include "l2_cache.h"
#include "psxq.h"

#define VRAM_STRIP_H   256
#define SPU_CHUNK_SIZE 65536u

static int      g_l2_valid = 0;
static int      g_l2_id    = -1;
static uint32_t g_l2_size  = 0;
static uint32_t g_l2_crc   = 0;

void l2_cache_init(void) {
    g_l2_valid = 0;
    g_l2_id = -1;
    g_l2_size = 0;
    g_l2_crc = 0;
}

int l2_cache_valid(void) { return g_l2_valid; }
int l2_cache_cached_id(void) { return g_l2_valid ? g_l2_id : -1; }
int l2_cache_has(int expert_id) {
    return g_l2_valid && (g_l2_id == expert_id);
}

static void vram_xfer(int write_mode, uint8_t *buf) {
    /* Region A: x=384..895 (w=512 halfwords = 1024 B/row), h=512 -> 512 KiB */
    uint32_t off = 0;
    for (int y = 0; y < 512; y += VRAM_STRIP_H) {
        RECT r = { 384, (int16_t)y, 512, VRAM_STRIP_H };
        DrawSync(0);
        if (write_mode) LoadImage(&r, (const uint32_t *)(buf + off));
        else            StoreImage(&r, (uint32_t *)(buf + off));
        DrawSync(0);
        off += 512u * 2u * (uint32_t)VRAM_STRIP_H;
    }
    /* Region B: x=896..1023 (w=128 halfwords = 256 B/row), h=512 -> 128 KiB */
    for (int y = 0; y < 512; y += VRAM_STRIP_H) {
        RECT r = { 896, (int16_t)y, 128, VRAM_STRIP_H };
        DrawSync(0);
        if (write_mode) LoadImage(&r, (const uint32_t *)(buf + off));
        else            StoreImage(&r, (uint32_t *)(buf + off));
        DrawSync(0);
        off += 128u * 2u * (uint32_t)VRAM_STRIP_H;
    }
}

static void spu_xfer(int write_mode, uint8_t *buf, uint32_t bytes) {
    uint32_t aligned = (bytes + 63u) & ~63u;
    SpuSetTransferMode(SPU_TRANSFER_BY_DMA);
    uint32_t done = 0;
    while (done < aligned) {
        uint32_t chunk = aligned - done;
        if (chunk > SPU_CHUNK_SIZE) chunk = SPU_CHUNK_SIZE;
        SpuSetTransferStartAddr(L2_SPU_ADDR + done);
        if (write_mode) SpuWrite((const uint32_t *)(buf + done), chunk);
        else            SpuRead((uint32_t *)(buf + done), chunk);
        SpuIsTransferCompleted(SPU_TRANSFER_WAIT);
        done += chunk;
    }
}

int l2_cache_store(int expert_id, const uint8_t *buf, uint32_t size, uint32_t crc32) {
    if (!buf || size <= L2_VRAM_BYTES || size > L2_MAX_BYTES) return -1;
    g_l2_valid = 0;

    /* Note: vram_xfer/spu_xfer read const buffer in write_mode=1 */
    vram_xfer(1, (uint8_t *)buf);
    uint32_t spu_rem = size - L2_VRAM_BYTES;
    spu_xfer(1, (uint8_t *)(buf + L2_VRAM_BYTES), spu_rem);

    g_l2_id = expert_id;
    g_l2_size = size;
    g_l2_crc = crc32;
    g_l2_valid = 1;
    return 0;
}

int l2_cache_restore(int expert_id, uint8_t *dst, uint32_t dst_cap,
                     uint32_t *out_size, uint32_t *out_crc) {
    if (!l2_cache_has(expert_id) || !dst) return -1;
    uint32_t spu_rem = g_l2_size - L2_VRAM_BYTES;
    uint32_t spu_aligned = (spu_rem + 63u) & ~63u;
    if (L2_VRAM_BYTES + spu_aligned > dst_cap) return -2;

    vram_xfer(0, dst);
    spu_xfer(0, dst + L2_VRAM_BYTES, spu_rem);

    uint32_t crc = psxq_crc32(dst, g_l2_size - 4u);
    if (crc != g_l2_crc) {
        g_l2_valid = 0;
        return -3;
    }
    if (out_size) *out_size = g_l2_size;
    if (out_crc)  *out_crc  = g_l2_crc;
    return 0;
}
