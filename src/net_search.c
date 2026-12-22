/* PSXGPT 4.0 (Project CHIMERA) — Bare-Metal Opt-In SIO1 UART + EmulatorJS RAM Mailbox.
 *
 * Uses direct PS1 hardware SIO1 MMIO (0x1F801050..0x1F80105E) + IRQ_SIO1 callback
 * instead of linking libpsxsio (~4.5 KiB RAM saved!).
 *
 * Wire protocol (115,200 bps 8-N-1, BR=16, BAUD=18):
 *   PS1 -> Bridge: Q:<7-bit ASCII query>\n
 *   Bridge -> PS1: <sanitized 7-bit ASCII snippet>\x04   (or ERR:OFFLINE\x04 / ERR:SKIP\x04)
 */
#pragma GCC optimize("Os")

#include <string.h>
#include <stdint.h>

#ifndef PSXSIM_HOST
#include <hwregs_c.h>
#include <psxetc.h>
#include <psxgpu.h>
#endif

#include "net_search.h"

NetMailbox g_psxgpt_net_mailbox = {
    NET_MAILBOX_MAGIC, 1u, NET_MBOX_IDLE, 0u, {0}, {0}
};

static int g_net_enabled  = 0;
static int g_net_status   = NET_STATUS_OFF;
static int g_net_has_more = 0;

#ifndef PSXSIM_HOST
static int g_net_fail_streak = 0;
static int g_sio_inited  = 0;

/* Zero-BSS SIO1 RX target (points to caller's buffer only during active query). */
static volatile char *g_rx_dst   = NULL;
static volatile int   g_rx_cap   = 0;
static volatile int   g_rx_len   = 0;
static volatile int   g_rx_done  = 0;
static volatile int   g_rx_armed = 0;

static void sio1_drain_rx(void) {
    /* Drain entire 8-byte hardware RX FIFO (safe from both IRQ and active poll!) */
    while (SIO_STAT(1) & 0x0002u) { /* SR_RXRDY */
        uint8_t b = SIO_DATA(1);
        if (!g_rx_armed || g_rx_done) continue;
        if (b == 0x04u) {
            if (g_rx_dst) g_rx_dst[g_rx_len] = 0;
            g_rx_done = 1;
        } else if (b != '\r' && g_rx_dst && g_rx_len < g_rx_cap) {
            if (b >= 32u && b <= 126u)
                g_rx_dst[g_rx_len++] = (char)b;
            else if (b == '\n' || b == '\t')
                g_rx_dst[g_rx_len++] = ' ';
        }
    }
}

static void sio1_irq_handler(void) {
    sio1_drain_rx();
    SIO_CTRL(1) |= 0x0010u; /* CR_INTRST: acknowledge SIO1 IRQ */
}

static void sio1_tx_byte(uint8_t b) {
    /* Poll SR_TXRDY (bit 0); also drain any simultaneous RX bytes so FIFO never overflows */
    for (int w = 0; w < 120000; w++) {
        if (SIO_STAT(1) & 0x0002u) sio1_drain_rx();
        if (SIO_STAT(1) & 0x0001u) {
            SIO_DATA(1) = b;
            return;
        }
    }
}

/* Wait up to max_vbl frames (~16.7ms each) while actively polling SIO1 RX FIFO! */
static int sio1_wait_response(int max_vbl, void (*on_wait_tick)(void),
                              char *out, int outsz) {
    for (int ticks = 0; ticks < max_vbl; ticks++) {
        /* Poll RX FIFO cleanly without stretching VSync wall-time! */
        for (int p = 0; p < 256; p++) {
            if (SIO_STAT(1) & 0x0002u) sio1_drain_rx();
            if (g_rx_done) {
                if (out) out[g_rx_len] = 0;
                return 1;
            }
            uint32_t mcmd = g_psxgpt_net_mailbox.cmd;
            if (mcmd == NET_MBOX_RESP_OK) {
                if (out && outsz > 1) {
                    strncpy(out, g_psxgpt_net_mailbox.reply, (size_t)(outsz - 1));
                    out[outsz - 1] = 0;
                }
                return 1;
            }
            if (mcmd == NET_MBOX_RESP_ERR) {
                if (out && outsz > 1) {
                    strncpy(out, g_psxgpt_net_mailbox.reply, (size_t)(outsz - 1));
                    out[outsz - 1] = 0;
                }
                return 1;
            }
        }
        if (on_wait_tick) on_wait_tick();
        else VSync(0);
    }
    return 0;
}
#endif

