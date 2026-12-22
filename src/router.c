/* PSXGPT 3.0 - Always-Resident R0_ROUTER (412 -> 80 ReLU -> 21, ALL-int8).
 *
 * Mirrors training/train_router.py feature extraction & integer matmul bit-for-bit.
 */
#pragma GCC optimize("Os")

#include <string.h>
#include <psxcd.h>

#include "router.h"
#include "bpe_v2.h"
#include "infer.h"
#include "psxq.h"
#include "expert_loader.h"

#define ROUTER_MAGIC    0x52585350u /* 'PSXR' */
#define ROUTER_VER_V1   1u
#define ROUTER_VER_V2   2u
#define SECTOR_SIZE     2048u
#ifdef ROUTER_V2_ONLY
#define ROUTER_BUF_MAX  26624u      /* 26 KiB (saves 10 KiB BSS vs v1 36 KiB!) */
#else
#define ROUTER_BUF_MAX  36864u      /* 36 KiB (supports both v1 & v2) */
#endif

static uint8_t g_router_buf[ROUTER_BUF_MAX] __attribute__((aligned(64)));
static uint32_t g_router_size = 0;
static int      g_router_ready = 0;
static uint32_t g_router_ver = 0;
static uint16_t g_in_dim = 0;
static uint16_t g_hid_dim = 0;
static uint16_t g_num_cls = 0;
static int32_t  g_tau[ROUTER_V2_CLASSES];

static const int8_t  *g_W1 = NULL;
static const uint8_t *g_B1 = NULL;  /* unaligned-safe le32 reads */
static const int8_t  *g_W2 = NULL;
static const uint8_t *g_B2 = NULL;
static int32_t        g_hid_div = 1;

static const char * const k_v2_tags[ROUTER_V2_CLASSES] = {
    "GENERAL", "ARTIST", "COMPOSER", "NEURALDRW", "MATH", "SCIENCE"
};
static const char * const k_v2_names[ROUTER_V2_CLASSES] = {
    "General Chat & Factbook",
    "Draw 3.5 & Dream Art",
    "Sound 3.5 & SPU Audio",
    "Neural Freehand Draw",
    "Algebra & Multi-Step Math",
    "Everyday Science & Nature"
};

#ifndef ROUTER_V2_ONLY
static const char * const k_class_tags[ROUTER_NUM_CLASSES + 1] = {
    "CHAT", "EMPATHY", "HUMOR", "KNOWLEDGE", "MATH", "SCIENCE", "CODER",
    "ARTIST", "COMPOSER", "GAMING", "SPORTS", "FOOD", "MEDIA", "STORY_RPG",
    "PERSONA", "HISTORY", "LANGUAGE", "FITNESS", "WRITING", "PHILOSOPHY",
    "CURATOR", "GEOGRAPHY", "CLASSIC25"
};

static const char * const k_class_names[ROUTER_NUM_CLASSES + 1] = {
    "Everyday Chat & Memory",
    "Kind Advice & Empathy",
    "Jokes, Wit & Fun Facts",
    "Factbook & Trivia",
    "Math, Logic & Puzzles",
    "Science, Space & Nature",
    "Code & Tech Helper",
    "Draw 3.0 & Dream Art",
    "Sound 3.0 & SPU Audio",
    "PS1 & Video Games",
    "Sports & Motorsport",
    "Cooking & Cuisine",
    "Movies, TV & Music",
    "Stories & Mini-RPG",
    "Who Is PSXGPT?",
    "History & Civilizations",
    "Languages & Words",
    "Fitness & Wellbeing",
    "Poetry & Creative Writing",
    "Big Questions & Mind",
    "Assistant Meta-Guide",
    "World Geography & Maps",
    "PSXGPT 2.5.1 Classic"
};
#endif

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static int32_t rd_i32(const uint8_t *p) {
    return (int32_t)rd_u32(p);
}

static inline int32_t div_round_sym(int32_t num, int32_t den) {
    if (num >= 0) return (num + (den >> 1)) / den;
    return -((-num + (den >> 1)) / den);
}

static inline int16_t clamp_i16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

