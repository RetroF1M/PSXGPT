/* PSXGPT 3.0 - PSXQ v2 zero-copy model format for retail PS1 (2 MiB RAM).
 *
 * Supports both monolithic .qmodel and split SHARED.EMB + .qexpert images.
 * Stores Q0.16 uint16 scales at 4-byte-aligned offsets directly inside the
 * resident image.
 */

#ifndef PSXGPT_PSXQ_H
#define PSXGPT_PSXQ_H

#include <stdint.h>

#define PSXQ_MAGIC           0x51585350u  /* 'PSXQ' */
#define PSXQ_VERSION         2u
#define PSXQ_SCALE_ONE       (1 << 16)    /* Q0.16 / Q16.16 */
#define PSXQ_FLAG_TRANSPOSED 1u           /* packed as [in, out] for sparse AXPY */

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t vocab, ctx, W, L, Hq, Dkv, F, clusters;
    uint32_t group_size, bits, n_tensors;
} PsxqHeader;

typedef struct {
    char name[28];
    uint32_t dims[4];          /* logical shape [out, in] even if TRANSPOSED */
    uint32_t ndims;
    uint32_t n_elems;
    uint32_t n_groups;         /* scales per logical row */
    uint32_t bits;             /* 4 or 8 */
    uint32_t flags;            /* PSXQ_FLAG_* */
    const uint16_t *scales;    /* Q0.16 unsigned, in-place in resident buffer */
    const uint8_t *packed;     /* nibbles or int8 bytes, in-place in buffer */
    uint32_t packed_len;
    uint32_t rows;             /* prod(dims[:-1]) */
} PsxqTensor;

#define PSXQ_MAX_TENSORS     64

typedef struct {
    PsxqHeader hdr;
    PsxqTensor tensors[PSXQ_MAX_TENSORS];
    uint32_t n_tensors;
} PsxqModel;

uint32_t psxq_crc32(const uint8_t *buf, uint32_t len);
int psxq_load(PsxqModel *m, const uint8_t *data, uint32_t size);
int psxq_load_nocrc(PsxqModel *m, const uint8_t *data, uint32_t size);
PsxqTensor *psxq_find(PsxqModel *m, const char *name);

static inline int32_t psxq_qval(const PsxqTensor *t, uint32_t i) {
    if (t->bits == 4) {
        uint32_t v = (t->packed[i >> 1] >> ((i & 1) * 4)) & 0xF;
        return ((int32_t)(v << 28)) >> 28;
    }
    return (int32_t)(int8_t)t->packed[i];
}

#endif