static int ns_starts_ci(const char *s, const char *pref) {
    while (*s == ' ') s++;
    while (*pref) {
        char a = *s++;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != *pref++) return 0;
    }
    return 1;
}

static int ns_contains_ci(const char *s, const char *sub) {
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

void net_search_trim_sentence(char *s, int max_len) {
    if (!s || max_len < 16) return;
    int len = (int)strlen(s);
    int w = 0, prev_sp = 1;
    for (int i = 0; i < len && w < max_len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c < 32 || c > 126) continue;
        if (c == ' ') {
            if (prev_sp) continue;
            prev_sp = 1;
        } else {
            prev_sp = 0;
        }
        s[w++] = (char)c;
    }
    while (w > 0 && s[w - 1] == ' ') w--;
    s[w] = 0;
    if (w < max_len) return;

    int min_sent = (w * 55) / 100;
    for (int i = w - 1; i >= min_sent; i--) {
        if (s[i] == '.' || s[i] == '!' || s[i] == '?') {
            s[i + 1] = 0;
            return;
        }
    }
    int cut = w - 4;
    if (cut < 1) cut = 1;
    while (cut > min_sent && s[cut] != ' ') cut--;
    if (s[cut] == ' ') {
        s[cut] = '.'; s[cut + 1] = '.'; s[cut + 2] = '.'; s[cut + 3] = 0;
    } else {
        s[w - 3] = '.'; s[w - 2] = '.'; s[w - 1] = '.'; s[w] = 0;
    }
}

void net_search_set_enabled(int enabled) {
    g_net_enabled = enabled ? 1 : 0;
    if (!g_net_enabled) {
#ifndef PSXSIM_HOST
        if (g_sio_inited) {
            g_rx_armed = 0;
            SIO_CTRL(1) = 0x0040u; /* CR_ERRRST / disable TX+RX+IRQs */
            InterruptCallback(IRQ_SIO1, NULL);
            g_sio_inited = 0;
        }
#endif
        g_psxgpt_net_mailbox.cmd = NET_MBOX_IDLE;
        g_net_status = NET_STATUS_OFF;
        return;
    }
#ifndef PSXSIM_HOST
    if (!g_sio_inited) {
        SIO_CTRL(1) = 0x0040u;                 /* Hardware reset SIO1 */
        for (volatile int d = 0; d < 128; d++);
        SIO_MODE(1) = 0x004Eu;                 /* 8-N-1, 16x prescaler */
        SIO_BAUD(1) = 0x0012u;                 /* 33.8688MHz / (16 * 18) = ~115,200 bps */
        InterruptCallback(IRQ_SIO1, sio1_irq_handler);
        SIO_CTRL(1) = 0x0837u;                 /* TXEN|DTR|RXEN|INTRST|RTS|RXIEN */
        for (volatile int d = 0; d < 128; d++);
        while (SIO_STAT(1) & 0x0002u) (void)SIO_DATA(1);
        g_sio_inited = 1;
    }
#endif
    g_net_status = NET_STATUS_OFFLINE;
    (void)net_search_probe();
}

int net_search_probe(void) {
    if (!g_net_enabled) {
        g_net_status = NET_STATUS_OFF;
        return 0;
    }
#ifndef PSXSIM_HOST
    char pbuf[16];
    pbuf[0] = 0;
    g_psxgpt_net_mailbox.reply[0] = 0;
    g_psxgpt_net_mailbox.seq++;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_PING;

    while (SIO_STAT(1) & 0x0002u) (void)SIO_DATA(1);
    g_rx_dst   = pbuf;
    g_rx_cap   = 15;
    g_rx_len   = 0;
    g_rx_done  = 0;
    g_rx_armed = 1;

    static const char ping_msg[5] = "PING\n";
    for (int i = 0; i < 5; i++) sio1_tx_byte((uint8_t)ping_msg[i]);

    int got = sio1_wait_response(45, NULL, pbuf, (int)sizeof(pbuf));
    int ok = got && (ns_starts_ci(pbuf, "pong") || g_psxgpt_net_mailbox.cmd == NET_MBOX_RESP_OK);
    g_rx_armed = 0;
    g_rx_dst   = NULL;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_IDLE;
    if (ok) g_net_fail_streak = 0;
    g_net_status = ok ? NET_STATUS_READY : NET_STATUS_OFFLINE;
    return ok;
#else
    g_net_status = NET_STATUS_OFFLINE;
    return 0;
#endif
}

int net_search_is_enabled(void) { return g_net_enabled; }
int net_search_status(void)     { return g_net_status; }
int net_search_has_more(void)   { return g_net_has_more; }