int router_init(void) {
    g_router_ready = 0;
    g_router_size  = 0;
    g_router_ver   = 0;

    CdlFILE f;
    if (!CdSearchFile(&f, "ROUTER.BIN")) return -1;
    uint32_t sz = (uint32_t)f.size;
    if (sz < 68u || sz > ROUTER_BUF_MAX) return -2;

    uint32_t nsec = (sz + SECTOR_SIZE - 1u) / SECTOR_SIZE;
    CdControlB(CdlSetloc, &f.pos, NULL);
    if (!CdRead((uint8_t)nsec, (uint32_t *)g_router_buf, CdlModeSpeed)) return -3;
    if (CdReadSync(0, NULL) < 0) return -4;

    if (rd_u32(g_router_buf + 0) != ROUTER_MAGIC) return -5;
    uint32_t ver = rd_u32(g_router_buf + 4);
    uint16_t ind = rd_u16(g_router_buf + 8);
    uint16_t hid = rd_u16(g_router_buf + 10);
    uint16_t ncl = rd_u16(g_router_buf + 12);

    if (ver == ROUTER_VER_V1) {
        if (ind != ROUTER_IN_DIM || hid != ROUTER_HID_DIM || ncl != ROUTER_NUM_CLASSES) return -7;
    } else if (ver == ROUTER_VER_V2) {
        if (ind != ROUTER_V2_IN_DIM || hid != ROUTER_V2_HID_DIM || ncl != ROUTER_V2_CLASSES) return -8;
    } else {
        return -6;
    }

    uint32_t expected = 64u
        + (uint32_t)hid * (uint32_t)ind
        + (uint32_t)hid * 4u
        + (uint32_t)ncl * (uint32_t)hid
        + (uint32_t)ncl * 4u
        + 4u;
    if (sz != expected) return -9;

    uint32_t crc = psxq_crc32(g_router_buf, sz - 4u);
    if (crc != rd_u32(g_router_buf + sz - 4u)) return -10;

    g_router_ver = ver;
    g_in_dim     = ind;
    g_hid_dim    = hid;
    g_num_cls    = ncl;
    g_hid_div    = (int32_t)rd_u32(g_router_buf + 16);
    if (g_hid_div < 1) g_hid_div = 1;

    memset(g_tau, 0, sizeof(g_tau));
    if (ver == ROUTER_VER_V2) {
        for (int c = 0; c < ROUTER_V2_CLASSES; c++) {
            g_tau[c] = rd_i32(g_router_buf + 20u + (uint32_t)c * 4u);
        }
    }

    const uint8_t *p = g_router_buf + 64u;
    g_W1 = (const int8_t *)p;
    p += (uint32_t)hid * (uint32_t)ind;
    g_B1 = p;
    p += (uint32_t)hid * 4u;
    g_W2 = (const int8_t *)p;
    p += (uint32_t)ncl * (uint32_t)hid;
    g_B2 = p;

    g_router_size  = sz;
    g_router_ready = 1;
    return 0;
}

static int r_starts_ci(const char *s, const char *pref) {
    while (*s == ' ') s++;
    while (*pref) {
        char a = *s++;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != *pref++) return 0;
    }
    return 1;
}

static int r_contains_ci(const char *s, const char *sub) {
    int sl = (int)strlen(sub);
    for (int i = 0; s[i]; i++) {
        int ok = 1;
        for (int k = 0; k < sl; k++) {
            char a = s[i + k];
            if (!a) { ok = 0; break; }
            if (a >= 'A' && a <= 'Z') a += 32;
            if (a != sub[k]) { ok = 0; break; }
        }
        if (ok) return 1;
    }
    return 0;
}

static int r_is_neural_draw_intent(const char *q) {
    if (!q || !q[0]) return 0;
    if (r_contains_ci(q, "neural draw") || r_contains_ci(q, "raw draw")) return 1;
    int has_verb = r_contains_ci(q, "draw") || r_contains_ci(q, "paint") || r_contains_ci(q, "sketch");
    if (!has_verb) return 0;
    return r_contains_ci(q, "yourself") || r_contains_ci(q, "from scratch") || r_contains_ci(q, "by hand");
}

