/* PSXGPT 3.1 - Portable Shared Turn Engine (PS1 Retail + Host psxsim).
 *
 * Extracted verbatim from src/chat_main.c (M0.1) with ZERO behaviour change
 * so psxsim.dll reproduces retail PS1 inference, routing, sampling, and tools
 * character-for-character.
 */
#pragma GCC optimize("Os")

#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include "turn_engine.h"
#include "sampling_cfg.h"
#include "infer.h"
#include "bpe_v2.h"
#include "tools.h"
#include "sound.h"
#include "expert_loader.h"
#include "memcard.h"
#include "router.h"
#include "net_search.h"

void turn_state_init(TurnState *st) {
    if (!st) return;
    st->kv_pos            = 0;
    st->auto_route        = 1;
    st->is_selftest       = 0;
    st->prev_route_cls    = -1;
    st->last_pred_cls     = 0;
    st->last_route_margin = 0;
    st->cluster_k         = SAMP_CLUSTER_K_DEFAULT;
    st->live_temp_q16     = SAMP_TEMP_CHAT_LIVE_Q16;
    st->live_topk         = SAMP_TOPK_LIVE;
    st->no_repeat_3gram   = SAMP_NO_REPEAT_3GRAM;
    st->last_user[0]      = 0;
    st->last_ai[0]        = 0;
    st->last_was_lookup   = 0;
    st->name_in_kv        = 0;
}

void turn_reset_kv(TurnState *st) {
    infer_reset_kv();
    if (st) {
        st->kv_pos = 0;
        st->last_user[0] = 0;
        st->last_ai[0] = 0;
        st->last_was_lookup = 0;
        st->name_in_kv = 0;
    }
}

/* Save a clean <=116-char (<=30-tok) 1-2 sentence snippet for follow-up continuity */
static void save_turn_digest(TurnState *st, const char *u, const char *a, int is_lookup) {
    if (!st || !u || !a) return;
    strncpy(st->last_user, u, sizeof(st->last_user) - 1);
    st->last_user[sizeof(st->last_user) - 1] = 0;

    int maxc = (int)sizeof(st->last_ai) - 1;
    int len = (int)strlen(a);
    if (len <= maxc) {
        memcpy(st->last_ai, a, (size_t)len + 1);
    } else {
        int cut = maxc;
        /* Prefer sentence boundary, else word boundary */
        for (int i = maxc - 1; i >= 48; i--) {
            if (a[i] == '.' || a[i] == '!' || a[i] == '?') { cut = i + 1; break; }
        }
        if (cut == maxc) {
            for (int i = maxc - 1; i >= 48; i--) {
                if (a[i] == ' ') { cut = i; break; }
            }
        }
        memcpy(st->last_ai, a, (size_t)cut);
        st->last_ai[cut] = 0;
    }
    st->last_was_lookup = is_lookup;
}

static int contains_word_ci(const char *s, const char *w) {
    int wl = (int)strlen(w);
    for (int i = 0; s[i]; i++) {
        if (i > 0) {
            char prev = s[i - 1];
            if ((prev >= 'a' && prev <= 'z') || (prev >= 'A' && prev <= 'Z') ||
                (prev >= '0' && prev <= '9'))
                continue;
        }
        int ok = 1;
        for (int k = 0; k < wl; k++) {
            char a = s[i + k];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (a != w[k]) { ok = 0; break; }
        }
        if (ok) {
            char nxt = s[i + wl];
            if (!((nxt >= 'a' && nxt <= 'z') || (nxt >= 'A' && nxt <= 'Z') ||
                  (nxt >= '0' && nxt <= '9')))
                return 1;
        }
    }
    return 0;
}

/* True when incoming prompt refers back to the immediately preceding turn/LOOKUP */
static int is_referential_followup(const char *q) {
    if (!q || !q[0]) return 0;
    if (turn_is_draw_request(q)) return 0;
    if (turn_str_starts_ci(q, "hi") || turn_str_starts_ci(q, "hello") ||
        turn_str_starts_ci(q, "hey") || turn_str_starts_ci(q, "compose ") ||
        turn_str_starts_ci(q, "play "))
        return 0;
    static const char * const cues[] = {
        "that", "it", "this", "he", "she", "they", "him", "her", "them",
        "his", "their", "spell", "repeat", "again", "more", "explain",
        "my name", "divide", "multiply", "subtract", "plus", "minus", NULL
    };
    for (int i = 0; cues[i]; i++) {
        if (contains_word_ci(q, cues[i])) return 1;
    }
    return 0;
}

void turn_append_bpe_piece(uint32_t id, char *dst, int *dp, int dsz) {
    const char *p = bpe_piece(id);
    while (*p && *dp < dsz - 1) {
        unsigned char c = (unsigned char)*p;
        if (c >= 32 && c < 127) {
            if (*dp == 0 && c == ' ') { p++; continue; }
            dst[(*dp)++] = (char)c;
            p++;
        } else if (c == 0xE2 && (unsigned char)p[1] == 0x80 &&
                   ((unsigned char)p[2] == 0x94 || (unsigned char)p[2] == 0x93)) {
            dst[(*dp)++] = '-';
            p += 3;
        } else {
            p++;
        }
    }
    dst[*dp] = 0;
}

int turn_pay_starts_ci(const char *pay, const char *kw) {
    while (*pay == ' ') pay++;
    while (*kw) {
        char a = *pay++;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != *kw++) return 0;
    }
    return (*pay == ' ' || *pay == 0);
}

int turn_str_starts_ci(const char *s, const char *pref) {
    while (*s == ' ') s++;
    while (*pref) {
        char a = *s++;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != *pref++) return 0;
    }
    return 1;
}