int net_search_is_more_cmd(const char *q) {
    if (!q || !g_net_has_more || g_net_status != NET_STATUS_READY) return 0;
    while (*q == ' ') q++;
    return ns_starts_ci(q, "more") || ns_starts_ci(q, "next") ||
           ns_starts_ci(q, "continue") || ns_starts_ci(q, "keep reading");
}

static int ns_starts_any(const char *s, const char * const *list) {
    for (int i = 0; list[i]; i++)
        if (ns_starts_ci(s, list[i])) return 1;
    return 0;
}

static int ns_contains_any(const char *s, const char * const *list) {
    for (int i = 0; list[i]; i++)
        if (ns_contains_ci(s, list[i])) return 1;
    return 0;
}

static int is_blocked_chat_or_creative(const char *q) {
    if (!q || !q[0]) return 1;
    if ((int)strlen(q) < 4 && !strchr(q, '?')) return 1;
    static const char * const blk[] = {
        "hi", "hey", "hello", "thanks", "thank you", "what is it", "who is it",
        "who is he", "who is she", "what is that", "tell me a joke", "write a ",
        "come up with a name", "suggest a name", "draw ", "paint ", "neural ", "dream",
        "compose ", "jam ", "play a ", "chat ", "fuck", "shit", "wtf", "stfu", "ffs",
        "more", "lol", "no", "yes", "ok", "okay", NULL
    };
    return ns_starts_any(q, blk);
}

static int is_currency_query(const char *q) {
    /* Universal ISO-4217 currency conversion check: "<num> <AAA> to/in <BBB>"
     * (excluding 3-letter non-currency units so offline CONVERT stays fast!). */
    static const char units[] = "mph kph sec min hrs day deg ";
    const char *p = q;
    while (*p) {
        if (*p >= '0' && *p <= '9') {
            while ((*p >= '0' && *p <= '9') || *p == '.' || *p == ' ') p++;
            const char *c1 = p;
            int n1 = 0;
            while (((c1[n1] >= 'A' && c1[n1] <= 'Z') || (c1[n1] >= 'a' && c1[n1] <= 'z')) && n1 < 4) n1++;
            if (n1 == 3 && c1[3] == ' ') {
                int is_u = 0;
                for (int u = 0; units[u]; u += 4) {
                    if (ns_starts_ci(c1, units + u) && c1[3] == ' ') { is_u = 1; break; }
                }
                if (!is_u && (ns_starts_ci(c1 + 4, "to ") || ns_starts_ci(c1 + 4, "in "))) return 1;
            }
        }
        p++;
    }
    return 0;
}

int net_search_is_explicit_or_live(const char *q) {
    if (!g_net_enabled || !q || !q[0]) return 0;
    if (ns_starts_ci(q, "web ") || ns_starts_ci(q, "search ")) return 1;
    if (is_blocked_chat_or_creative(q)) return 0;
    if (is_currency_query(q)) return 1;
    static const char * const live[] = {
        "weather", "forecast", "how cold", "how hot", "how warm", "today", "tomorrow", "right now", "yesterday",
        "what is the time", "what's the time", "whats the time", "what time is it", "current time",
        "latest", "news", "headline", "current",
        "usd", "gbp", "eur", "jpy", "exchange rate", "define ",
        "recipe", "how to make", "how do i make", "how to cook", "how do i cook",
        "tv show", "who wrote", "alive", "died", "how old is",
        "prime minister", "president", "ceo", "champion", "championship",
        "league", "standings", "table", "position",
        "play last", "played last", "last match", "last game", "who won", "score",
        "2026", "2027", NULL
    };
    return ns_contains_any(q, live);
}

int net_search_allowed_for_fallback(const char *q) {
    if (!g_net_enabled || !q || !q[0]) return 0;
    if (is_blocked_chat_or_creative(q)) return 0;
    static const char * const ok[] = {
        "who ", "what ", "where ", "when ", "why ", "how ",
        "tell me about ", "explain ", "define ", NULL
    };
    return ns_starts_any(q, ok);
}

static const char *strip_web_prefix(const char *q) {
    while (*q == ' ') q++;
    if (ns_starts_ci(q, "web "))    return q + 4;
    if (ns_starts_ci(q, "search ")) return q + 7;
    return q;
}

