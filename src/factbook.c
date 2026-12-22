/* PSXGPT 3.0 - Factbook v4.0 CD-resident hash index + redirects + MC overlay.
 *
 * Uses only 4 KiB RAM (two 2 KiB CD sector buffers) regardless of Factbook size.
 */
#pragma GCC optimize("Os")

#include <stdint.h>
#include <string.h>

#include <psxcd.h>

#include "factbook.h"
#include "net_search.h"
#include "memcard.h"

#define IDX_MAGIC   0x46585350u   /* 'PSXF' */
#define IDX_HEADER  16
#define SECTOR_SIZE 2048
#define REDIR_TAG   0xFFFFu

static uint8_t g_idx_sec[SECTOR_SIZE] __attribute__((aligned(64)));
static int32_t  g_idx_sec_no = -1;
static uint32_t g_nslots;
static uint32_t g_idx_lba;
static uint32_t g_idx_ver = 3;
static int g_bin_lba = -1;
static int g_ok = 0;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t fnv1a(const char *s) {
    uint32_t h = 0x811C9DC5u;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 0x01000193u;
    }
    return h;
}

static void norm_key(const char *in, char *out, int outsz) {
    char tmp[128];
    int n = 0;
    int pending_space = 0;
    for (const char *p = in; *p && n < (int)sizeof(tmp) - 1; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c += 32;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (pending_space && n > 0) tmp[n++] = ' ';
            pending_space = 0;
            tmp[n++] = c;
        } else {
            pending_space = 1;
        }
    }
    if (n > 96) n = 96;
    tmp[n] = 0;
    strncpy(out, tmp, (size_t)(outsz - 1));
    out[outsz - 1] = 0;
}

static const char *strip_question_prefix(const char *nk) {
    static const char * const prefixes[] = {
        "can you tell me about ", "what do you know about ",
        "tell me about ", "tell me who ", "tell me what ",
        "do you know about ", "do you know ",
        "what is the meaning of ", "meaning of ",
        "definition of ", "what is ", "what are ", "what was ", "what were ", "what s ",
        "who is ", "who was ", "who are ", "who were ", "who s ",
        "where is ", "where was ", "where are ", "where s ",
        "define ", "lookup ", "explain ", "about ", NULL
    };
    const char *p = nk;
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; prefixes[i]; i++) {
            int l = (int)strlen(prefixes[i]);
            if (strncmp(p, prefixes[i], (size_t)l) == 0 && p[l]) {
                p += l;
                changed = 1;
                break;
            }
        }
    }
    if (strncmp(p, "the ", 4) == 0 && p[4]) p += 4;
    else if (strncmp(p, "an ", 3) == 0 && p[3]) p += 3;
    else if (strncmp(p, "a ", 2) == 0 && p[2]) p += 2;
    return p;
}

static void strip_internal_articles(const char *in, char *out, int outsz) {
    char buf[100];
    int op = 0;
    const char *p = in;
    int word_idx = 0;
    while (*p && op < (int)sizeof(buf) - 2) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *w0 = p;
        while (*p && *p != ' ') p++;
        int wl = (int)(p - w0);
        int is_stop = (word_idx > 0) && (
            (wl == 3 && memcmp(w0, "the", 3) == 0) ||
            (wl == 2 && memcmp(w0, "of", 2) == 0) ||
            (wl == 2 && memcmp(w0, "an", 2) == 0) ||
            (wl == 1 && w0[0] == 'a')
        );
        if (!is_stop) {
            if (op > 0 && op < (int)sizeof(buf) - 1) buf[op++] = ' ';
            for (int i = 0; i < wl && op < (int)sizeof(buf) - 1; i++) {
                buf[op++] = w0[i];
            }
        }
        word_idx++;
    }
    buf[op] = 0;
    strncpy(out, buf, (size_t)(outsz - 1));
    out[outsz - 1] = 0;
}

static int cd_read_lba(int lba, uint8_t *dst, int nsec) {
    CdlLOC loc;
    CdIntToPos(lba, &loc);
    CdControlB(CdlSetloc, &loc, NULL);
    if (!CdRead((uint8_t)nsec, (uint32_t *)dst, CdlModeSpeed)) return -1;
    return CdReadSync(0, NULL) < 0 ? -1 : 0;
}

int factbook_init(void) {
    if (!CdInit()) return -1;

    CdlFILE f;
    if (!CdSearchFile(&f, "FACTBK.IDX")) return -2;
    g_idx_lba = CdPosToInt(&f.pos);

    uint8_t hdr[SECTOR_SIZE] __attribute__((aligned(64)));
    if (cd_read_lba((int)g_idx_lba, hdr, 1) != 0) return -3;
    if (rd32(hdr) != IDX_MAGIC) return -4;
    g_idx_ver = rd32(hdr + 4);
    if (g_idx_ver != 3 && g_idx_ver != 4) return -4;
    g_nslots = rd32(hdr + 12);
    if (g_nslots == 0 || g_nslots > (1u << 22) ||
        (g_nslots & (g_nslots - 1)) != 0) return -5;

    if (!CdSearchFile(&f, "FACTBK.BIN")) return -6;
    g_bin_lba = CdPosToInt(&f.pos);
    g_idx_sec_no = -1;
    g_ok = 1;
    return 0;
}

static int idx_slot_sector(uint32_t slot) {
    uint32_t byte = IDX_HEADER + slot * 8u;
    int sec = (int)(byte / SECTOR_SIZE);
    if (sec == g_idx_sec_no) return 0;
    if (cd_read_lba((int)g_idx_lba + sec, g_idx_sec, 1) != 0) return -1;
    g_idx_sec_no = sec;
    return 0;
}

static int read_sector(uint32_t data_off, uint8_t *dst) {
    return cd_read_lba(g_bin_lba + (int)(data_off / SECTOR_SIZE), dst, 1);
}