static int turn_contains_ci(const char *s, const char *sub) {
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

static int turn_is_question_lead(const char *q) {
    return turn_str_starts_ci(q, "what ") || turn_str_starts_ci(q, "what'") ||
           turn_str_starts_ci(q, "who ") || turn_str_starts_ci(q, "why ") ||
           turn_str_starts_ci(q, "when ") || turn_str_starts_ci(q, "where ") ||
           turn_str_starts_ci(q, "how ") || turn_str_starts_ci(q, "tell me about") ||
           turn_str_starts_ci(q, "explain ") || turn_str_starts_ci(q, "define ") ||
           turn_str_starts_ci(q, "do you ") || turn_str_starts_ci(q, "did you ") ||
           turn_str_starts_ci(q, "does ") || turn_str_starts_ci(q, "is ") ||
           turn_str_starts_ci(q, "are ");
}

static int turn_is_music_surprise(const char *q) {
    return (turn_contains_ci(q, "music") || turn_contains_ci(q, "song") ||
            turn_contains_ci(q, "melody") || turn_contains_ci(q, "tune") ||
            turn_contains_ci(q, "beat")) &&
           (turn_contains_ci(q, "surprise") || turn_contains_ci(q, "improvise"));
}

static int turn_is_neural_draw_request(const char *q) {
    if (!q || !q[0]) return 0;
    if (turn_contains_ci(q, "neural draw") || turn_contains_ci(q, "raw draw")) return 1;
    int has_verb = turn_contains_ci(q, "draw") || turn_contains_ci(q, "paint") ||
                   turn_contains_ci(q, "sketch");
    if (!has_verb) return 0;
    return turn_contains_ci(q, "yourself") || turn_contains_ci(q, "from scratch") ||
           turn_contains_ci(q, "by hand");
}

int turn_is_draw_request(const char *q) {
    if (!q || !q[0]) return 0;
    if (turn_is_neural_draw_request(q)) return 1;
    if (turn_is_question_lead(q) || turn_is_music_surprise(q)) return 0;
    static const char * const sp[] = {
        "draw ", "paint ", "sketch ", "doodle ", "outline ",
        "can you draw", "could you draw", "please draw",
        "can you paint", "could you paint", "please paint",
        "can you sketch", "please sketch", "make a picture",
        "create a picture", "create art", "create some art",
        "make some art", "generate art", "dream", "surprise me", NULL
    };
    for (int i = 0; sp[i]; i++)
        if (turn_str_starts_ci(q, sp[i])) return 1;
    static const char * const cp[] = {
        "draw a ", "draw an ", "draw me ", "draw the ", "draw some ",
        "paint a ", "paint an ", "paint me ",
        "sketch a ", "sketch an ", "sketch me ",
        "doodle a ", "doodle an ", "outline a ", "outline an ",
        "dream something", "dream art", "dream for me", "dream up",
        "make a dream", "create a dream", "show me a dream",
        "give me a dream", "improvise art", "abstract art",
        "random dream", "random art", "random geometry",
        "random drawing", "procedural art", NULL
    };
    for (int i = 0; cp[i]; i++)
        if (turn_contains_ci(q, cp[i])) return 1;
    return 0;
}

uint32_t turn_hash_str(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

static int detect_explicit_draw_style(const char *q) {
    if (!q || !q[0]) return 0;
    if (turn_contains_ci(q, "line art") || turn_contains_ci(q, "line-art") ||
        turn_contains_ci(q, "doodle") || turn_contains_ci(q, "outline") ||
        turn_contains_ci(q, "sketch") || turn_contains_ci(q, "hand drawn") ||
        turn_contains_ci(q, "hand-drawn") || turn_contains_ci(q, "wireframe"))
        return 2; /* prefer QuickDraw hand-drawn line sketch */
    if (turn_contains_ci(q, "filled") || turn_contains_ci(q, "cartoon") ||
        turn_contains_ci(q, "solid ") || turn_contains_ci(q, "illustration") ||
        turn_contains_ci(q, "colorful") || turn_contains_ci(q, "paint "))
        return 1; /* prefer filled vector illustration */
    return 0; /* default 50% filled / 50% sketch catch-all ("draw ...") */
}

static const char *pick_draw_reply(uint32_t seed) {
    static const char * const replies[8] = {
        "Here's your drawing!",
        "Finished your picture!",
        "All done - hope you like it!",
        "Here you go!",
        "There you go, all drawn!",
        "Done! Hope you like how it turned out.",
        "Put this together for you!",
        "Just finished sketching it!"
    };
    return replies[seed % 8u];
}

static void format_dream_reply(char *out, size_t outsz, const char *title, uint32_t seed) {
    static const char * const fmts[10] = {
        "I dreamed up '%s'!",
        "I call this one '%s'.",
        "This one feels like '%s'.",
        "Let's call it '%s'.",
        "Here's a little dream I named '%s'.",
        "This piece came to me as '%s'.",
        "I painted something called '%s'.",
        "Woke up thinking of '%s'!",
        "I'm naming this one '%s'.",
        "Not sure why, but it's called '%s'."
    };
    snprintf(out, outsz, fmts[seed % 10u], title);
}

static const char *pick_lookup_prefix(uint32_t seed) {
    static const char * const pfxs[8] = {
        "Great question! ",
        "Good question! ",
        "Here's what I found: ",
        "Sure thing! ",
        "Let's see... ",
        "So, ",
        "Here you go: ",
        "Ah, yes: "
    };
    return pfxs[seed % 8u];
}

static void format_name_recall_reply(uint32_t seed, const char *name, char *out, int outsz) {
    static const char * const fmts[9] = {
        "Your name is %s!",
        "You're %s!",
        "You told me your name is %s!",
        "How could I forget, %s?",
        "It's %s!",
        "Of course, you're %s!",
        "I remember - you're %s!",
        "That's easy, %s!",
        "Still got it - %s!"
    };
    snprintf(out, (size_t)outsz, fmts[seed % 9u], name);
}

static int is_conversational_self_question(const char *q) {
    if (!q || !q[0]) return 0;
    return turn_contains_ci(q, "what did you ") || turn_contains_ci(q, "why did you ") ||
           turn_contains_ci(q, "how did you ") || turn_contains_ci(q, "what do you love") ||
           turn_contains_ci(q, "what do you like") || turn_contains_ci(q, "what do you think") ||
           turn_contains_ci(q, "what do you feel");
}

/* 3.6: Creative / playful / philosophical prompts that must NEVER be hijacked by
 * dry Wikipedia Factbook definitions (e.g., "give me a riddle" -> "A riddle is...",
 * "what is the meaning of life?" -> linguistics article, "short story" -> Factbook miss). */
static int run_neural_fallback_reply(TurnState *st, const char *seed_w,
                                     const TurnCallbacks *cb, TurnResult *res) {
    char rp_str[180];
    uint32_t r_ids[96];
    snprintf(rp_str, sizeof(rp_str), "<bos><user> %s <eos> <assistant> %s", res->norm_q, seed_w);
    int nr = bpe_encode(rp_str, r_ids, 96);
    if (nr < 4) return 0;
    infer_reset_kv();
    infer_set_prompt_tokens(r_ids, nr);
    infer_clear_turn_history();
    infer_set_topk(st->live_topk);
    infer_set_no_repeat_3gram(st->no_repeat_3gram);
    infer_set_temperature_q16(st->live_temp_q16);
    uint32_t rpos = 0;
    for (int i = 0; i < nr - 1 && rpos < 120; i++)
        infer_prefill(r_ids[i], rpos++);
    uint32_t rtok = infer_step(r_ids[nr - 1], rpos++);
    snprintf(res->answer, sizeof(res->answer), "%s", seed_w);
    int rlp = (int)strlen(res->answer);
    for (int rg = 0; rg < 42 && rpos < 166; rg++) {
        if (rtok == TOK_EOS || rtok == TOK_USER || rtok == TOK_PAD || rtok == TOK_TOOL)
            break;
        infer_record_gen_token(rtok);
        turn_append_bpe_piece(rtok, res->answer, &rlp, sizeof(res->answer));
        rtok = infer_step(rtok, rpos++);
    }
    res->tool_badge[0] = 0;
    res->used_tool = TURN_TOOL_NONE;
    if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
    infer_reset_kv();
    st->kv_pos = 0;
    st->name_in_kv = 0;
    return 1;
}

static int is_bare_pronoun_tail(const char *s) {
    if (!s) return 1;
    while (*s == ' ') s++;
    char buf[16];
    int n = 0;
    while (*s && n < 15) {
        char c = *s++;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c >= 'a' && c <= 'z') buf[n++] = c;
        else if (c == ' ' || c == '?' || c == '!' || c == '.') {
            if (n > 0) {
                while (*s == ' ' || *s == '?' || *s == '!' || *s == '.') s++;
                if (*s) return 0; /* more than one word -> not a bare pronoun */
                break;
            }
        } else {
            return 0;
        }
    }
    buf[n] = 0;
    if (n == 0) return 1;
    static const char * const prons[] = {
        "it", "that", "this", "he", "she", "they", "them", "him", "her",
        "there", "here", "one", "those", "these", NULL
    };
    for (int i = 0; prons[i]; i++)
        if (strcmp(buf, prons[i]) == 0) return 1;
    return 0;
}

static int is_creative_non_lookup(const char *q) {
    if (!q || !q[0]) return 0;
    static const char * const cw[] = {
        "short story", "tell me a story", "write a story", "bedtime story",
        "write a poem", "write a haiku", "give me a riddle", "tell me a riddle",
        "tell me a joke", "give me a joke", "short joke", "meaning of life",
        "name for my", "name for a", "nickname for", "another name",
        "who is it", "what is it", "who is he", "who is she", "what is that",
        "fuck", "shit", "bitch", "stfu", "wtf", NULL
    };
    for (int i = 0; cw[i]; i++)
        if (turn_contains_ci(q, cw[i])) return 1;
    return 0;
}

static int is_calc_question(const char *q) {
    if (!q || !q[0]) return 0;
    int has_digit = 0, has_sym = 0;
    for (const char *p = q; *p; p++) {
        if (*p >= '0' && *p <= '9') { has_digit = 1; continue; }
        if (*p == '+' || *p == '*' || *p == '/' || *p == '%') has_sym = 1;
        else if (*p == '-' && has_digit && (p[1] == ' ' || (p[1] >= '0' && p[1] <= '9'))) has_sym = 1;
        else if ((*p == 'x' || *p == 'X') && has_digit && p[1] >= '0' && p[1] <= '9') has_sym = 1;
        else if (*p == '=' && p[1] != 0) {
            for (const char *e = p + 1; *e; e++)
                if (*e >= '0' && *e <= '9') return 0;
        }
    }
    if (!has_digit) return 0;
    if (has_sym) return 1;
    static const char * const mw[] = {
        "plus", "minus", "times", "multiplied", "divided",
        "squared", "cubed", "half", "double", "subtract", "x", NULL
    };
    for (int i = 0; mw[i]; i++)
        if (contains_word_ci(q, mw[i])) return 1;
    return 0;
}

static int is_factual_lookup_question(const char *q) {
    if (!q || !q[0] || is_creative_non_lookup(q) || is_conversational_self_question(q)) return 0;
    for (const char *p = q; *p; p++)
        if (*p == '+' || *p == '*' || *p == '/' || *p == '=' || *p == '%') return 0;
    static const char * const blk[] = {
        "times", "plus", "minus", "divided", "sqrt", "squared",
        "my", "your", "yourself", "who am i", "are you", "about you",
        "what is up", "what's up", "the time", "the weather", NULL
    };
    for (int i = 0; blk[i]; i++)
        if (contains_word_ci(q, blk[i])) return 0;
    if (strstr(q, " - "))
        for (const char *p = q; *p; p++)
            if (*p >= '0' && *p <= '9') return 0;
    static const char * const leads[] = {
        "who is ", "who was ", "who are ", "who were ", "who's ",
        "what is ", "what was ", "what are ", "what were ", "what's ",
        "where is ", "where was ", "where are ", "where's ",
        "tell me about ", "tell me who ", "tell me what ",
        "define ", "lookup ", "explain ",
        "what do you know about ", "can you tell me about ", NULL
    };
    for (int i = 0; leads[i]; i++) {
        if (turn_str_starts_ci(q, leads[i])) {
            const char *tail = q + strlen(leads[i]);
            if (is_bare_pronoun_tail(tail)) return 0;
            return 1;
        }
    }
    return 0;
}

static void invent_short_title(const char *cap_prompt, uint32_t h_seed,
                               int max_words, int max_chars,
                               const char *fallback, char *out, int outsz) {
    uint32_t ids[56];
    int n_id = bpe_encode(cap_prompt, ids, 56);
    if (max_chars > 36) max_chars = 36;

    char raw[48];
    int rp = 0;
    raw[0] = 0;
    if (n_id >= 4 && !expert_uses_classic_emb()) {
        infer_reset_kv();
        infer_seed(h_seed);
        infer_set_cluster_k(SAMP_CLUSTER_K_DEFAULT);
        infer_set_prompt_tokens(ids, n_id);
        infer_clear_turn_history();
        infer_set_topk(10);
        infer_set_no_repeat_3gram(1);

        uint32_t pos = 0;
        for (int i = 0; i < n_id - 1 && pos < 120; i++)
            infer_prefill(ids[i], pos++);
        infer_set_temperature_q16(38011); /* 0.58 crisp English with strong title variety */
        uint32_t tok = infer_step(ids[n_id - 1], pos++);
        int words = 0;
        for (int g = 0; g < 16 && rp < max_chars; g++) {
            if (tok == TOK_EOS || tok == TOK_USER || tok == TOK_PAD || tok == TOK_TOOL)
                break;
            const char *pc = bpe_piece(tok);
            if (!pc || !pc[0] || pc[0] == '<') break;
            if ((pc[0] == '.' || pc[0] == '!' || pc[0] == '?' || pc[0] == '\n') && rp >= 4)
                break;
            infer_record_gen_token(tok);
            for (const char *c = pc; *c && rp < max_chars; c++) {
                char ch = *c;
                if (ch == '"' || ch == '\'' || ch == ':' || ch == '-' || ch == ',') continue;
                if (ch == ' ' && (rp == 0 || raw[rp - 1] == ' ')) continue;
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == ' ') {
                    if (ch == ' ') {
                        words++;
                        if (words >= max_words) break;
                    }
                    raw[rp++] = ch;
                    raw[rp] = 0;
                }
            }
            if (words >= max_words) break;
            tok = infer_step(tok, pos++);
        }
        infer_reset_kv();
    }
    while (rp > 0 && raw[rp - 1] == ' ') raw[--rp] = 0;
    if (rp >= max_chars - 1) {
        int cut = rp;
        while (cut > 6 && raw[cut - 1] != ' ') cut--;
        if (cut > 6) {
            raw[cut - 1] = 0;
            rp = cut - 1;
        }
    }

    const char *src = (rp >= 5) ? raw : fallback;
    int j = 0, cap_next = 1;
    for (int i = 0; src[i] && j < outsz - 1 && j < max_chars; i++) {
        char c = src[i];
        if (cap_next && c >= 'a' && c <= 'z') c = (char)(c - 32);
        else if (!cap_next && c >= 'A' && c <= 'Z') c = (char)(c + 32);
        cap_next = (c == ' ');
        out[j++] = c;
    }
    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = 0;
    static const char * const bad_end[] = { " Of", " And", " In", " The", " A", " At", " By", NULL };
    for (int b = 0; bad_end[b]; b++) {
        int bl = (int)strlen(bad_end[b]);
        if (j > bl + 4 && strcmp(out + j - bl, bad_end[b]) == 0) {
            j -= bl;
            out[j] = 0;
            break;
        }
    }
}

void turn_invent_art_title(const char *prompt, uint32_t vbl_salt, char *out, int outsz) {
    /* 100% Neural Model-Invented Title grounded in what the procedural DREAM
     * engine actually drew (tools_last_dream_traits()) — ZERO canned title lists! */
    const char *traits = tools_last_dream_traits();
    if (!traits || !traits[0]) traits = "colorful abstract geometry";

    uint32_t h_seed = turn_hash_str(prompt ? prompt : "") ^
                      turn_hash_str(traits) ^ (vbl_salt * 2654435761u) ^ 0x51A7BEEFu;
    char cap_prompt[168];
    snprintf(cap_prompt, sizeof(cap_prompt),
             "<bos><user> name this %s art piece in 3 words <eos> <assistant>", traits);
    invent_short_title(cap_prompt, h_seed, 4, 34, traits, out, outsz);
}

static void format_music_reply(char *out, int outsz, const char *title, uint32_t seed, int ai_composed) {
    if (!title || !title[0]) {
        snprintf(out, (size_t)outsz, ai_composed
            ? "Composed an original tune live on SPU!"
            : "Playing a tune from the CD library!");
        return;
    }
    if (ai_composed) {
        static const char * const cfmts[4] = {
            "Composed \"%s\" from scratch!",
            "Wrote \"%s\" live on the PS1 SPU!",
            "AI-composed \"%s\" for you!",
            "Here's an original track: \"%s\"!"
        };
        snprintf(out, (size_t)outsz, cfmts[seed % 4u], title);
    } else {
        static const char * const lfmts[4] = {
            "Playing \"%s\" from the CD library!",
            "Picked \"%s\" from the music library!",
            "Queued \"%s\" from the CD tunes!",
            "Found \"%s\" in the music library!"
        };
        snprintf(out, (size_t)outsz, lfmts[seed % 4u], title);
    }
}

