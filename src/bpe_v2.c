/* PSXGPT 2.0 - Exact 4,096-token pure-ASCII BPE encoder & decoder.
 * Matches training/train_bpe_v2.py (SPLIT_PATTERN + HF BPE merge order) bit-for-bit.
 */
#if defined(__GNUC__) && !defined(PSXSIM_HOST)
#pragma GCC optimize("Os")
#endif

#include "bpe_v2.h"
#include "psxq.h"
#include <string.h>

#define PSXB_MAGIC 0x42585350u /* 'PSXB' */
#define PSXB_VER   1u

/* Active tokenizer tables: default to static bpe_vocab_v2 when compiled in,
 * or hot-swapped via bpe_load_bin() (BPE31.BIN <-> BPE25.BIN). */
#ifndef BPE_DYNAMIC_ONLY
static uint32_t        g_bpe_vocab_size = BPE_VOCAB_SIZE;
static uint32_t        g_bpe_num_merges = BPE_NUM_MERGES;
static const uint16_t *g_bpe_ascii_id   = bpe_ascii_id;
static const uint16_t *g_bpe_merge_a    = bpe_merge_a;
static const uint16_t *g_bpe_merge_b    = bpe_merge_b;
static const uint16_t *g_bpe_merge_out  = bpe_merge_out;
static const uint16_t *g_bpe_off        = bpe_off;
static const char     *g_bpe_pool       = bpe_pool;
#else
static uint32_t        g_bpe_vocab_size = 0;
static uint32_t        g_bpe_num_merges = 0;
static const uint16_t *g_bpe_ascii_id   = NULL;
static const uint16_t *g_bpe_merge_a    = NULL;
static const uint16_t *g_bpe_merge_b    = NULL;
static const uint16_t *g_bpe_merge_out  = NULL;
static const uint16_t *g_bpe_off        = NULL;
static const char     *g_bpe_pool       = NULL;
#endif

static uint32_t bpe_rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int is_ascii_alpha_apos(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '\'';
}

static int is_ascii_digit(unsigned char c) {
    return (c >= '0' && c <= '9');
}

static int is_ascii_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int is_punct_class(unsigned char c) {
    if (c == 0) return 0;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return 0;
    if (c >= '0' && c <= '9') return 0;
    if (is_ascii_space(c)) return 0;
    if (c == '<' || c == '>') return 0;
    return 1;
}

static int match_special(const char *s, uint32_t *tid_out) {
    static const char * const tags[8] = {
        "<unk>", "<bos>", "<eos>", "<pad>",
        "<user>", "<assistant>", "<tool>", "</tool>"
    };
    static const uint8_t lens[8] = { 5, 5, 5, 5, 6, 11, 6, 7 };
    if (s[0] != '<') return 0;
    for (int i = 0; i < 8; i++) {
        if (strncmp(s, tags[i], lens[i]) == 0) {
            *tid_out = (uint32_t)i;
            return (int)lens[i];
        }
    }
    return 0;
}

/* 4192-slot open-address merge hash table (8.19 KiB BSS, ~95% load for 3992 merges) */
#define BPE_HT_SIZE  4192u
#define BPE_HT_EMPTY 0xFFFFu

static uint16_t g_ht_rank[BPE_HT_SIZE];
static int      g_ht_ready = 0;

int bpe_load_bin(const uint8_t *buf, uint32_t size) {
    if (!buf || size < 36u) return -1;
    if (bpe_rd_u32(buf + 0) != PSXB_MAGIC) return -2;
    if (bpe_rd_u32(buf + 4) != PSXB_VER) return -3;
    uint32_t vsz   = bpe_rd_u32(buf + 8);
    uint32_t nmerg = bpe_rd_u32(buf + 12);
    uint32_t psz   = bpe_rd_u32(buf + 16);
    if (vsz == 0 || vsz > 4096u || nmerg > 4096u || psz == 0) return -4;

    uint32_t off = 32u;
    uint32_t need = off + 128u * 2u + nmerg * 6u + vsz * 2u + psz;
    uint32_t padded = (need + 3u) & ~3u;
    if (padded + 4u != size) return -5;

    uint32_t crc_got = bpe_rd_u32(buf + padded);
    if (psxq_crc32(buf, padded) != crc_got) return -6;

    g_bpe_ascii_id  = (const uint16_t *)(buf + off); off += 128u * 2u;
    g_bpe_merge_a   = (const uint16_t *)(buf + off); off += nmerg * 2u;
    g_bpe_merge_b   = (const uint16_t *)(buf + off); off += nmerg * 2u;
    g_bpe_merge_out = (const uint16_t *)(buf + off); off += nmerg * 2u;
    g_bpe_off       = (const uint16_t *)(buf + off); off += vsz * 2u;
    g_bpe_pool      = (const char *)(buf + off);
    g_bpe_vocab_size = vsz;
    g_bpe_num_merges = nmerg;
    g_ht_ready = 0; /* force <1ms hash table rebuild */
    return 0;
}