static int r_is_artist_intent(const char *q) {
    if (!q || !q[0]) return 0;
    if (r_starts_ci(q, "what ") || r_starts_ci(q, "what'") || r_starts_ci(q, "who ") ||
        r_starts_ci(q, "why ") || r_starts_ci(q, "when ") || r_starts_ci(q, "where ") ||
        r_starts_ci(q, "how ") || r_starts_ci(q, "tell me about") ||
        r_starts_ci(q, "explain ") || r_starts_ci(q, "define ") ||
        r_starts_ci(q, "do you ") || r_starts_ci(q, "did you ") ||
        r_starts_ci(q, "does ") || r_starts_ci(q, "is ") || r_starts_ci(q, "are "))
        return 0;
    /* Surprise-me audio belongs to COMPOSER, not ARTIST */
    if (r_contains_ci(q, "music") || r_contains_ci(q, "song") ||
        r_contains_ci(q, "melody") || r_contains_ci(q, "tune") || r_contains_ci(q, "beat")) {
        if (r_contains_ci(q, "surprise") || r_contains_ci(q, "improvise"))
            return 0;
    }
    return r_starts_ci(q, "draw ") || r_starts_ci(q, "paint ") || r_starts_ci(q, "sketch ") ||
           r_starts_ci(q, "doodle ") || r_starts_ci(q, "outline ") ||
           r_starts_ci(q, "can you draw") || r_starts_ci(q, "could you draw") ||
           r_starts_ci(q, "please draw") || r_starts_ci(q, "can you paint") ||
           r_starts_ci(q, "could you paint") || r_starts_ci(q, "please paint") ||
           r_starts_ci(q, "can you sketch") || r_starts_ci(q, "please sketch") ||
           r_starts_ci(q, "can you doodle") || r_starts_ci(q, "please doodle") ||
           r_starts_ci(q, "can you outline") || r_starts_ci(q, "please outline") ||
           r_starts_ci(q, "make a picture") || r_starts_ci(q, "create a picture") ||
           r_starts_ci(q, "create art") || r_starts_ci(q, "create some art") ||
           r_starts_ci(q, "make some art") || r_starts_ci(q, "generate art") ||
           r_starts_ci(q, "dream") || r_starts_ci(q, "surprise me") ||
           r_contains_ci(q, "draw a ") || r_contains_ci(q, "draw an ") ||
           r_contains_ci(q, "draw me ") || r_contains_ci(q, "draw the ") ||
           r_contains_ci(q, "draw some ") || r_contains_ci(q, "paint a ") ||
           r_contains_ci(q, "paint an ") || r_contains_ci(q, "paint me ") ||
           r_contains_ci(q, "sketch a ") || r_contains_ci(q, "sketch an ") ||
           r_contains_ci(q, "sketch me ") || r_contains_ci(q, "dream something") ||
           r_contains_ci(q, "dream art") || r_contains_ci(q, "dream for me") ||
           r_contains_ci(q, "dream up") || r_contains_ci(q, "make a dream") ||
           r_contains_ci(q, "create a dream") || r_contains_ci(q, "show me a dream") ||
           r_contains_ci(q, "give me a dream") || r_contains_ci(q, "improvise art") ||
           r_contains_ci(q, "abstract art") || r_contains_ci(q, "random dream") ||
           r_contains_ci(q, "random art") || r_contains_ci(q, "random geometry") ||
           r_contains_ci(q, "random drawing") || r_contains_ci(q, "procedural art");
}