int net_search_query(const char *query, char *out, int outsz,
                     void (*on_wait_tick)(void)) {
    if (!g_net_enabled || !query || !out || outsz < 32) return -1;
    const char *q = strip_web_prefix(query);
    while (*q == ' ') q++;
    if (!q[0]) return -2;

    g_net_status = NET_STATUS_SEARCH;
    out[0] = 0;

    strncpy(g_psxgpt_net_mailbox.query, q, sizeof(g_psxgpt_net_mailbox.query) - 1);
    g_psxgpt_net_mailbox.query[sizeof(g_psxgpt_net_mailbox.query) - 1] = 0;
    g_psxgpt_net_mailbox.reply[0] = 0;
    g_psxgpt_net_mailbox.seq++;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_REQ;

#ifndef PSXSIM_HOST
    /* Flush any stale bytes from SIO1 RX FIFO before sending */
    while (SIO_STAT(1) & 0x0002u) (void)SIO_DATA(1);

    g_rx_dst   = out;
    g_rx_cap   = (outsz - 1 < 480) ? (outsz - 1) : 480;
    g_rx_len   = 0;
    g_rx_done  = 0;
    g_rx_armed = 1;

    sio1_tx_byte((uint8_t)'Q');
    sio1_tx_byte((uint8_t)':');
    for (int i = 0; q[i] && i < 92; i++) {
        uint8_t c = (uint8_t)q[i];
        if (c >= 32u && c <= 126u) sio1_tx_byte(c);
    }
    sio1_tx_byte((uint8_t)'\n');

    /* Wait up to ~210 VBlanks (~3.5s @ 60 Hz) with active SIO1 FIFO polling! */
    int was_ready = (g_net_status == NET_STATUS_READY);
    int got_ok = sio1_wait_response(210, on_wait_tick, out, outsz);

    g_rx_armed = 0;
    g_rx_dst   = NULL;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_IDLE;

    if (!got_ok || !out[0] || ns_starts_ci(out, "err:")) {
        int is_skip    = (got_ok && ns_starts_ci(out, "err:skip"));
        int is_offline = (got_ok && ns_starts_ci(out, "err:offline"));
        out[0] = 0;
        g_net_has_more = 0;
        if (is_skip) {
            g_net_fail_streak = 0;
            g_net_status = NET_STATUS_READY;
        } else if (is_offline || !was_ready || ++g_net_fail_streak >= 2) {
            g_net_status = NET_STATUS_OFFLINE;
        } else {
            /* Single transient slow response on an active bridge: don't flash spurious NOHW */
            g_net_status = NET_STATUS_READY;
        }
        return -3;
    }

    g_net_fail_streak = 0;

    net_search_trim_sentence(out, (outsz - 1 < 480) ? (outsz - 1) : 480);
    if (!out[0]) {
        g_net_has_more = 0;
        g_net_status = NET_STATUS_READY;
        return -4;
    }
    g_net_has_more = ns_contains_ci(out, "(say \"more\")");
    g_net_status = NET_STATUS_READY;
    return 0;
#else
    (void)on_wait_tick;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_IDLE;
    g_net_status = NET_STATUS_OFFLINE;
    g_net_has_more = 0;
    return -3;
#endif
}

int net_search_next(char *out, int outsz, void (*on_wait_tick)(void)) {
    if (!g_net_enabled || !g_net_has_more || !out || outsz < 32) return -1;
    out[0] = 0;
    g_net_status = NET_STATUS_SEARCH;
    g_psxgpt_net_mailbox.reply[0] = 0;
    g_psxgpt_net_mailbox.seq++;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_NEXT;

#ifndef PSXSIM_HOST
    while (SIO_STAT(1) & 0x0002u) (void)SIO_DATA(1);
    g_rx_dst   = out;
    g_rx_cap   = (outsz - 1 < 480) ? (outsz - 1) : 480;
    g_rx_len   = 0;
    g_rx_done  = 0;
    g_rx_armed = 1;

    static const char next_msg[5] = "NEXT\n";
    for (int i = 0; i < 5; i++) sio1_tx_byte((uint8_t)next_msg[i]);

    int got_ok = sio1_wait_response(90, on_wait_tick, out, outsz);
    g_rx_armed = 0;
    g_rx_dst   = NULL;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_IDLE;

    if (!got_ok || !out[0] || ns_starts_ci(out, "err:")) {
        out[0] = 0;
        g_net_has_more = 0;
        g_net_status = NET_STATUS_READY;
        return -2;
    }
    net_search_trim_sentence(out, (outsz - 1 < 480) ? (outsz - 1) : 480);
    g_net_has_more = ns_contains_ci(out, "(say \"more\")");
    g_net_status = NET_STATUS_READY;
    return 0;
#else
    (void)on_wait_tick;
    g_psxgpt_net_mailbox.cmd = NET_MBOX_IDLE;
    g_net_has_more = 0;
    return -2;
#endif
}