static int infer_music_style_from_prompt(const char *p, int fallback_style) {
    static const struct { const char *kw; uint8_t sty; } M[] = {
        {"fanfare",1}, {"royal",1}, {"trumpet",1},
        {"victory",2}, {"triumph",2}, {"winner",2},
        {"boss",3}, {"battle",3}, {"fight",3}, {"combat",3},
        {"lullaby",4}, {"sleep",4}, {"bedtime",4},
        {"spooky",7}, {"haunt",7}, {"ghost",7}, {"creepy",7}, {"horror",7},
        {"jazz",11}, {"swing",11}, {"blues",11},
        {"sad",6}, {"melancholy",6}, {"lonely",6}, {"somber",6},
        {"scifi",9}, {"sci-fi",9}, {"space",9}, {"cosmic",9}, {"cyber",9},
        {"retro",8}, {"arcade",8}, {"8bit",8}, {"chiptune",8}, {"pixel",8},
        {"pirate",10}, {"adventure",10}, {"quest",10}, {"heroic",10}, {"epic",10},
        {"chill",5}, {"lofi",5}, {"lo-fi",5}, {"cozy",5}, {"campfire",5}, {"calm",5}, {"relax",5},
        {"happy",0}, {"joy",0}, {"upbeat",0}, {"cheerful",0}, {"sunny",0},
        {NULL, 0}
    };
    if (p && p[0]) {
        for (int i = 0; M[i].kw; i++) {
            if (turn_contains_ci(p, M[i].kw)) return (int)M[i].sty;
        }
    }
    return (fallback_style >= 0 && fallback_style < 12) ? fallback_style : 5;
}

void turn_invent_music_title(const char *prompt, int style, uint32_t vbl_salt, char *out, int outsz) {
    /* 100% Neural Model-Invented Song Title from E02_COMPOSER grounded in tune style/vibe! */
    static const char * const vibes[12][3] = {
        { "bright", "sunny", "upbeat" },
        { "royal", "grand", "heroic" },
        { "triumphant", "glorious", "champion" },
        { "fierce", "intense", "battle" },
        { "gentle", "sleepy", "dreamy" },
        { "lofi", "relaxed", "cozy" },
        { "melancholy", "wistful", "somber" },
        { "haunted", "eerie", "ghostly" },
        { "arcade", "pixel", "chip" },
        { "cosmic", "space", "orbital" },
        { "epic", "quest", "heroic" },
        { "smooth", "swing", "midnight" }
    };
    int sidx = infer_music_style_from_prompt(prompt, style);
    const char *sty = sound_style_name(sidx);
    uint32_t h_seed = turn_hash_str(prompt ? prompt : "") ^
                      turn_hash_str(sty) ^ (vbl_salt * 2654435761u) ^ 0x4D555349u;
    const char *vibe = vibes[sidx][h_seed % 3u];

    char cap_prompt[128];
    snprintf(cap_prompt, sizeof(cap_prompt),
             "<bos><user> name this %s %s tune in 3 words <eos> <assistant>", sty, vibe);
    char fb[24];
    snprintf(fb, sizeof(fb), "%s %s", vibe, sty);
    invent_short_title(cap_prompt, h_seed, 3, 21, fb, out, outsz);
}

static int is_common_non_name(const char *w) {
    char lo[24];
    int n = 0;
    for (; w[n] && n < 22; n++) {
        char c = w[n];
        if (c >= 'A' && c <= 'Z') c += 32;
        lo[n] = c;
    }
    lo[n] = 0;
    static const char * const stop[] = {
        "good","fine","okay","ok","great","well","tired","happy","sad","mad","angry",
        "sorry","ready","bored","hungry","done","back","here","there","new","lost",
        "sure","not","just","going","doing","looking","asking","trying","home","out",
        "cool","sick","busy","free","late","right","wrong","cold","hot","warm","glad",
        "proud","scared","worried","stressed","excited","confused","amazed","awesome",
        "terrible","awful","alright","me","you","him","her","it","them","yes","no",
        "true","false","real","fake","dark","light","early","raining","sunny","fun",
        "nice","bad","hard","easy","fast","slow","big","small","old","working","broken",
        "a","an","the","so","very","really","still","just","only","in","on","at","from",
        NULL
    };
    for (int i = 0; stop[i]; i++) {
        if (!strcmp(lo, stop[i])) return 1;
    }
    return 0;
}

static int normalize_and_detect_name(const char *in, char *out, int outsz) {
    /* Lowercase prompt fed to the neural model so Sentence-Case PC typing ("Who is...",
     * "What is 9 + 10?") matches the lowercase PS1 Page-0 keyboard distribution that
     * E00_GENERAL's 130K LOOKUP / 20K CALC / 15K Memory examples were trained on.
     * Detected user/pet names are re-capitalized immediately below! */
    int i = 0;
    for (; in[i] && i < outsz - 1; i++) {
        char c = in[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        out[i] = c;
    }
    out[i] = 0;
    int captured = 0;
    static const char * const cues[] = { "name is ", "call me ", "named ", NULL };
    for (int c = 0; cues[c]; c++) {
        int cl = (int)strlen(cues[c]);
        for (int j = 0; out[j]; j++) {
            int m = 1;
            for (int k = 0; k < cl; k++) {
                char a = out[j + k];
                if (a >= 'A' && a <= 'Z') a += 32;
                if (a != cues[c][k]) { m = 0; break; }
            }
            if (m && ((out[j + cl] >= 'a' && out[j + cl] <= 'z') ||
                      (out[j + cl] >= 'A' && out[j + cl] <= 'Z'))) {
                if (out[j + cl] >= 'a' && out[j + cl] <= 'z')
                    out[j + cl] = (char)(out[j + cl] - 32);
                if (c == 0 || c == 1) {
                    char uname[32];
                    int u = 0;
                    while (out[j + cl + u] && out[j + cl + u] != ' ' &&
                           out[j + cl + u] != '.' && out[j + cl + u] != '!' &&
                           out[j + cl + u] != '?' && out[j + cl + u] != ',' && u < 30) {
                        uname[u] = out[j + cl + u];
                        u++;
                    }
                    uname[u] = 0;
                    if (uname[0] && !is_common_non_name(uname)) {
                        memcard_set_user_name(uname);
                        captured = 1;
                    }
                }
            }
        }
    }
    /* 3.1.2: Also capture short self-introductions like "i'm Ethan!", "hi i am Ethan", "it's Ethan" */
    if (!captured) {
        static const char * const scues[] = { "i'm ", "i am ", "im ", "it's ", "its ", NULL };
        for (int c = 0; scues[c] && !captured; c++) {
            int cl = (int)strlen(scues[c]);
            for (int j = 0; out[j]; j++) {
                if (j > 0 && out[j - 1] != ' ' && out[j - 1] != ',') continue;
                int m = 1;
                for (int k = 0; k < cl; k++) {
                    char a = out[j + k];
                    if (a >= 'A' && a <= 'Z') a += 32;
                    if (a != scues[c][k]) { m = 0; break; }
                }
                if (!m) continue;
                const char *w = out + j + cl;
                int u = 0;
                char uname[24];
                while (w[u] && ((w[u] >= 'a' && w[u] <= 'z') || (w[u] >= 'A' && w[u] <= 'Z')) && u < 18) {
                    uname[u] = w[u];
                    u++;
                }
                uname[u] = 0;
                char tail = w[u];
                /* Only capture when it ends the clause (end / . / ! / , / " and ") and isn't a common adjective/verb */
                if (u >= 2 && (tail == 0 || tail == '.' || tail == '!' || tail == ',' ||
                               turn_pay_starts_ci(w + u, "and"))) {
                    if (!is_common_non_name(uname)) {
                        if (uname[0] >= 'a' && uname[0] <= 'z') uname[0] = (char)(uname[0] - 32);
                        if (out[j + cl] >= 'a' && out[j + cl] <= 'z')
                            out[j + cl] = (char)(out[j + cl] - 32);
                        memcard_set_user_name(uname);
                        captured = 1;
                        break;
                    }
                }
            }
        }
    }
    return captured;
}

void turn_normalize_prompt_names(const char *in, char *out, int outsz) {
    (void)normalize_and_detect_name(in, out, outsz);
}

static void build_fallback_dream_art(const char *prompt, uint32_t vbl_salt,
                                     const TurnCallbacks *cb, TurnResult *res,
                                     char *title_out, int tsz) {
    uint32_t h = turn_hash_str(prompt) ^ (vbl_salt * 2654435761u);
    tools_set_seed(h);
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "DREAM %u", (unsigned)h);
    char dummy[64];
    if (tools_exec(cmd, dummy, sizeof(dummy)) == 0) {
        turn_invent_art_title(prompt, vbl_salt, title_out, tsz);
        strncpy(res->art_title, title_out, sizeof(res->art_title) - 1);
        res->art_title[sizeof(res->art_title) - 1] = 0;
        res->art_pending = 1;
        if (cb && cb->on_art_ready) cb->on_art_ready(title_out);
    }
}

static void emit_live_tool_status(const uint32_t *payload, int npay, const TurnCallbacks *cb) {
    if (!cb || !cb->on_status) return;
    char buf[48];
    int bp = 0;
    buf[0] = 0;
    for (int i = 0; i < npay && bp < (int)sizeof(buf) - 2; i++) {
        const char *pc = bpe_piece(payload[i]);
        while (*pc && bp < (int)sizeof(buf) - 1) buf[bp++] = *pc++;
        buf[bp] = 0;
    }
    const char *p = buf;
    while (*p == ' ') p++;
    char msg[44];
    if (turn_pay_starts_ci(p, "draw2") || turn_pay_starts_ci(p, "draw") || turn_pay_starts_ci(p, "scene")) {
        snprintf(msg, sizeof(msg), "Drawing on GPU (%d)...", npay);
    } else if (turn_pay_starts_ci(p, "dream")) {
        snprintf(msg, sizeof(msg), "Dreaming art (%d)...", npay);
    } else if (turn_pay_starts_ci(p, "play_music") || turn_pay_starts_ci(p, "compose") ||
               turn_pay_starts_ci(p, "melody") || turn_pay_starts_ci(p, "jam")) {
        snprintf(msg, sizeof(msg), "Composing melody...");
    } else if (turn_pay_starts_ci(p, "calc")) {
        snprintf(msg, sizeof(msg), "Calculating...");
    } else if (turn_pay_starts_ci(p, "convert")) {
        snprintf(msg, sizeof(msg), "Converting units...");
    } else if (turn_pay_starts_ci(p, "lookup") || turn_pay_starts_ci(p, "define")) {
        const char *arg = p;
        while (*arg && *arg != ' ') arg++;
        while (*arg == ' ') arg++;
        if (*arg) {
            char qshort[16];
            strncpy(qshort, arg, 14);
            qshort[14] = 0;
            snprintf(msg, sizeof(msg), "Looking up '%s'...", qshort);
        } else {
            snprintf(msg, sizeof(msg), "Looking up Factbook...");
        }
    } else {
        snprintf(msg, sizeof(msg), "Using tool...");
    }
    cb->on_status(msg, npay, 140);
}