static int r_is_composer_intent(const char *q) {
    if (!q || !q[0]) return 0;
    if (r_starts_ci(q, "what ") || r_starts_ci(q, "what'") || r_starts_ci(q, "who ") ||
        r_starts_ci(q, "why ") || r_starts_ci(q, "when ") || r_starts_ci(q, "where ") ||
        r_starts_ci(q, "how ") || r_starts_ci(q, "tell me about") ||
        r_starts_ci(q, "explain ") || r_starts_ci(q, "define ") ||
        r_starts_ci(q, "do you ") || r_starts_ci(q, "did you ") ||
        r_starts_ci(q, "i play ") || r_starts_ci(q, "i write ") ||
        r_starts_ci(q, "i make ") || r_starts_ci(q, "i love ") ||
        r_starts_ci(q, "i like ") || r_starts_ci(q, "my ") ||
        r_contains_ci(q, "recommend"))
        return 0;
    if (r_contains_ci(q, "compose ") || r_starts_ci(q, "compose") ||
        r_contains_ci(q, "chiptune") || r_contains_ci(q, "lullaby") ||
        r_contains_ci(q, "fanfare") || r_contains_ci(q, "lofi beat") ||
        r_contains_ci(q, "boss music") || r_contains_ci(q, "battle music") ||
        r_contains_ci(q, "boss theme") || r_contains_ci(q, "battle theme") ||
        r_contains_ci(q, "victory theme") || r_contains_ci(q, "victory tune") ||
        r_contains_ci(q, "spooky tune") || r_contains_ci(q, "retro music") ||
        r_contains_ci(q, "improvise") || r_starts_ci(q, "jam ") ||
        r_contains_ci(q, "surprise me with music") || r_contains_ci(q, "play a jig") ||
        r_contains_ci(q, "play a waltz") || r_contains_ci(q, "play a reel"))
        return 1;
    if (r_contains_ci(q, "music") || r_contains_ci(q, "melody") || r_contains_ci(q, "tune") ||
        (r_contains_ci(q, "song") && !r_contains_ci(q, "songwriter")) ||
        r_contains_ci(q, "beat") || r_contains_ci(q, "soundtrack") ||
        r_contains_ci(q, "jingle") || r_contains_ci(q, "track")) {
        if (r_contains_ci(q, "play ") || r_starts_ci(q, "play") ||
            r_contains_ci(q, "create ") || r_contains_ci(q, "make a ") ||
            r_contains_ci(q, "make me ") || r_contains_ci(q, "make some ") ||
            r_contains_ci(q, "generate ") || r_contains_ci(q, "write a ") ||
            r_contains_ci(q, "write me ") || r_contains_ci(q, "give me") ||
            r_contains_ci(q, "hum "))
            return 1;
    }
    return 0;
}

static int r_is_stickiness_cue(const char *q) {
    return r_starts_ci(q, "continue") || r_starts_ci(q, "go on") || r_starts_ci(q, "keep going") ||
           r_starts_ci(q, "another") || r_starts_ci(q, "tell me more") || r_starts_ci(q, "more please");
}

int router_is_ready(void) { return g_router_ready; }
uint32_t router_bytes(void) { return g_router_size; }

