/* PSXQ v2 zero-copy loader - parses aligned resident .qmodel / .emb / .qexpert image in place. */

#include "psxq.h"
#include <string.h>

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t psxq_crc32(const uint8_t *buf, uint32_t len) {
    /* Bit-exact 16-entry nibble IEEE 802.3 CRC32 (64 B rodata), 4-byte unrolled for fast boot/L2 verify. */
    static const uint32_t nib[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };
    uint32_t crc = 0xFFFFFFFFu;
    while (len > 0u && (((uintptr_t)buf) & 3u) != 0u) {
        crc ^= *buf++;
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        len--;
    }
    const uint32_t *wp = (const uint32_t *)buf;
    while (len >= 4u) {
        uint32_t w = *wp++;
        crc ^= (w & 0xFFu);
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc ^= ((w >> 8) & 0xFFu);
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc ^= ((w >> 16) & 0xFFu);
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc ^= (w >> 24);
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        len -= 4u;
    }
    buf = (const uint8_t *)wp;
    while (len > 0u) {
        crc ^= *buf++;
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        crc = (crc >> 4) ^ nib[crc & 0x0Fu];
        len--;
    }
    return ~crc;
}

static int psxq_parse_header_and_tensors(PsxqModel *m, const uint8_t *data, uint32_t size, int check_crc) {
    if (size < 64) return -1;
    if (rd32(data) != PSXQ_MAGIC) return -2;
    uint32_t ver = rd32(data + 4);
    if (ver != PSXQ_VERSION) return -3;
    if (check_crc && psxq_crc32(data, size - 4) != rd32(data + size - 4))
        return -4;

    m->hdr.magic = PSXQ_MAGIC;
    m->hdr.version = ver;
    const uint8_t *p = data + 8;
    m->hdr.vocab      = rd32(p); p += 4;
    m->hdr.ctx        = rd32(p); p += 4;
    m->hdr.W          = rd32(p); p += 4;
    m->hdr.L          = rd32(p); p += 4;
    m->hdr.Hq         = rd32(p); p += 4;
    m->hdr.Dkv        = rd32(p); p += 4;
    m->hdr.F          = rd32(p); p += 4;
    m->hdr.clusters   = rd32(p); p += 4;
    m->hdr.group_size = rd32(p); p += 4;
    m->hdr.bits       = rd32(p); p += 4;
    m->hdr.n_tensors  = rd32(p); p += 4;

    m->n_tensors = 0;
    for (uint32_t ti = 0; ti < m->hdr.n_tensors && ti < PSXQ_MAX_TENSORS; ti++) {
        uint32_t off = (uint32_t)(p - data);
        off = (off + 3u) & ~3u;
        p = data + off;

        PsxqTensor *t = &m->tensors[m->n_tensors];
        uint32_t nl = *p++;
        if (nl >= sizeof(t->name)) return -5;
        memcpy(t->name, p, nl);
        t->name[nl] = 0;
        p += nl;

        t->ndims = *p++;
        t->bits  = *p++;
        t->flags = *p++;

        off = (uint32_t)(p - data);
        off = (off + 3u) & ~3u;
        p = data + off;

        t->n_elems = 1;
        t->rows = 1;
        for (uint32_t d = 0; d < t->ndims && d < 4; d++) {
            t->dims[d] = rd32(p); p += 4;
            t->n_elems *= t->dims[d];
        }
        for (uint32_t d = 0; d + 1 < t->ndims; d++)
            t->rows *= t->dims[d];

        t->n_groups = rd32(p); p += 4;
        uint32_t ns = rd32(p); p += 4;
        t->scales = (const uint16_t *)p;
        p += ns * 2u;

        off = (uint32_t)(p - data);
        off = (off + 3u) & ~3u;
        p = data + off;

        uint32_t dl = rd32(p); p += 4;
        t->packed = p;
        t->packed_len = dl;
        p += dl;

        off = (uint32_t)(p - data);
        off = (off + 3u) & ~3u;
        p = data + off;

        m->n_tensors++;
    }
    return 0;
}

int psxq_load(PsxqModel *m, const uint8_t *data, uint32_t size) {
    return psxq_parse_header_and_tensors(m, data, size, 1);
}

int psxq_load_nocrc(PsxqModel *m, const uint8_t *data, uint32_t size) {
    return psxq_parse_header_and_tensors(m, data, size, 0);
}

PsxqTensor *psxq_find(PsxqModel *m, const char *name) {
    for (uint32_t i = 0; i < m->n_tensors; i++)
        if (strcmp(m->tensors[i].name, name) == 0)
            return &m->tensors[i];
    return NULL;
}