static void prefill_tokens_live(const uint32_t *ids, int n, uint32_t *pos,
                                const char *label, const TurnCallbacks *cb) {
    uint32_t ctx_lim = infer_ctx_max() - 8;
    int tot = n > 0 ? n : 1;
    int i = 0;
    while (i < n && *pos < ctx_lim) {
        int rem_n = n - i;
        int rem_ctx = (int)(ctx_lim - *pos);
        int chunk = (rem_n >= 3 && rem_ctx >= 3) ? 3 : 1;
        if (cb && cb->on_status) {
            char msg[44];
            snprintf(msg, sizeof(msg), "%s %d/%d", label, i + chunk, n);
            cb->on_status(msg, i + chunk, tot);
        }
        if (chunk == 3) {
            infer_prefill_batch(ids + i, 3, *pos);
            *pos += 3;
        } else {
            infer_prefill(ids[i], (*pos)++);
        }
        i += chunk;
    }
}

static int turn_is_explicit_dream_request(const char *q) {
    if (!q || !q[0] || turn_is_question_lead(q) || turn_is_music_surprise(q)) return 0;
    if (turn_str_starts_ci(q, "dream") || turn_str_starts_ci(q, "surprise me")) return 1;
    static const char * const dw[] = {
        "dream something", "dream art", "dream for me", "dream up",
        "draw a dream", "paint a dream", "make a dream", "create a dream",
        "show me a dream", "give me a dream", "improvise art",
        "draw something random", "paint something random", "abstract art",
        "procedural art", "random art", "random dream", "pure dream",
        "random geometry", "random drawing", NULL
    };
    for (int i = 0; dw[i]; i++)
        if (turn_contains_ci(q, dw[i])) return 1;
    return 0;
}

static const char *pick_neural_draw_reply(uint32_t seed) {
    static const char * const replies[7] = {
        "I drew that one from scratch!",
        "Gave it my best shot from scratch!",
        "Sketched that myself, shape by shape!",
        "Tried drawing that one by hand!",
        "Here's my take on it!",
        "Put that together from memory!",
        "Had a go at drawing it myself!"
    };
    return replies[seed % 7u];
}