static int factbook_probe_exact(const char *nk, char *out, int outsz) {
    if (!nk || !nk[0]) return -1;
    uint8_t sector[SECTOR_SIZE] __attribute__((aligned(64)));
    uint32_t h = fnv1a(nk);
    uint32_t h16 = h & 0xFFFFu;
    uint32_t mask = g_nslots - 1;
    uint32_t s = h & mask;
    uint8_t klen = (uint8_t)strlen(nk);

    for (uint32_t probe = 0; probe < g_nslots; probe++) {
        uint32_t slot = (s + probe) & mask;
        if (idx_slot_sector(slot) != 0) return -1;
        uint32_t byte_in_file = IDX_HEADER + slot * 8u;
        uint32_t off_in_sec = byte_in_file % SECTOR_SIZE;
        const uint8_t *sl = g_idx_sec + off_in_sec;
        uint32_t off = rd32(sl);
        if (off == 0xFFFFFFFFu) return -1;
        if (rd16(sl + 6) != h16) continue;
        uint16_t roff = rd16(sl + 4);
        if (read_sector(off, sector) != 0) return -1;
        const uint8_t *rec = sector + roff;

        if (g_idx_ver >= 4) {
            if ((uint32_t)roff + 3u > SECTOR_SIZE) continue;
            uint8_t kl = rec[0];
            uint16_t al = rd16(rec + 1);
            if (al == REDIR_TAG) {
                if ((uint32_t)roff + 3u + kl + 6u > SECTOR_SIZE) continue;
                if (kl != klen || memcmp(rec + 3, nk, kl) != 0) continue;
                uint32_t t_off = rd32(rec + 3 + kl);
                uint16_t t_roff = rd16(rec + 3 + kl + 4);
                if (read_sector(t_off, sector) != 0) return -1;
                const uint8_t *trec = sector + t_roff;
                if ((uint32_t)t_roff + 3u > SECTOR_SIZE) return -1;
                uint8_t tkl = trec[0];
                uint16_t tal = rd16(trec + 1);
                if (tal == REDIR_TAG || (uint32_t)t_roff + 3u + tkl + tal > SECTOR_SIZE) return -1;
                int n = (int)tal < outsz - 1 ? (int)tal : outsz - 1;
                memcpy(out, trec + 3 + tkl, (size_t)n);
                out[n] = 0;
                if ((int)tal >= outsz - 1) net_search_trim_sentence(out, outsz - 1);
                return 0;
            } else {
                if ((uint32_t)roff + 3u + kl + al > SECTOR_SIZE) continue;
                if (kl != klen || memcmp(rec + 3, nk, kl) != 0) continue;
                int n = (int)al < outsz - 1 ? (int)al : outsz - 1;
                memcpy(out, rec + 3 + kl, (size_t)n);
                out[n] = 0;
                if ((int)al >= outsz - 1) net_search_trim_sentence(out, outsz - 1);
                return 0;
            }
        } else {
            uint8_t kl = rec[0], al = rec[1];
            if ((uint32_t)roff + 2u + kl + al > SECTOR_SIZE) continue;
            if (kl != klen || memcmp(rec + 2, nk, kl) != 0) continue;
            int n = (int)al < outsz - 1 ? (int)al : outsz - 1;
            memcpy(out, rec + 2 + kl, (size_t)n);
            out[n] = 0;
            return 0;
        }
    }
    return -1;
}

int factbook_lookup(const char *key, char *out, int outsz) {
    if (!key || !out || outsz < 2) return -1;
    char nk[100];
    norm_key(key, nk, sizeof(nk));
    if (!nk[0]) return -1;

    /* 1. Memory Card Personal Factbook Overlay FIRST (0 CD seeks!) */
    if (memcard_fact_lookup(nk, out, outsz) == 0) return 0;

    const char *stripped = strip_question_prefix(nk);
    if (stripped != nk && stripped[0]) {
        if (memcard_fact_lookup(stripped, out, outsz) == 0) return 0;
    }

    if (!g_ok) return -1;

    /* 2. Exact normalized match on CD */
    if (factbook_probe_exact(nk, out, outsz) == 0) return 0;

    /* 3. Question-prefix stripped match ("what is formula 1" -> "formula 1") */
    if (stripped != nk && stripped[0]) {
        if (factbook_probe_exact(stripped, out, outsz) == 0) return 0;
    }

    /* 4. Stopword/article-stripped fallback ("back to the future" <-> "back to future") */
    char sw[100];
    strip_internal_articles(stripped[0] ? stripped : nk, sw, sizeof(sw));
    if (sw[0] && strcmp(sw, nk) != 0 && strcmp(sw, stripped) != 0) {
        if (factbook_probe_exact(sw, out, outsz) == 0) return 0;
    }

    /* 5. General English preposition-suffix fallback on miss ("brief me on X", "summary of X") */
    {
        static const char * const preps[] = { " on ", " of ", " about ", " with ", " for ", " regarding ", NULL };
        const char *base = stripped[0] ? stripped : nk;
        for (int i = 0; preps[i]; i++) {
            const char *hit = strstr(base, preps[i]);
            if (!hit) continue;
            const char *sub = hit + strlen(preps[i]);
            while (*sub == ' ') sub++;
            if (strncmp(sub, "the ", 4) == 0) sub += 4;
            else if (strncmp(sub, "a ", 2) == 0) sub += 2;
            else if (strncmp(sub, "an ", 3) == 0) sub += 3;
            if (strlen(sub) >= 2 && strcmp(sub, nk) != 0 && strcmp(sub, base) != 0) {
                if (factbook_probe_exact(sub, out, outsz) == 0) return 0;
            }
        }
    }
    return -1;
}
