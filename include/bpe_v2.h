/* PSXGPT 2.0 - Exact 4,096-token pure-ASCII BPE encoder & decoder for PS1. */
#ifndef PSXGPT_BPE_V2_H
#define PSXGPT_BPE_V2_H

#include <stdint.h>
#ifndef BPE_DYNAMIC_ONLY
#include "bpe_vocab_v2.h"
#else
#define BPE_VOCAB_SIZE 4096
#endif

#define TOK_UNK       0u
#define TOK_BOS       1u
#define TOK_EOS       2u
#define TOK_PAD       3u
#define TOK_USER      4u
#define TOK_ASSISTANT 5u
#define TOK_TOOL      6u
#define TOK_TOOL_END  7u

#define BPE_BIN_MAX   57344u /* 56 KiB (28 sectors): fits BPE31.BIN (57,232 B = 28 sectors) */

/* Hot-load a PSXB binary tokenizer table (BPE31.BIN or BPE25.BIN) from a persistent
 * caller-owned buffer. Verifies CRC32 and rebuilds the merge hash table in <1 ms.
 * Returns 0 on success. */
int bpe_load_bin(const uint8_t *buf, uint32_t size);

/* Encode ASCII text (including <user>, <assistant>, <tool>, </tool>, <eos> tags)
 * into BPE token IDs bit-exact with the active tokenizer JSON.
 * Returns number of tokens written (<= max_out). */
int bpe_encode(const char *text, uint32_t *out, int max_out);

/* Return static null-terminated piece string for token ID ("" if out of range). */
const char *bpe_piece(uint32_t id);

#endif