static void clean_neural_draw_prompt(const char *in, char *out, int outsz) {
    /* Strip explicit neural-draw wrapper words ("neural ", "raw ", " yourself",
     * " from scratch", " by hand") so E03_NEURAL_DRAW sees crisp "draw X" grammar! */
    char tmp[112];
    int n = 0;
    for (int i = 0; in && in[i] && n < 110; i++) {
        char c = in[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        tmp[n++] = c;
    }
    tmp[n] = 0;
    const char *p = tmp;
    while (*p == ' ') p++;
    if (strncmp(p, "please ", 7) == 0) p += 7;
    if (strncmp(p, "neural ", 7) == 0) p += 7;
    else if (strncmp(p, "raw ", 4) == 0) p += 4;
    if (strncmp(p, "draw from scratch ", 18) == 0) {
        snprintf(out, (size_t)outsz, "draw %s", p + 18);
    } else if (strncmp(p, "draw ", 5) == 0 || strncmp(p, "paint ", 6) == 0 ||
               strncmp(p, "sketch ", 7) == 0) {
        strncpy(out, p, (size_t)(outsz - 1));
        out[outsz - 1] = 0;
    } else {
        snprintf(out, (size_t)outsz, "draw %s", p);
    }
    static const char * const tails[] = {
        " from scratch", " yourself", " by hand", " on ps1", " please", NULL
    };
    for (int pass = 0; pass < 2; pass++) {
        int l = (int)strlen(out);
        while (l > 0 && (out[l - 1] == ' ' || out[l - 1] == '?' || out[l - 1] == '!'))
            out[--l] = 0;
        for (int t = 0; tails[t]; t++) {
            int tl = (int)strlen(tails[t]);
            if (l > tl + 4 && strcmp(out + l - tl, tails[t]) == 0) {
                out[l - tl] = 0;
                break;
            }
        }
    }
}

static void clean_art_display_title(const char *raw, char *out, int outsz) {
    /* Strip leading/trailing draw wrappers and Title-Case cleanly before
     * storing into art_title[48] so PS1 Art View, MC Gallery, and web exports
     * never waste characters on "neural draw " or chop subjects mid-word. */
    if (!out || outsz <= 1) return;
    out[0] = 0;
    if (!raw || !raw[0]) return;
    char tmp[112];
    int n = 0;
    for (int i = 0; raw[i] && n < 110; i++) tmp[n++] = raw[i];
    tmp[n] = 0;
    char *p = tmp;
    static const char * const leads[] = {
        "please ", "can you ", "could you ", "neural ", "freehand ", "raw ",
        "draw from scratch ", "draw ", "sketch ", "paint ", "make ", "create ",
        "show me ", "me ", NULL
    };
    for (int pass = 0; pass < 4; pass++) {
        while (*p == ' ') p++;
        int hit = 0;
        for (int k = 0; leads[k]; k++) {
            int ll = (int)strlen(leads[k]);
            if (turn_str_starts_ci(p, leads[k])) {
                p += ll;
                hit = 1;
                break;
            }
        }
        if (!hit) break;
    }
    static const char * const tails[] = {
        " from scratch", " yourself", " by hand", " on ps1", " please", NULL
    };
    for (int pass = 0; pass < 2; pass++) {
        int l = (int)strlen(p);
        while (l > 0 && (p[l - 1] == ' ' || p[l - 1] == '?' || p[l - 1] == '!' || p[l - 1] == '.'))
            p[--l] = 0;
        for (int t = 0; tails[t]; t++) {
            int tl = (int)strlen(tails[t]);
            if (l > tl + 2 && turn_str_starts_ci(p + l - tl, tails[t])) {
                p[l - tl] = 0;
                break;
            }
        }
    }
    while (*p == ' ') p++;
    if (!*p) p = tmp;
    int wi = 0, new_word = 1;
    for (; *p && wi < outsz - 1; p++) {
        char c = *p;
        if (new_word && c >= 'a' && c <= 'z') c = (char)(c - 32);
        out[wi++] = c;
        new_word = (c == ' ' || c == '-');
    }
    if (*p && *p != ' ') {
        int cut = wi;
        while (cut > 12 && out[cut - 1] != ' ') cut--;
        if (cut > 12) wi = cut - 1;
    }
    while (wi > 0 && out[wi - 1] == ' ') wi--;
    out[wi] = 0;
}

static int run_e03_neural_draw_attempt(TurnState *st, const char *raw_input,
                                       uint32_t vbl_salt, const TurnCallbacks *cb,
                                       TurnResult *res) {
    if (!expert_find_by_id(3)) return 0;
    if (expert_active_id() != 3) {
        int hit = 0;
        if (cb && cb->on_status) cb->on_status("Loading Neural Draw...", 0, 1);
        if (expert_switch(3, cb ? cb->on_swap_progress : NULL, &hit) != 0) return 0;
        res->swapped_expert   = 1;
        res->was_l2_hit       = hit;
        res->active_expert_id = 3;
        st->kv_pos            = 0;
        st->name_in_kv        = 0;
    }
    infer_set_cluster_k(st->cluster_k);
    infer_reset_kv();

    char clean_q[128];
    clean_neural_draw_prompt(res->norm_q[0] ? res->norm_q : raw_input, clean_q, sizeof(clean_q));

    char pstr[180];
    snprintf(pstr, sizeof(pstr), "<bos><user> %s <eos> <assistant><tool> DRAW2", clean_q);
    uint32_t ids[96];
    int n_id = bpe_encode(pstr, ids, 96);
    uint32_t ctx_lim = infer_ctx_max() - 8;
    if (n_id < 4 || (uint32_t)n_id + 16 >= ctx_lim) return 0;

    infer_set_prompt_tokens(ids, n_id);
    infer_clear_turn_history();
    infer_set_topk(4);
    infer_set_no_repeat_3gram(0);

    uint32_t pos = 0;
    for (int i = 0; i < n_id - 1 && pos < ctx_lim; i++)
        infer_prefill(ids[i], pos++);
    /* Crisp near-greedy coordinate decoding (temp = 0.10) prevents random shape drift */
    infer_set_temperature_q16(6554);
    if (cb && cb->on_status) cb->on_status("Neural drawing...", 0, 120);
    uint32_t next = infer_step(ids[n_id - 1], pos++);
    res->gen_toks++;

    char *pay = res->tool_payload;
    strcpy(pay, "DRAW2");
    int pp = 5;
    for (int step = 0; step < 130 && pos < ctx_lim; step++) {
        if (next == TOK_TOOL_END || next == TOK_EOS || next == TOK_USER) break;
        const char *pc = bpe_piece(next);
        int l = (int)strlen(pc);
        if (pp + l < (int)sizeof(res->tool_payload) - 1) {
            memcpy(pay + pp, pc, (size_t)l);
            pp += l;
            pay[pp] = 0;
        }
        if (cb && cb->on_status && (step & 3) == 0) {
            char msg[44];
            snprintf(msg, sizeof(msg), "Neural drawing (%d)...", step + 1);
            cb->on_status(msg, step + 1, 130);
        }
        next = infer_step(next, pos++);
        res->gen_toks++;
    }
    int rc = tools_exec(pay, res->tool_raw_ans, sizeof(res->tool_raw_ans));
    if (rc == 0 && !tools_last_draw_was_dream() && tools_draw_count() >= 3) {
        char title[48];
        clean_art_display_title(raw_input, title, sizeof(title));
        strncpy(res->art_title, title, sizeof(res->art_title) - 1);
        res->art_title[sizeof(res->art_title) - 1] = 0;
        res->art_pending = 1;
        strcpy(res->tool_badge, "[NEURAL DRAW]");
        if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
        if (cb && cb->on_art_ready)  cb->on_art_ready(title);
        snprintf(res->answer, sizeof(res->answer), "%s",
                 pick_neural_draw_reply(vbl_salt ^ turn_hash_str(raw_input)));
        res->used_tool = TURN_TOOL_DRAW;
        if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
        infer_reset_kv();
        st->kv_pos = 0;
        st->name_in_kv = 0;
        return 1;
    }
    return 0;
}

static void run_neural_dream_art(TurnState *st, const char *raw_input,
                                 uint32_t pos_after_asst, uint32_t vbl_salt,
                                 const TurnCallbacks *cb, TurnResult *res) {
    if (turn_is_neural_draw_request(raw_input) && expert_find_by_id(3)) {
        if (run_e03_neural_draw_attempt(st, raw_input, vbl_salt, cb, res)) return;
    }
    if (turn_is_explicit_dream_request(raw_input)) {
        char title[48];
        title[0] = 0;
        build_fallback_dream_art(raw_input, vbl_salt, cb, res, title, sizeof(title));
        strcpy(res->tool_badge, "[DREAM]");
        if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
        format_dream_reply(res->answer, sizeof(res->answer), title, vbl_salt ^ turn_hash_str(title));
        res->used_tool = TURN_TOOL_DREAM_FALLBACK;
        if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
        infer_reset_kv();
        st->kv_pos = 0;
        st->name_in_kv = 0;
        return;
    }
    uint32_t ctx_lim = infer_ctx_max() - 8;
    uint32_t pos = pos_after_asst;
    uint32_t hdr_ids[8];
    int use_scene = !expert_uses_classic_emb();
    int nh = bpe_encode(use_scene ? "<tool> SCENE" : "<tool> DRAW2", hdr_ids, 8);
    if (nh < 2 || pos + (uint32_t)nh + 12 >= ctx_lim) {
        char title[40];
        title[0] = 0;
        build_fallback_dream_art(raw_input, vbl_salt, cb, res, title, sizeof(title));
        format_dream_reply(res->answer, sizeof(res->answer), title, vbl_salt ^ turn_hash_str(title));
        res->used_tool = TURN_TOOL_DREAM_FALLBACK;
        if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
        return;
    }
    if (cb && cb->on_status) {
        cb->on_status(use_scene ? "Drawing scene..." : "Dreaming art...", 0, use_scene ? 24 : 120);
    }
    for (int i = 0; i < nh - 1 && pos < ctx_lim; i++)
        infer_prefill(hdr_ids[i], pos++);
    infer_set_temperature_q16(use_scene ? SAMP_TEMP_TOOL_DRAW_Q16 : SAMP_TEMP_NEURAL_DREAM_Q16);
    uint32_t next = infer_step(hdr_ids[nh - 1], pos++);
    res->gen_toks++;

    char *pay = res->tool_payload;
    strcpy(pay, use_scene ? "SCENE" : "DRAW2");
    int pp = (int)strlen(pay);
    int max_steps = use_scene ? 24 : 120;
    for (int step = 0; step < max_steps && pos < ctx_lim; step++) {
        if (next == TOK_TOOL_END || next == TOK_EOS || next == TOK_USER) break;
        const char *pc = bpe_piece(next);
        int l = (int)strlen(pc);
        if (pp + l < (int)sizeof(res->tool_payload) - 1) {
            memcpy(pay + pp, pc, (size_t)l);
            pp += l;
            pay[pp] = 0;
        }
        if (cb && cb->on_status && (step & 3) == 0) {
            char msg[44];
            snprintf(msg, sizeof(msg), use_scene ? "Drawing scene (%d)..." : "Dreaming art (%d)...", step + 1);
            cb->on_status(msg, step + 1, use_scene ? 24 : 120);
        }
        next = infer_step(next, pos++);
        res->gen_toks++;
    }

    char title[40];
    int scene_ok = 0;
    int rc_draw = tools_exec(pay, res->tool_raw_ans, sizeof(res->tool_raw_ans));
    /* Rescue empty/unmatched SCENE (e.g. "SCENE space ") using raw_input + detected backdrop */
    if (use_scene && (rc_draw != 0 || tools_last_draw_was_dream()) &&
        !turn_is_explicit_dream_request(raw_input) &&
        !turn_contains_ci(raw_input, "something") && !turn_contains_ci(raw_input, "anything") &&
        !st->is_selftest) {
        const char *bg = "day";
        static const char * const bg_kw[] = {
            "space", "night", "sunset", "ocean", "underwater", "forest", "desert",
            "snow", "beach", "city", "meadow", "cave", "dawn", "storm", "cyber", NULL
        };
        for (int b = 0; bg_kw[b]; b++) {
            if (turn_contains_ci(raw_input, bg_kw[b])) {
                bg = !strcmp(bg_kw[b], "underwater") ? "ocean" : bg_kw[b];
                break;
            }
        }
        char try_scene[168];
        snprintf(try_scene, sizeof(try_scene), "SCENE %s %s", bg, raw_input);
        if (tools_exec(try_scene, res->tool_raw_ans, sizeof(res->tool_raw_ans)) == 0 &&
            !tools_last_draw_was_dream() && tools_draw_count() >= 3) {
            strncpy(pay, try_scene, sizeof(res->tool_payload) - 1);
            pay[sizeof(res->tool_payload) - 1] = 0;
            rc_draw = 0;
        }
    }
    if (rc_draw == 0 && tools_draw_count() >= 3 && (!use_scene || !tools_last_draw_was_dream())) {
        scene_ok = use_scene && !tools_last_draw_was_dream();
        if (scene_ok) {
            clean_art_display_title(raw_input, title, sizeof(title));
        } else {
            turn_invent_art_title(raw_input, vbl_salt, title, sizeof(title));
        }
        strncpy(res->art_title, title, sizeof(res->art_title) - 1);
        res->art_title[sizeof(res->art_title) - 1] = 0;
        res->art_pending = 1;
        if (cb && cb->on_art_ready) cb->on_art_ready(title);
    } else {
        /* Phase 1D: Honest Neural Draw fallback when OBJECTS.BIN misses a named subject! */
        if (use_scene && !turn_is_explicit_dream_request(raw_input) &&
            !turn_contains_ci(raw_input, "something") && !turn_contains_ci(raw_input, "anything") &&
            !turn_contains_ci(raw_input, "abstract") && !turn_contains_ci(raw_input, "random") &&
            !st->is_selftest && expert_find_by_id(3)) {
            if (run_e03_neural_draw_attempt(st, raw_input, vbl_salt, cb, res)) return;
        }
        turn_invent_art_title(raw_input, vbl_salt, title, sizeof(title));
        build_fallback_dream_art(raw_input, vbl_salt, cb, res, title, sizeof(title));
    }
    if (scene_ok) {
        strcpy(res->tool_badge, "[ART LIB]");
        if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
        snprintf(res->answer, sizeof(res->answer), "%s", pick_draw_reply(vbl_salt ^ turn_hash_str(raw_input)));
        res->used_tool = TURN_TOOL_DRAW;
    } else {
        strcpy(res->tool_badge, "[DREAM]");
        if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
        format_dream_reply(res->answer, sizeof(res->answer), title, vbl_salt ^ turn_hash_str(title));
        res->used_tool = TURN_TOOL_DREAM_FALLBACK;
    }
    if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
    /* M3.5: Cache compact <=30-tok LOOKUP/CALC snippet in C (0s cost on Turn 1),
     * injected only if Turn N+1 is a non-tool referential follow-up. */
    if (res->used_tool == TURN_TOOL_LOOKUP || res->used_tool == TURN_TOOL_CALC) {
        save_turn_digest(st, res->norm_q, res->answer, res->used_tool == TURN_TOOL_LOOKUP);
    }
    infer_reset_kv();
    st->kv_pos = 0;
    st->name_in_kv = 0;
}

static void run_neural_compose(TurnState *st, const char *raw_input,
                               uint32_t pos_after_asst, uint32_t vbl_salt,
                               const TurnCallbacks *cb, TurnResult *res) {
    uint32_t ctx_lim = infer_ctx_max() - 8;
    uint32_t pos = pos_after_asst;
    uint32_t hdr_ids[8];
    int nh = bpe_encode("<tool> compose", hdr_ids, 8);
    if (nh < 2 || pos + (uint32_t)nh + 12 >= ctx_lim) {
        strcpy(res->tool_payload, "compose happy C5 8 E5 8 G5 8 C6 14");
    } else {
        if (cb && cb->on_status) cb->on_status("Composing melody...", 0, 28);
        for (int i = 0; i < nh - 1 && pos < ctx_lim; i++)
            infer_prefill(hdr_ids[i], pos++);
        infer_set_temperature_q16(SAMP_TEMP_TOOL_MUSIC_Q16);
        uint32_t next = infer_step(hdr_ids[nh - 1], pos++);
        res->gen_toks++;

        char *pay = res->tool_payload;
        strcpy(pay, "compose");
        int pp = 7;
        for (int step = 0; step < 36 && pos < ctx_lim; step++) {
            if (next == TOK_TOOL_END || next == TOK_EOS || next == TOK_USER) break;
            const char *pc = bpe_piece(next);
            int l = (int)strlen(pc);
            if (pp + l < (int)sizeof(res->tool_payload) - 1) {
                memcpy(pay + pp, pc, (size_t)l);
                pp += l;
                pay[pp] = 0;
            }
            next = infer_step(next, pos++);
            res->gen_toks++;
        }
    }
    int arc = tools_exec(res->tool_payload, res->tool_raw_ans, sizeof(res->tool_raw_ans));
    if (arc != 0) {
        strcpy(res->tool_payload, "compose chill C5 10 E5 10 G5 10 A5 12 G5 16");
        arc = tools_exec(res->tool_payload, res->tool_raw_ans, sizeof(res->tool_raw_ans));
    }
    strcpy(res->tool_badge, "[AI COMPOSE]");
    if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
    res->used_tool = TURN_TOOL_SOUND;
    if (arc == 0) {
        if (st->is_selftest) {
            snprintf(res->answer, sizeof(res->answer), "Playing your tune on the PlayStation SPU!");
        } else {
            char mtitle[28];
            mtitle[0] = 0;
            turn_invent_music_title(raw_input, sound_last_style(), vbl_salt, mtitle, sizeof(mtitle));
            strncpy(res->music_title, mtitle, sizeof(res->music_title) - 1);
            res->music_title[sizeof(res->music_title) - 1] = 0;
            format_music_reply(res->answer, sizeof(res->answer), mtitle,
                               vbl_salt ^ turn_hash_str(mtitle), 1);
        }
    } else {
        snprintf(res->answer, sizeof(res->answer), "Could not play that melody.");
    }
    if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
    infer_reset_kv();
    st->kv_pos = 0;
    st->name_in_kv = 0;
}

static void finalize_tool_payload(TurnState *st, const char *raw_input,
                                  const uint32_t *payload, int npay,
                                  uint32_t vbl_salt, const TurnCallbacks *cb,
                                  TurnResult *res) {
    char *pay = res->tool_payload;
    int pp = 0;
    pay[0] = 0;
    for (int i = 0; i < npay && pp < (int)sizeof(res->tool_payload) - 16; i++) {
        const char *pc = bpe_piece(payload[i]);
        int l = (int)strlen(pc);
        if (pp + l < (int)sizeof(res->tool_payload) - 1) {
            memcpy(pay + pp, pc, (size_t)l);
            pp += l;
            pay[pp] = 0;
        }
    }
    int is_dream = turn_pay_starts_ci(pay, "dream") ||
                   (turn_is_explicit_dream_request(raw_input) &&
                    (turn_pay_starts_ci(pay, "scene") || turn_pay_starts_ci(pay, "draw")));
    if (is_dream && !turn_pay_starts_ci(pay, "dream")) {
        snprintf(pay, sizeof(res->tool_payload), "DREAM %u",
                 (unsigned)(turn_hash_str(raw_input) ^ (vbl_salt * 2654435761u)));
    }
    int is_draw  = turn_pay_starts_ci(pay, "draw") || turn_pay_starts_ci(pay, "draw2") ||
                   turn_pay_starts_ci(pay, "scene") || is_dream;
    int is_snd   = turn_pay_starts_ci(pay, "play_music") || turn_pay_starts_ci(pay, "compose") ||
                   turn_pay_starts_ci(pay, "melody") || turn_pay_starts_ci(pay, "jam");
    int is_solve   = turn_pay_starts_ci(pay, "solve");
    int is_science = turn_pay_starts_ci(pay, "science") || turn_contains_ci(pay, "science");
    int is_calc    = turn_pay_starts_ci(pay, "calc") || turn_pay_starts_ci(pay, "convert") || is_solve;

    char *ans = res->tool_raw_ans;
    ans[0] = 0;
    int arc = -1;
    /* Phase 3A: For SOLVE, prefer raw_input when it already has '=' (prevents BPE digit drop),
     * else run the model's translated SOLVE payload (e.g. from word problems). */
    if (is_solve && raw_input && strchr(raw_input, '=')) {
        char raw_sv[180];
        snprintf(raw_sv, sizeof(raw_sv), "solve %s", raw_input);
        arc = tools_exec(raw_sv, ans, sizeof(res->tool_raw_ans));
    }
    /* 3.6 / 4.0: For CALC, prefer raw_input directly on direct arithmetic/percent expressions
     * (prevents tiny-model BPE digit drops like "1994 times 33"), while allowing neural word-
     * problem translations (parenthesized payloads or long English sentences) to evaluate pay first! */
    if (arc != 0 && turn_pay_starts_ci(pay, "calc") && raw_input) {
        int has_digit = 0, words = 0, in_w = 0;
        for (const char *p = raw_input; *p; p++) {
            if (*p >= '0' && *p <= '9') has_digit = 1;
            if (*p == ' ') in_w = 0;
            else if (!in_w) { in_w = 1; words++; }
        }
        int pay_has_paren = (strchr(pay, '(') != NULL);
        if (has_digit && !(pay_has_paren && words > 5)) {
            char raw_calc[180];
            snprintf(raw_calc, sizeof(raw_calc), "calc %s", raw_input);
            arc = tools_exec(raw_calc, ans, sizeof(res->tool_raw_ans));
        }
    }
    if (arc != 0 && !st->is_selftest && !is_draw && !is_snd && !is_calc && !is_science &&
        is_factual_lookup_question(raw_input)) {
        char raw_lk[180];
        snprintf(raw_lk, sizeof(raw_lk), "lookup %s", raw_input);
        arc = tools_exec(raw_lk, ans, sizeof(res->tool_raw_ans));
    }
    if (arc != 0) {
        arc = tools_exec(pay, ans, sizeof(res->tool_raw_ans));
    }

    /* If E01_ARTIST emitted DREAM or an empty SCENE ("SCENE space ") on an explicit named draw
     * ("draw earth", "draw earth in space", "draw a cat"), rescue via SCENE <bg> <raw_input>! */
    if (is_draw && (is_dream || tools_last_draw_was_dream()) &&
        !turn_is_explicit_dream_request(raw_input) &&
        !turn_contains_ci(raw_input, "something") && !turn_contains_ci(raw_input, "anything") &&
        !st->is_selftest) {
        const char *bg = "day";
        static const char * const bg_kw[] = {
            "space", "night", "sunset", "ocean", "underwater", "forest", "desert",
            "snow", "beach", "city", "meadow", "cave", "dawn", "storm", "cyber", NULL
        };
        for (int b = 0; bg_kw[b]; b++) {
            if (turn_contains_ci(raw_input, bg_kw[b])) {
                bg = !strcmp(bg_kw[b], "underwater") ? "ocean" : bg_kw[b];
                break;
            }
        }
        char try_scene[168];
        snprintf(try_scene, sizeof(try_scene), "SCENE %s %s", bg, raw_input);
        if (tools_exec(try_scene, ans, sizeof(res->tool_raw_ans)) == 0 &&
            !tools_last_draw_was_dream() && tools_draw_count() >= 3) {
            strncpy(pay, try_scene, sizeof(res->tool_payload) - 1);
            pay[sizeof(res->tool_payload) - 1] = 0;
            is_dream = 0;
            arc = 0;
        } else if (!turn_contains_ci(raw_input, "abstract") &&
                   !turn_contains_ci(raw_input, "random") &&
                   expert_find_by_id(3)) {
            /* Phase 1D: OBJECTS.BIN missed this named subject -> let E03_NEURAL_DRAW try from scratch! */
            if (run_e03_neural_draw_attempt(st, raw_input, vbl_salt, cb, res)) return;
        }
    }

    /* Emit honest final tool badge AFTER any DREAM/empty-SCENE rescue so chat always matches art! */
    int is_ai_compose = turn_pay_starts_ci(pay, "compose") || turn_pay_starts_ci(pay, "jam");
    if (is_draw && (is_dream || tools_last_draw_was_dream())) {
        strcpy(res->tool_badge, "[DREAM]");
    } else if (is_draw && turn_pay_starts_ci(pay, "draw2") && expert_active_id() == 3) {
        strcpy(res->tool_badge, "[NEURAL DRAW]");
    } else if (is_snd) {
        strcpy(res->tool_badge, is_ai_compose ? "[AI COMPOSE]" : "[MUSIC LIB]");
    } else if (is_science) {
        strcpy(res->tool_badge, "[SCIENCE]");
    } else if (is_draw && turn_pay_starts_ci(pay, "scene")) {
        strcpy(res->tool_badge, "[ART LIB]");
    } else {
        const char *p0 = pay;
        while (*p0 == ' ') p0++;
        int bi = 0;
        res->tool_badge[bi++] = '[';
        while (*p0 && *p0 != ' ' && bi < 28) res->tool_badge[bi++] = *p0++;
        res->tool_badge[bi++] = ']';
        res->tool_badge[bi] = 0;
    }
    if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);

    {
        char p76[80], a76[80], tlog[180];
        strncpy(p76, pay, 76); p76[76] = 0;
        strncpy(a76, ans, 76); a76[76] = 0;
        snprintf(tlog, sizeof(tlog), "TOOL_CALL %s => %s", p76, a76);
        infer_log_append(tlog);
    }

    if (is_draw) {
        char title[48];
        title[0] = 0;
        res->used_tool = TURN_TOOL_DRAW;
        if (arc == 0 && tools_draw_count() >= 3) {
            if (is_dream || tools_last_draw_was_dream()) {
                turn_invent_art_title(raw_input, vbl_salt, title, sizeof(title));
                format_dream_reply(res->answer, sizeof(res->answer), title, vbl_salt ^ turn_hash_str(title));
            } else {
                clean_art_display_title(raw_input, title, sizeof(title));
                snprintf(res->answer, sizeof(res->answer), "%s",
                         (expert_active_id() == 3 && turn_pay_starts_ci(pay, "draw2"))
                             ? pick_neural_draw_reply(vbl_salt ^ turn_hash_str(raw_input))
                             : pick_draw_reply(vbl_salt ^ turn_hash_str(raw_input)));
            }
            strncpy(res->art_title, title, sizeof(res->art_title) - 1);
            res->art_title[sizeof(res->art_title) - 1] = 0;
            res->art_pending = 1;
            if (cb && cb->on_art_ready) cb->on_art_ready(title);
        } else {
            build_fallback_dream_art(raw_input, vbl_salt, cb, res, title, sizeof(title));
            format_dream_reply(res->answer, sizeof(res->answer), title, vbl_salt ^ turn_hash_str(title));
        }
    } else if (is_snd) {
        res->used_tool = TURN_TOOL_SOUND;
        if (arc == 0) {
            if (st->is_selftest) {
                snprintf(res->answer, sizeof(res->answer), "Playing your tune on the PlayStation SPU!");
            } else {
                char mtitle[28];
                mtitle[0] = 0;
                turn_invent_music_title(raw_input, sound_last_style(), vbl_salt, mtitle, sizeof(mtitle));
                strncpy(res->music_title, mtitle, sizeof(res->music_title) - 1);
                res->music_title[sizeof(res->music_title) - 1] = 0;
                format_music_reply(res->answer, sizeof(res->answer), mtitle,
                                   vbl_salt ^ turn_hash_str(mtitle), is_ai_compose);
            }
        } else {
            snprintf(res->answer, sizeof(res->answer), "Could not play that melody.");
        }
    } else if (is_science) {
        res->used_tool = TURN_TOOL_LOOKUP;
        if (arc == 0 && strcmp(ans, "unknown") != 0 && strcmp(ans, "unable") != 0) {
            snprintf(res->answer, sizeof(res->answer), "%s", ans);
        } else {
            /* Fallback: SCIENCE.BIN fuzzy -> opt-in Web (when connected!) -> offline miss */
            char raw_sci[180];
            snprintf(raw_sci, sizeof(raw_sci), "science %s", raw_input);
            if (tools_exec(raw_sci, ans, sizeof(res->tool_raw_ans)) == 0 &&
                ans[0] && strcmp(ans, "unknown") != 0 && strcmp(ans, "unable") != 0) {
                snprintf(res->answer, sizeof(res->answer), "%s", ans);
            } else if (!st->is_selftest && net_search_status() == NET_STATUS_READY &&
                       net_search_allowed_for_fallback(raw_input) &&
                       net_search_query(raw_input, ans, sizeof(res->tool_raw_ans), NULL) == 0) {
                strcpy(res->tool_badge, "[WEB]");
                if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
                snprintf(res->answer, sizeof(res->answer), "%s", ans);
            } else {
                snprintf(res->answer, sizeof(res->answer),
                         "I don't have a science explanation for that in my offline library yet.");
            }
        }
    } else if (is_solve) {
        res->used_tool = TURN_TOOL_CALC;
        if (arc == 0 && strcmp(ans, "unable") != 0) {
            snprintf(res->answer, sizeof(res->answer), "%s", ans);
        } else if (!st->is_selftest && net_search_status() == NET_STATUS_READY &&
                   net_search_query(raw_input, ans, sizeof(res->tool_raw_ans), NULL) == 0) {
            strcpy(res->tool_badge, "[WEB]");
            if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer), "%s", ans);
        } else {
            snprintf(res->answer, sizeof(res->answer), "Sorry, I could not solve that equation.");
        }
    } else if (is_calc) {
        res->used_tool = TURN_TOOL_CALC;
        if (arc == 0 && strcmp(ans, "unable") != 0) {
            snprintf(res->answer, sizeof(res->answer), "The answer is %s.", ans);
        } else if (!st->is_selftest && net_search_status() == NET_STATUS_READY &&
                   net_search_query(raw_input, ans, sizeof(res->tool_raw_ans), NULL) == 0) {
            strcpy(res->tool_badge, "[WEB]");
            if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer), "%s", ans);
        } else {
            snprintf(res->answer, sizeof(res->answer), "Sorry, I could not calculate that.");
        }
    } else if (is_creative_non_lookup(raw_input) && !st->is_selftest && !expert_uses_classic_emb()) {
        /* 3.6: Creative/playful prompts bypass Factbook lookup and answer neurally via E00_GENERAL! */
        const char *seed_w = "I";
        if (turn_contains_ci(raw_input, "story")) seed_w = "Once";
        else if (turn_contains_ci(raw_input, "meaning of life")) seed_w = "Life";
        else if (turn_contains_ci(raw_input, "riddle") || turn_contains_ci(raw_input, "joke")) seed_w = "What";
        else if (turn_contains_ci(raw_input, "poem") || turn_contains_ci(raw_input, "haiku")) seed_w = "Stars";
        if (run_neural_fallback_reply(st, seed_w, cb, res)) return;
        res->used_tool = TURN_TOOL_NONE;
        snprintf(res->answer, sizeof(res->answer), "Let me think of a good one for you!");
    } else if (!st->is_selftest && net_search_status() == NET_STATUS_READY &&
               net_search_allowed_for_fallback(raw_input)) {
        /* Phase 4A Smart Freshness Rule: when Online Search is ON & CONNECTED, query live Web
         * FIRST on encyclopedia LOOKUPs (avoids stale Factbook info like celebrity deaths or
         * leadership changes!), falling back cleanly to offline FACTBK.BIN on miss/timeout! */
        if (cb && cb->on_status) cb->on_status("Searching live web...", 0, 1);
        char web_buf[484];
        if (net_search_query(raw_input, web_buf, sizeof(web_buf), NULL) == 0) {
            strcpy(res->tool_badge, "[WEB]");
            if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer), "%s", web_buf);
        } else if (arc == 0 && strcmp(ans, "unknown") != 0 && strcmp(ans, "unable") != 0) {
            res->used_tool = TURN_TOOL_LOOKUP;
            const char *pfx = pick_lookup_prefix(vbl_salt ^ turn_hash_str(raw_input));
            snprintf(res->answer, sizeof(res->answer), "%s%s", pfx, ans);
        } else {
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer),
                     "I couldn't find that online or in my offline Factbook.");
        }
    } else if (arc == 0 && strcmp(ans, "unknown") != 0 && strcmp(ans, "unable") != 0) {
        res->used_tool = TURN_TOOL_LOOKUP;
        if (st->is_selftest) {
            snprintf(res->answer, sizeof(res->answer), "%s", ans);
        } else {
            const char *pfx = pick_lookup_prefix(vbl_salt ^ turn_hash_str(raw_input));
            snprintf(res->answer, sizeof(res->answer), "%s%s", pfx, ans);
        }
    } else {
        /* Phase 4A: Opt-in Online Search fallback on Factbook miss (OFF by default!) */
        if (!st->is_selftest && net_search_allowed_for_fallback(raw_input)) {
            if (cb && cb->on_status) cb->on_status("Searching via SIO1...", 0, 1);
            if (net_search_query(raw_input, res->tool_raw_ans, sizeof(res->tool_raw_ans), NULL) == 0) {
                strcpy(res->tool_badge, "[WEB]");
                if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
                res->used_tool = TURN_TOOL_LOOKUP;
                snprintf(res->answer, sizeof(res->answer), "%s", res->tool_raw_ans);
                if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
                save_turn_digest(st, res->norm_q, res->answer, 1);
                infer_reset_kv();
                st->kv_pos = 0;
                st->name_in_kv = 0;
                return;
            }
        }
        /* 3.1.2 / 4.0: If a conversational self-question or non-question statement triggered
         * a false LOOKUP miss (e.g. "ahahahah", "The name was Ethan..."), reply neurally! */
        if ((is_conversational_self_question(raw_input) || !is_factual_lookup_question(raw_input)) &&
            !st->is_selftest && !expert_uses_classic_emb()) {
            if (run_neural_fallback_reply(st, "I", cb, res)) return;
        }
        res->used_tool = TURN_TOOL_LOOKUP;
        snprintf(res->answer, sizeof(res->answer),
                 "I don't have an article on that in my offline Factbook.");
    }
    if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
    /* M3.5: Cache compact <=30-tok LOOKUP/CALC snippet in C (0s cost on Turn 1),
     * injected only if Turn N+1 is a non-tool referential follow-up. */
    if (res->used_tool == TURN_TOOL_LOOKUP || res->used_tool == TURN_TOOL_CALC) {
        save_turn_digest(st, res->norm_q, res->answer, res->used_tool == TURN_TOOL_LOOKUP);
    }
    infer_reset_kv();
    st->kv_pos = 0;
    st->name_in_kv = 0;
}