int router_predict(const char *prompt, int prev_class, RouterResult *out) {
    if (!g_router_ready) return 0;

    const PsxqTensor *emb = (const PsxqTensor *)infer_shared_emb_tensor();
    if (!emb || !emb->packed || !emb->scales) return 0;
    const uint32_t emb_w = emb->dims[emb->ndims - 1];
    if (emb_w != 128u) return 0;

    uint32_t toks[ROUTER_MAX_TOK];
    int ntok = (prompt && prompt[0]) ? bpe_encode(prompt, toks, ROUTER_MAX_TOK) : 0;

    int16_t feat[ROUTER_IN_DIM];
    memset(feat, 0, sizeof(feat));

    if (ntok > 0) {
        int32_t mean_acc[128];
        int32_t lead_acc[128];
        int32_t bow_acc[128];
        memset(mean_acc, 0, sizeof(mean_acc));
        memset(lead_acc, 0, sizeof(lead_acc));
        memset(bow_acc,  0, sizeof(bow_acc));

        int nlead = ntok < 5 ? ntok : 5;
        const int8_t *eq = (const int8_t *)emb->packed;
        const uint16_t *es = emb->scales;

        for (int i = 0; i < ntok; i++) {
            uint32_t tid = toks[i];
            if (tid >= emb->rows) tid = 0;
            const int8_t *row = eq + tid * 128u;
            int32_t sc = (int32_t)es[tid];
            for (int d = 0; d < 128; d++) {
                int32_t v = div_round_sym((int32_t)row[d] * sc, 256);
                mean_acc[d] += v;
                if (i < nlead) lead_acc[d] += v;
            }

            uint32_t h1 = (tid * 2654435761u) >> 24;
            uint32_t b1 = (h1 >> 1) & 127u;
            bow_acc[b1] += (h1 & 1u) ? 256 : -256;
            if (i > 0) {
                uint32_t pair = (toks[i - 1] << 12) | tid;
                uint32_t h2 = (pair * 2246822519u) >> 24;
                uint32_t b2 = (h2 >> 1) & 127u;
                bow_acc[b2] += (h2 & 1u) ? 256 : -256;
            }
        }

        for (int d = 0; d < 128; d++) {
            feat[d]       = clamp_i16(div_round_sym(mean_acc[d], ntok));
            feat[128 + d] = clamp_i16(div_round_sym(lead_acc[d], nlead));
            int32_t bw    = div_round_sym(bow_acc[d] * 4, ntok + 3);
            if (bw > 512) bw = 512;
            if (bw < -512) bw = -512;
            feat[256 + d] = (int16_t)bw;
        }
    }

    int lex_off = (g_router_ver == ROUTER_VER_V2) ? 384 : 406;
    if (g_router_ver == ROUTER_VER_V1 && prev_class >= 0 && prev_class < ROUTER_NUM_CLASSES) {
        feat[384 + prev_class] = 256;
    }

    int has_q = 0, n_digits = 0, math_chars = 0, code_chars = 0;
    if (prompt) {
        for (const char *p = prompt; *p; p++) {
            char c = *p;
            if (c == '?') has_q = 1;
            else if (c >= '0' && c <= '9') n_digits++;
            else if (c == '+' || c == '*' || c == '/' || c == '=' || c == '%' || c == '^') math_chars++;
            else if (c == '{' || c == '}' || c == '(' || c == ')' || c == ';' ||
                     c == '<' || c == '>' || c == '_' || c == '[' || c == ']' || c == '\\') code_chars++;
        }
    }

    int32_t dig_q = n_digits * 64;   if (dig_q > 256) dig_q = 256;
    int32_t mth_q = math_chars * 128; if (mth_q > 256) mth_q = 256;
    int32_t cod_q = code_chars * 128; if (cod_q > 256) cod_q = 256;
    int32_t len_q = ntok * 16;       if (len_q > 256) len_q = 256;

    feat[lex_off + 0] = has_q ? 256 : 0;
    feat[lex_off + 1] = (int16_t)dig_q;
    feat[lex_off + 2] = (int16_t)mth_q;
    feat[lex_off + 3] = (int16_t)cod_q;
    feat[lex_off + 4] = (ntok > 0 && ntok <= 4) ? 256 : 0;
    feat[lex_off + 5] = (ntok >= 10) ? 256 : 0;
    feat[lex_off + 6] = (int16_t)len_q;

    /* Hidden layer: in_dim -> hid_dim ReLU (integer exact) */
    int32_t h[ROUTER_HID_DIM];
    int32_t half = g_hid_div >> 1;
    int in_d = (int)g_in_dim;
    int hid_d = (int)g_hid_dim;
    int n_cl = (int)g_num_cls;
    for (int i = 0; i < hid_d; i++) {
        int32_t acc = rd_i32(g_B1 + (uint32_t)i * 4u);
        const int8_t *wrow = g_W1 + i * in_d;
        for (int j = 0; j < in_d; j++) {
            acc += (int32_t)wrow[j] * (int32_t)feat[j];
        }
        if (acc <= 0) {
            h[i] = 0;
        } else {
            int32_t q = (acc + half) / g_hid_div;
            if (q > 127) q = 127;
            h[i] = q;
        }
    }

    /* Output logits: hid_dim -> n_cl */
    int32_t logits[ROUTER_NUM_CLASSES];
    memset(logits, 0, sizeof(logits));
    int best_k = 0;
    int second_k = 1;
    for (int k = 0; k < n_cl; k++) {
        int32_t acc = rd_i32(g_B2 + (uint32_t)k * 4u);
        const int8_t *wrow = g_W2 + k * hid_d;
        for (int i = 0; i < hid_d; i++) {
            acc += (int32_t)wrow[i] * h[i];
        }
        logits[k] = acc;
    }

    for (int k = 1; k < n_cl; k++) {
        if (logits[k] > logits[best_k]) best_k = k;
    }
    second_k = (best_k == 0) ? 1 : 0;
    for (int k = 0; k < n_cl; k++) {
        if (k != best_k && logits[k] > logits[second_k]) second_k = k;
    }
    int32_t margin = logits[best_k] - logits[second_k];
    int final_cls = best_k;

    /* Router v2 Deterministic C Safety Policy (Locked M3 Section 4.1) */
    if (g_router_ver == ROUTER_VER_V2) {
        if (r_is_neural_draw_intent(prompt)) {
            final_cls = 3; /* Rule 1: Hard NEURALDRW guard (must precede ARTIST!) */
        } else if (r_is_artist_intent(prompt)) {
            final_cls = 1; /* Rule 1: Hard ARTIST guard */
        } else if (r_is_composer_intent(prompt)) {
            final_cls = 2; /* Rule 1: Hard COMPOSER guard */
        } else if (ntok <= 3) {
            /* Rule 2: Low-info / slang catch-all -> stay on GENERAL (0 spurious swaps!) */
            final_cls = 0;
        } else if (prev_class >= 4 && prev_class < ROUTER_V2_CLASSES && r_is_stickiness_cue(prompt)) {
            /* Rule 4: Policy-side referential stickiness (never overrides Rule 1, never pulls off E00) */
            final_cls = prev_class;
        } else if (best_k == 1 || best_k == 2 || best_k == 3) {
            /* Rule 1b: MLP NEVER selects ARTIST, COMPOSER, or NEURALDRW without explicit intent guard! */
            final_cls = 0;
        } else if (best_k >= 4) {
            /* Rule 3 & Rule 5: Per-class margin tau_c + 25% hysteresis when switching non-E00 specialists */
            int32_t req = g_tau[best_k];
            if (prev_class >= 4 && prev_class != best_k) req += (req >> 2);
            final_cls = (margin >= req) ? best_k : 0;
        } else {
            final_cls = 0;
        }
    }

    if (out) {
        out->raw_class  = best_k;
        out->top2_class = second_k;
        out->margin     = margin;
        out->n_tokens   = ntok;
        memcpy(out->logits, logits, sizeof(logits));
    }
    return final_cls;
}

