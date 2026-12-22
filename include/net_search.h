/* PSXGPT 4.0 (Project CHIMERA) — Opt-In Experimental Online Search (SIO1 + EmulatorJS Mailbox).
 *
 * Strictly OFF by default (100% offline PS1 experience with zero stalls and zero SIO1 IRQs).
 * Zero Cloud LLM: external bridge acts strictly as a raw factual ASCII snippet fetcher
 * (Wikipedia REST / DuckDuckGo Instant Answer / Open-Meteo), terminated with EOT (0x04).
 */

#ifndef PSXGPT_NET_SEARCH_H
#define PSXGPT_NET_SEARCH_H

#include <stdint.h>

#define NET_STATUS_OFF      0
#define NET_STATUS_READY    1
#define NET_STATUS_SEARCH   2
#define NET_STATUS_OFFLINE  3

#define NET_MAILBOX_MAGIC   0x54454E50u /* 'PNET' */
#define NET_MBOX_IDLE       0u
#define NET_MBOX_REQ        1u
#define NET_MBOX_RESP_OK    2u
#define NET_MBOX_RESP_ERR   3u
#define NET_MBOX_PING       4u
#define NET_MBOX_NEXT       5u

/* Compact 624-byte Main RAM mailbox discoverable by EmulatorJS (psxgpt-bridge.js). */
typedef struct {
    uint32_t magic;         /* NET_MAILBOX_MAGIC ('PNET') */
    uint32_t version;       /* 1 */
    volatile uint32_t cmd;  /* 0=IDLE, 1=REQ (PS1->JS), 2=OK (JS->PS1), 3=ERR */
    uint32_t seq;           /* monotonic query sequence number */
    char     query[96];     /* NUL-terminated 7-bit ASCII query */
    char     reply[512];    /* NUL-terminated 7-bit ASCII snippet */
} NetMailbox;

/* Global discoverable mailbox symbol (exported in ELF map for EmulatorJS). */
extern NetMailbox g_psxgpt_net_mailbox;

/* Enable/disable opt-in Online Search (0=OFF default, 1=ON).
 * Enabling initializes SIO1 @ 115,200 bps (8-N-1) with a zero-BSS RX callback. */
void net_search_set_enabled(int enabled);
int  net_search_is_enabled(void);
int  net_search_status(void);
/* Actively probe SIO1 (PING\n -> PONG\x04) & EmulatorJS mailbox (~0.4s max).
 * Returns 1 if working bridge/hardware detected (NET_STATUS_READY), 0 otherwise (NET_STATUS_OFFLINE). */
int  net_search_probe(void);

/* Anti-misfire & recency check: returns 1 if prompt has explicit "web "/"search " prefix
 * or clear recency/live cues (weather, today, news, score, price, 2026/2027),
 * and passes anti-misfire guards (not a greeting, bare pronoun, or creative/draw/music prompt). */
int  net_search_is_explicit_or_live(const char *q);
int  net_search_allowed_for_fallback(const char *q);

/* Trim an ASCII snippet cleanly to <= max_len bytes at a sentence boundary ('.','!','?'),
 * falling back to word boundary + "..." so answers NEVER cut off mid-word. */
void net_search_trim_sentence(char *s, int max_len);

/* Execute a live factual snippet query over SIO1 (and EmulatorJS RAM mailbox in parallel).
 * Writes a clean, sentence-trimmed 7-bit ASCII snippet into `out` (size `outsz`).
 * Returns 0 on hit, negative on disabled / offline / timeout / miss (zero stall > ~2.5s). */
int  net_search_query(const char *query, char *out, int outsz,
                      void (*on_wait_tick)(void));
/* Fetch next <=460B page of a truncated live web reply ("more" / "next"), 0 extra PS1 RAM! */
int  net_search_next(char *out, int outsz, void (*on_wait_tick)(void));
int  net_search_has_more(void);
int  net_search_is_more_cmd(const char *q);

#endif /* PSXGPT_NET_SEARCH_H */