int turn_run(TurnState *st, const char *raw_input, uint32_t rng_seed,
             uint32_t vbl_salt, const TurnCallbacks *cb, TurnResult *res) {
    if (!st || !raw_input || !res) return -1;
    memset(res, 0, sizeof(*res));
    res->routed_cls = -1;
    res->active_expert_id = expert_active_id();

    uint32_t ctx_lim = infer_ctx_max() - 8;
    uint32_t reset_thresh = (ctx_lim > 300) ? SAMP_RESET_THRESH_384 : SAMP_RESET_THRESH_256;

    infer_seed(st->is_selftest ? SAMP_SELFTEST_SEED : rng_seed);
    tools_set_seed(st->is_selftest ? (SAMP_SELFTEST_SEED ^ vbl_salt)
                                   : (rng_seed ^ (vbl_salt * 2654435761u)));
    tools_set_draw_style(detect_explicit_draw_style(raw_input));
    infer_set_cluster_k(expert_uses_classic_emb() ? 0u : st->cluster_k);

    int want_draw = turn_is_draw_request(raw_input);
    if (st->kv_pos >= reset_thresh || want_draw) {
        infer_reset_kv();
        st->kv_pos = 0;
        st->name_in_kv = 0;
    }

    if (cb && cb->on_status) cb->on_status("Reading...", 0, 1);

    int introduced_name = normalize_and_detect_name(raw_input, res->norm_q, sizeof(res->norm_q));
    if (introduced_name) st->name_in_kv = 1;

    /* Phase 4A: Opt-In Experimental Online Search (strictly OFF by default; zero cloud LLM).
     * Supports "more"/"next" pagination on long web snippets + live/explicit queries. */
    if (!st->is_selftest && net_search_is_more_cmd(raw_input)) {
        if (cb && cb->on_status) cb->on_status("Loading next page...", 0, 1);
        if (net_search_next(res->tool_raw_ans, sizeof(res->tool_raw_ans), NULL) == 0) {
            strcpy(res->tool_badge, "[WEB]");
            if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
            if (cb && cb->on_gen_start) cb->on_gen_start();
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer), "%s", res->tool_raw_ans);
            if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
            res->active_expert_id = expert_active_id();
            res->kv_pos_after = st->kv_pos;
            return 0;
        }
    }
    if (!st->is_selftest && net_search_is_explicit_or_live(raw_input)) {
        if (cb && cb->on_status) cb->on_status("Searching via SIO1...", 0, 1);
        if (net_search_query(raw_input, res->tool_raw_ans, sizeof(res->tool_raw_ans), NULL) == 0) {
            strcpy(res->tool_badge, "[WEB]");
            if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
            if (cb && cb->on_gen_start) cb->on_gen_start();
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer), "%s", res->tool_raw_ans);
            if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
            save_turn_digest(st, res->norm_q, res->answer, 1);
            res->active_expert_id = expert_active_id();
            res->kv_pos_after = st->kv_pos;
            return 0;
        }
        /* If the user explicitly typed "web ..." or "search ...", don't leak "web ..." into offline brains! */
        if (turn_str_starts_ci(raw_input, "web ") || turn_str_starts_ci(raw_input, "search ")) {
            if (cb && cb->on_gen_start) cb->on_gen_start();
            res->used_tool = TURN_TOOL_LOOKUP;
            snprintf(res->answer, sizeof(res->answer), "%s",
                     (net_search_status() == NET_STATUS_READY)
                         ? "I couldn't find a reliable live web match for that."
                         : "Online Search is ON, but no SIO1/Web bridge responded.");
            if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
            res->active_expert_id = expert_active_id();
            res->kv_pos_after = st->kv_pos;
            return 0;
        }
    }

    /* Seamless AUTO Routing: deterministic 3-tier Neural Draw check, else R0 Router */
    int want_neural_draw = turn_is_neural_draw_request(raw_input);
    if (st->auto_route && want_neural_draw && expert_find_by_id(3)) {
        res->routed_cls = 1;
        if (cb && cb->on_gen_start) cb->on_gen_start();
        if (run_e03_neural_draw_attempt(st, raw_input, vbl_salt, cb, res)) {
            res->active_expert_id = expert_active_id();
            res->kv_pos_after = st->kv_pos;
            return 0;
        }
        /* If E03 failed < 3 primitives on an explicit neural draw, fall through cleanly to DREAM */
        char title[48];
        title[0] = 0;
        build_fallback_dream_art(raw_input, vbl_salt, cb, res, title, sizeof(title));
        strcpy(res->tool_badge, "[DREAM]");
        if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
        format_dream_reply(res->answer, sizeof(res->answer), title, vbl_salt ^ turn_hash_str(title));
        res->used_tool = TURN_TOOL_DREAM_FALLBACK;
        if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
        res->active_expert_id = expert_active_id();
        res->kv_pos_after = st->kv_pos;
        return 0;
    } else if (st->auto_route && router_is_ready()) {
        RouterResult rr;
        int cls = router_predict(res->norm_q, st->prev_route_cls, &rr);
        st->last_pred_cls     = cls;
        st->prev_route_cls    = cls;
        st->last_route_margin = rr.margin;
        res->routed_cls       = cls;
        res->route_margin     = rr.margin;
        int target_id = router_resolve_packed_id(cls);
        if (target_id != expert_active_id()) {
            int hit = 0;
            if (cb && cb->on_status) {
                char msg[44];
                snprintf(msg, sizeof(msg), "Routing (%s)...", router_class_tag(cls));
                cb->on_status(msg, 0, 1);
            }
            if (expert_switch(target_id, cb ? cb->on_swap_progress : NULL, &hit) == 0) {
                st->kv_pos = 0;
                st->name_in_kv = 0;
                res->swapped_expert = 1;
                res->was_l2_hit = hit;
            }
        }
    }
    res->active_expert_id = expert_active_id();
    /* Re-apply D4 exact-vocab rule after any AUTO switch (cluster_k=0 on CLASSIC25) */
    infer_set_cluster_k(expert_uses_classic_emb() ? 0u : st->cluster_k);

    /* M3.5 / 3.1.2: Bulletproof Memory Card user-name injection (even if kv_pos > 0
     * after a draw swap + 1 casual turn!) + compact <=32-tok digest carry-over. */
    uint32_t d_ids[40];
    int n_did = 0;
    if (!st->is_selftest && !want_draw) {
        const char *mc_name = memcard_get_user_name();
        int asks_user_name = (mc_name && mc_name[0] &&
                              (contains_word_ci(res->norm_q, "my name") ||
                               contains_word_ci(res->norm_q, "who am i") ||
                               (contains_word_ci(res->norm_q, "spell") && !st->last_was_lookup)));
        char dig_str[256];
        dig_str[0] = 0;
        if (asks_user_name && !st->name_in_kv) {
            if (st->kv_pos > 0) {
                infer_reset_kv();
                st->kv_pos = 0;
            }
            snprintf(dig_str, sizeof(dig_str),
                     "<bos><user> my name is %s <eos> <assistant> Nice to meet you, %s!",
                     mc_name, mc_name);
            st->name_in_kv = 1;
        } else if (st->kv_pos == 0 && st->last_user[0] && st->last_ai[0] &&
                   is_referential_followup(res->norm_q)) {
            snprintf(dig_str, sizeof(dig_str), "<bos><user> %s <eos> <assistant> %s",
                     st->last_user, st->last_ai);
        }
        if (dig_str[0]) {
            n_did = bpe_encode(dig_str, d_ids, 31);
            if (n_did >= 4) {
                d_ids[n_did++] = TOK_EOS;
                uint32_t dpos = 0;
                prefill_tokens_live(d_ids, n_did, &dpos, "Context", cb);
                st->kv_pos = dpos;
                res->prefill_toks += (uint32_t)n_did;
            } else {
                n_did = 0;
            }
        }
    }

    /* Format turn: fresh starts with <bos><user>, continuation matches exact " <user>" spacing! */
    char prompt_str[180];
    if (st->kv_pos == 0)
        snprintf(prompt_str, sizeof(prompt_str), "<bos><user> %s <eos> <assistant>", res->norm_q);
    else
        snprintf(prompt_str, sizeof(prompt_str), " <user> %s <eos> <assistant>", res->norm_q);

    uint32_t p_ids[96];
    int n_pid = bpe_encode(prompt_str, p_ids, 96);
    if (n_pid < 2) return -2;
    if (st->kv_pos + (uint32_t)n_pid + 48 >= ctx_lim) {
        infer_reset_kv();
        st->kv_pos = 0;
        st->name_in_kv = 0;
        snprintf(prompt_str, sizeof(prompt_str), "<bos><user> %s <eos> <assistant>", res->norm_q);
        n_pid = bpe_encode(prompt_str, p_ids, 96);
        if (n_pid < 2) return -2;
    }

    /* D3 / 3.1.2: Always score unique user-prompt + injected digest/user-name token IDs in clustered output head */
    uint32_t pt_ids[128];
    int n_pt = 0;
    for (int i = 0; i < n_pid && n_pt < 128; i++) pt_ids[n_pt++] = p_ids[i];
    for (int i = 0; i < n_did && n_pt < 128; i++) pt_ids[n_pt++] = d_ids[i];
    {
        const char *mc_name = memcard_get_user_name();
        if (mc_name && mc_name[0] && n_pt < 120) {
            char nb[40];
            uint32_t nids[8];
            snprintf(nb, sizeof(nb), " %s", mc_name);
            int nn = bpe_encode(nb, nids, 8);
            for (int i = 0; i < nn && n_pt < 128; i++) pt_ids[n_pt++] = nids[i];
        }
    }
    infer_set_prompt_tokens(pt_ids, n_pt);
    infer_clear_turn_history();
    infer_set_topk(st->live_topk);
    infer_set_no_repeat_3gram(st->is_selftest ? 0 : st->no_repeat_3gram);

    uint32_t pos = st->kv_pos;
    prefill_tokens_live(p_ids, n_pid - 1, &pos, "Reading", cb);
    res->prefill_toks += (uint32_t)(n_pid - 1);

    uint32_t pos_after_asst = pos + 1;
    infer_set_temperature_q16(SAMP_TEMP_DECISION_Q16);
    if (cb && cb->on_status) cb->on_status("Thinking...", 1, 1);
    uint32_t next = infer_step(p_ids[n_pid - 1], pos++);

    if (cb && cb->on_gen_start) cb->on_gen_start();

    int lp = 0;
    uint32_t payload[SAMP_MAX_PAYLOAD];
    int npay = 0;
    int in_tool = 0;
    int used_tool = 0;
    int stop = 0;

    int want_sound = (res->routed_cls == 2 && expert_active_id() == 2 && !expert_uses_classic_emb());

    /* C-Side Guaranteed Catch-All: if user asked to draw/compose and model didn't emit <tool>,
     * allow one leading space token before triggering neural SCENE/compose fallback! */
    if ((want_draw || want_sound) && next != TOK_TOOL) {
        const char *p0 = bpe_piece(next);
        if (p0 && p0[0] == ' ' && p0[1] == 0 && pos < ctx_lim) {
            next = infer_step(next, pos++);
            res->gen_toks++;
        }
        if (next != TOK_TOOL) {
            if (want_draw)
                run_neural_dream_art(st, raw_input, pos_after_asst, vbl_salt, cb, res);
            else
                run_neural_compose(st, raw_input, pos_after_asst, vbl_salt, cb, res);
            used_tool = 1;
            stop = 1;
        }
    }

    /* Post-decision safety net ONLY when the neural model itself skipped <tool> on an
     * unambiguous calculation (e.g. compact "9+10=") or encyclopedic Factbook question.
     * Step past one leading space token first so E00_GENERAL always gets first shot at
     * emitting <tool> natively! */
    if (!stop && next != TOK_TOOL && !want_draw && !want_sound &&
        !st->is_selftest && !expert_uses_classic_emb() &&
        (is_calc_question(raw_input) || is_factual_lookup_question(raw_input))) {
        const char *p0 = bpe_piece(next);
        if (p0 && p0[0] == ' ' && p0[1] == 0 && pos < ctx_lim) {
            next = infer_step(next, pos++);
            res->gen_toks++;
        }
        if (next != TOK_TOOL && is_calc_question(raw_input)) {
            char raw_calc[180];
            snprintf(raw_calc, sizeof(raw_calc), "calc %s", raw_input);
            if (tools_exec(raw_calc, res->tool_raw_ans, sizeof(res->tool_raw_ans)) == 0 &&
                res->tool_raw_ans[0] && strcmp(res->tool_raw_ans, "unable") != 0) {
                strcpy(res->tool_badge, "[CALC]");
                if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
                snprintf(res->answer, sizeof(res->answer), "The answer is %s.", res->tool_raw_ans);
                res->used_tool = TURN_TOOL_CALC;
                if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
                save_turn_digest(st, res->norm_q, res->answer, 0);
                infer_reset_kv();
                st->kv_pos = 0;
                st->name_in_kv = 0;
                used_tool = 1;
                stop = 1;
            }
        } else if (next != TOK_TOOL && is_factual_lookup_question(raw_input)) {
            char raw_lk[180];
            snprintf(raw_lk, sizeof(raw_lk), "lookup %s", raw_input);
            if (tools_exec(raw_lk, res->tool_raw_ans, sizeof(res->tool_raw_ans)) == 0 &&
                res->tool_raw_ans[0] &&
                strcmp(res->tool_raw_ans, "unknown") != 0 &&
                strcmp(res->tool_raw_ans, "unable") != 0) {
                strcpy(res->tool_badge, "[LOOKUP]");
                if (cb && cb->on_tool_badge) cb->on_tool_badge(res->tool_badge);
                const char *pfx = pick_lookup_prefix(vbl_salt ^ turn_hash_str(raw_input));
                snprintf(res->answer, sizeof(res->answer), "%s%s", pfx, res->tool_raw_ans);
                res->used_tool = TURN_TOOL_LOOKUP;
                if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
                save_turn_digest(st, res->norm_q, res->answer, 1);
                infer_reset_kv();
                st->kv_pos = 0;
                st->name_in_kv = 0;
                used_tool = 1;
                stop = 1;
            }
        }
    }

    for (uint32_t g = 0; g < SAMP_MAX_GEN && !stop && pos < ctx_lim; g++) {
        uint32_t tok = next;

        if (tok == TOK_TOOL) {
            in_tool = 1;
            used_tool = 1;
            npay = 0;
            infer_set_temperature_q16(SAMP_TEMP_DECISION_Q16);
            if (cb && cb->on_status) cb->on_status("Using tool...", 0, 1);
            next = infer_step(tok, pos++);
            res->gen_toks++;
            continue;
        }

        if (in_tool) {
            if (tok == TOK_TOOL_END || tok == TOK_EOS || tok == TOK_USER) {
                in_tool = 0;
                if ((want_draw || want_sound) && !expert_uses_classic_emb()) {
                    char chk[24];
                    int cp = 0;
                    chk[0] = 0;
                    for (int i = 0; i < npay && i < 4; i++) {
                        const char *pc = bpe_piece(payload[i]);
                        strncat(chk, pc, sizeof(chk) - 1 - (size_t)cp);
                        cp = (int)strlen(chk);
                    }
                    if (want_draw && !turn_pay_starts_ci(chk, "scene") && !turn_pay_starts_ci(chk, "dream") &&
                        !turn_pay_starts_ci(chk, "draw") && !turn_pay_starts_ci(chk, "draw2")) {
                        run_neural_dream_art(st, raw_input, pos_after_asst, vbl_salt, cb, res);
                        stop = 1;
                        break;
                    }
                    int want_compose_only = (turn_contains_ci(raw_input, "compose") ||
                                             turn_contains_ci(raw_input, "jam") ||
                                             turn_contains_ci(raw_input, "write a song") ||
                                             turn_contains_ci(raw_input, "write a melody") ||
                                             turn_contains_ci(raw_input, "write music"));
                    if (want_sound && (
                        (!turn_pay_starts_ci(chk, "compose") && !turn_pay_starts_ci(chk, "play_music") &&
                         !turn_pay_starts_ci(chk, "melody") && !turn_pay_starts_ci(chk, "jam")) ||
                        (want_compose_only && !turn_pay_starts_ci(chk, "compose") && !turn_pay_starts_ci(chk, "jam")))) {
                        run_neural_compose(st, raw_input, pos_after_asst, vbl_salt, cb, res);
                        stop = 1;
                        break;
                    }
                }
                finalize_tool_payload(st, raw_input, payload, npay, vbl_salt, cb, res);
                stop = 1;
                break;
            }

            if (npay < SAMP_MAX_PAYLOAD) payload[npay++] = tok;

            if (npay == 2 && !st->is_selftest) {
                char hdr[24];
                int hp = 0;
                hdr[0] = 0;
                for (int i = 0; i < npay; i++) {
                    const char *pc = bpe_piece(payload[i]);
                    strncat(hdr, pc, sizeof(hdr) - 1 - (size_t)hp);
                    hp = (int)strlen(hdr);
                }
                if (turn_pay_starts_ci(hdr, "dream")) {
                    infer_set_temperature_q16(SAMP_TEMP_TOOL_DREAM_Q16);
                } else if (turn_pay_starts_ci(hdr, "draw") || turn_pay_starts_ci(hdr, "draw2") ||
                           turn_pay_starts_ci(hdr, "scene")) {
                    infer_set_temperature_q16(SAMP_TEMP_TOOL_DRAW_Q16);
                } else if (turn_pay_starts_ci(hdr, "play_music") || turn_pay_starts_ci(hdr, "compose")) {
                    infer_set_temperature_q16(SAMP_TEMP_TOOL_MUSIC_Q16);
                } else {
                    infer_set_temperature_q16(SAMP_TEMP_DECISION_Q16);
                }
            }
            if ((npay & 7) == 0 || npay <= 6) {
                emit_live_tool_status(payload, npay, cb);
            }
            next = infer_step(tok, pos++);
            res->gen_toks++;
            continue;
        }

        if (tok == TOK_EOS || tok == TOK_USER || tok == TOK_PAD) {
            if (pos < ctx_lim) infer_prefill(TOK_EOS, pos++);
            st->kv_pos = pos;
            stop = 1;
            break;
        }

        if (lp == 0 && !st->is_selftest) {
            infer_set_temperature_q16(st->live_temp_q16);
        }

        infer_record_gen_token(tok);
        turn_append_bpe_piece(tok, res->answer, &lp, sizeof(res->answer));
        if (lp > 0 && cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
        if (cb && cb->on_status) cb->on_status("Replying...", (int)g + 1, 48);

        next = infer_step(tok, pos++);
        res->gen_toks++;
    }

    if (in_tool && !stop && npay > 2) {
        finalize_tool_payload(st, raw_input, payload, npay, vbl_salt, cb, res);
        stop = 1;
    }
    if (!used_tool && !stop) {
        if (pos < ctx_lim) infer_prefill(TOK_EOS, pos++);
        st->kv_pos = pos;
    }
    if (!used_tool && !st->is_selftest && !introduced_name) {
        const char *mc_name = memcard_get_user_name();
        int asks_name_q = (contains_word_ci(res->norm_q, "what") ||
                           contains_word_ci(res->norm_q, "who") ||
                           contains_word_ci(res->norm_q, "remember") ||
                           contains_word_ci(res->norm_q, "know") ||
                           strchr(res->norm_q, '?') != NULL);
        int asks_name_direct = (mc_name && mc_name[0] && asks_name_q &&
                                (contains_word_ci(res->norm_q, "my name") ||
                                 contains_word_ci(res->norm_q, "who am i")) &&
                                !contains_word_ci(res->norm_q, "spell"));
        if (asks_name_direct && !contains_word_ci(res->answer, mc_name)) {
            format_name_recall_reply((vbl_salt * 2654435761u) ^ rng_seed ^ turn_hash_str(mc_name),
                                     mc_name, res->answer, (int)sizeof(res->answer));
            if (cb && cb->on_stream_ai) cb->on_stream_ai(res->answer);
        }
    }
    if (!used_tool && res->answer[0]) {
        save_turn_digest(st, res->norm_q, res->answer, 0);
    }

    res->kv_pos_after = st->kv_pos;
    return 0;
}