int router_resolve_packed_id(int class_id) {
    if (g_router_ver == ROUTER_VER_V2) {
        if (class_id >= 0 && class_id < ROUTER_V2_CLASSES) {
            const ExpertDirEntry *e = expert_find_by_id(class_id);
            if (e) return class_id;
        }
        return 0;
    }
    if (class_id >= 0 && class_id < ROUTER_CLASSIC_ID) {
        if (expert_find_by_id(class_id) != NULL) return class_id;
    }
    if (class_id == 3 || class_id == 4 || class_id == 5 || class_id == 6 ||
        class_id == 10 || class_id == 11 || class_id == 15 || class_id == 16 ||
        class_id == 21) {
        if (expert_find_by_id(3) != NULL) return 3;
    }
    return 0;
}

const char *router_class_tag(int class_id) {
#ifdef ROUTER_V2_ONLY
    if (class_id == ROUTER_CLASSIC_ID) return "CLASSIC25";
    if (class_id >= 0 && class_id < ROUTER_V2_CLASSES) return k_v2_tags[class_id];
    return "GENERAL";
#else
    if (g_router_ver == ROUTER_VER_V2) {
        if (class_id == ROUTER_CLASSIC_ID) return "CLASSIC25";
        if (class_id >= 0 && class_id < ROUTER_V2_CLASSES) return k_v2_tags[class_id];
        return "GENERAL";
    }
    if (class_id < 0 || class_id > ROUTER_CLASSIC_ID) return "CHAT";
    return k_class_tags[class_id];
#endif
}

const char *router_class_name(int class_id) {
#ifdef ROUTER_V2_ONLY
    if (class_id == ROUTER_CLASSIC_ID) return "PSXGPT 2.5.1 Classic";
    if (class_id >= 0 && class_id < ROUTER_V2_CLASSES) return k_v2_names[class_id];
    return k_v2_names[0];
#else
    if (g_router_ver == ROUTER_VER_V2) {
        if (class_id == ROUTER_CLASSIC_ID) return "PSXGPT 2.5.1 Classic";
        if (class_id >= 0 && class_id < ROUTER_V2_CLASSES) return k_v2_names[class_id];
        return k_v2_names[0];
    }
    if (class_id < 0 || class_id > ROUTER_CLASSIC_ID) return k_class_names[0];
    return k_class_names[class_id];
#endif
}