static inline uint32_t bpe_pair_hash(uint16_t a, uint16_t b) {
    uint32_t k = ((uint32_t)a << 16) | (uint32_t)b;
    k ^= k >> 16;
    k *= 0x85EBCA6Bu;
    k ^= k >> 13;
    return k % BPE_HT_SIZE;
}

static void bpe_ht_init(void) {
    if (g_ht_ready || !g_bpe_merge_a) return;
    for (uint32_t i = 0; i < BPE_HT_SIZE; i++) g_ht_rank[i] = BPE_HT_EMPTY;
    for (uint32_t r = 0; r < g_bpe_num_merges; r++) {
        uint32_t s = bpe_pair_hash(g_bpe_merge_a[r], g_bpe_merge_b[r]);
        while (g_ht_rank[s] != BPE_HT_EMPTY) { if (++s >= BPE_HT_SIZE) s = 0; }
        g_ht_rank[s] = (uint16_t)r;
    }
    g_ht_ready = 1;
}

static int find_merge_rank(uint16_t a, uint16_t b, uint16_t *out_id) {
    if (!g_ht_ready) bpe_ht_init();
    if (!g_ht_ready) return -1;
    uint32_t s = bpe_pair_hash(a, b);
    for (;;) {
        uint16_t r = g_ht_rank[s];
        if (r == BPE_HT_EMPTY) return -1;
        if (g_bpe_merge_a[r] == a && g_bpe_merge_b[r] == b) {
            *out_id = g_bpe_merge_out[r];
            return (int)r;
        }
        if (++s >= BPE_HT_SIZE) s = 0;
    }
}

static int bpe_merge_piece(const char *s, int len, uint32_t *out, int max_out) {
    uint16_t buf[128];
    if (len <= 0 || !g_bpe_ascii_id) return 0;
    if (len > 128) len = 128;

    int n = 0;
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        uint16_t id = (c < 128) ? g_bpe_ascii_id[c] : TOK_UNK;
        if (id == 0 && c >= 32 && c < 127) id = TOK_UNK;
        buf[n++] = id;
    }

    while (n >= 2) {
        int best_rank = 0x7FFFFFFF;
        uint16_t best_a = 0, best_b = 0, best_out = 0;
        for (int i = 0; i < n - 1; i++) {
            uint16_t mid = 0;
            int r = find_merge_rank(buf[i], buf[i + 1], &mid);
            if (r >= 0 && r < best_rank) {
                best_rank = r;
                best_a = buf[i];
                best_b = buf[i + 1];
                best_out = mid;
            }
        }
        if (best_rank == 0x7FFFFFFF) break;

        int w = 0;
        for (int i = 0; i < n; ) {
            if (i + 1 < n && buf[i] == best_a && buf[i + 1] == best_b) {
                buf[w++] = best_out;
                i += 2;
            } else {
                buf[w++] = buf[i++];
            }
        }
        n = w;
    }

    int written = 0;
    for (int i = 0; i < n && written < max_out; i++)
        out[written++] = (uint32_t)buf[i];
    return written;
}

int bpe_encode(const char *text, uint32_t *out, int max_out) {
    if (!text || !out || max_out <= 0) return 0;
    int n_out = 0;
    const char *p = text;

    while (*p && n_out < max_out) {
        uint32_t sid = 0;
        int slen = match_special(p, &sid);
        if (slen > 0) {
            out[n_out++] = sid;
            p += slen;
            continue;
        }

        const char *start = p;
        unsigned char c0 = (unsigned char)p[0];
        unsigned char c1 = (unsigned char)p[1];

        if (is_ascii_alpha_apos(c0)) {
            p++;
            while (is_ascii_alpha_apos((unsigned char)*p)) p++;
        } else if (c0 == ' ' && is_ascii_alpha_apos(c1)) {
            p += 2;
            while (is_ascii_alpha_apos((unsigned char)*p)) p++;
        } else if (is_ascii_digit(c0)) {
            p++;
        } else if (is_punct_class(c0)) {
            p++;
            while (is_punct_class((unsigned char)*p)) p++;
        } else if (c0 == ' ' && is_punct_class(c1)) {
            p += 2;
            while (is_punct_class((unsigned char)*p)) p++;
        } else if (is_ascii_space(c0)) {
            p++;
            while (is_ascii_space((unsigned char)*p)) p++;
        } else {
            /* Bare '<' or '>' not matching a special tag */
            p++;
        }

        int plen = (int)(p - start);
        while (plen > 0 && n_out < max_out) {
            int chunk = plen > 128 ? 128 : plen;
            n_out += bpe_merge_piece(start, chunk, out + n_out, max_out - n_out);
            start += chunk;
            plen -= chunk;
        }
    }
    return n_out;
}

const char *bpe_piece(uint32_t id) {
    if (!g_bpe_pool || !g_bpe_off || id >= g_bpe_vocab_size) return "";
    return g_bpe_pool + g_bpe_off[id];
}
