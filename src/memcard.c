/* PSXGPT 3.0 - Sony Memory Card Driver (128 KiB, 1-block = 8,192 B save).
 *
 * Uses PSn00bSDK BIOS calls InitCARD(1), StartCARD(), _bu_init(),
 * open/read/write/erase/close on "bu00:BASCUS-99999PSXGPT" and "bu10:...".
 */
#pragma GCC optimize("Os")

#include <string.h>
#include <stdio.h>
#include <psxapi.h>
#include <psxetc.h>
#include <psxgpu.h>
#include <sys/fcntl.h>

#include "memcard.h"
#include "psxq.h"

#define MC_MAGIC   0x30334D50u  /* 'PM30' */
#define MC_VERSION 1u
#define MC_BLOCK_BYTES 8192u

static const char * const MC_PATHS[2] = {
    "bu00:BASCUS-99999PSXGPT",
    "bu10:BASCUS-99999PSXGPT"
};

typedef struct __attribute__((packed)) {
    uint8_t op;
    uint8_t pad;
    int16_t v[6];
} McDrawOp; /* 14 B */

typedef struct __attribute__((packed)) {
    char     title[22];
    int8_t   style;                    /* -1 = PLAY_MUSIC, 0..11 = COMPOSE style */
    uint8_t  n_notes;                  /* 0 = empty slot, 1..16 = active tune */
    uint16_t freqs[MC_JUKEBOX_NOTES];
    uint8_t  durs[MC_JUKEBOX_NOTES];
} McMusicSlot; /* 72 B */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t crc32;      /* CRC32 of bytes [0x020C .. 0x1FFF] */
    uint32_t flags;
    uint32_t save_count;
    uint32_t total_turns;
    int32_t  last_expert_id;
    char     user_name[32];
    char     mem_summary[512];
    McMusicSlot jukebox[MC_MAX_JUKEBOX]; /* 432 B (6 saved tunes, 0 extra MC blocks!) */
    uint8_t  reserved[20];
} McMetaProfile; /* 1024 B */

typedef struct __attribute__((packed)) {
    char key[32];
    char ans[96];
} McFact; /* 128 B */

typedef struct __attribute__((packed)) {
    char     title[32];
    uint16_t n_ops;
    uint16_t used;
    McDrawOp ops[MC_GALLERY_OPS];
} McArtSlot; /* 512 B */

typedef struct __attribute__((packed)) {
    uint8_t data[256];
} McRpgState; /* 256 B */

typedef struct __attribute__((packed)) {
    uint8_t       sc_header[512];
    McMetaProfile profile;
    McFact        facts[MC_MAX_FACTS];
    McArtSlot     gallery[MC_MAX_GALLERY];
    McRpgState    rpg;
    char          chat_tail[1280];
} McSaveBlock;

_Static_assert(sizeof(McDrawOp) == 14, "McDrawOp must be 14 B");
_Static_assert(sizeof(McMusicSlot) == 72, "McMusicSlot must be 72 B");
_Static_assert(sizeof(McMetaProfile) == 1024, "McMetaProfile must be 1024 B");
_Static_assert(sizeof(McArtSlot) == 512, "McArtSlot must be 512 B");
_Static_assert(sizeof(McSaveBlock) == MC_BLOCK_BYTES, "McSaveBlock must be 8192 B");

static McSaveBlock g_mc __attribute__((aligned(64)));
static int g_mc_inited     = 0;
static int g_mc_has_save   = 0;
static int g_mc_loaded     = 0;
static int g_mc_slot       = 0;
static int g_mc_autoload   = 1;
static int g_mc_bgm        = 1;
static int g_mc_sfx        = 1;
static int g_mc_show_badge = 1;
static int g_mc_voice      = 0; /* Default OFF */

static uint8_t *g_pad1 = NULL;
static uint8_t *g_pad2 = NULL;

static int g_ev_ioe  = -1;
static int g_ev_err  = -1;
static int g_ev_timo = -1;
static int g_ev_new  = -1;

/* Custom 16x16 4-bit PSXGPT brain/chip icon for the PS1 BIOS Memory Card screen */
static const uint16_t MC_ICON_PAL[16] = {
    0x0000, /* 0: dark bg (transparent/black) */
    0x3482, /* 1: deep indigo */
    0x6945, /* 2: mid blue */
    0x7E08, /* 3: bright cyan */
    0x7FFF, /* 4: crisp white */
    0x1B9F, /* 5: amber gold */
    0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000
};

static const uint8_t MC_ICON_16X16[128] = {
    /* 16 rows x 8 bytes (2 nibbles/byte, low nibble = left pixel) */
    0x11,0x11,0x11,0x11,0x11,0x11,0x11,0x11,
    0x12,0x22,0x22,0x22,0x22,0x22,0x22,0x21,
    0x12,0x33,0x33,0x33,0x33,0x33,0x33,0x21,
    0x12,0x13,0x44,0x44,0x44,0x44,0x31,0x21,
    0x12,0x13,0x41,0x11,0x11,0x41,0x31,0x21,
    0x12,0x13,0x41,0x55,0x55,0x41,0x31,0x21,
    0x12,0x13,0x41,0x54,0x45,0x41,0x31,0x21,
    0x12,0x13,0x41,0x54,0x45,0x41,0x31,0x21,
    0x12,0x13,0x41,0x55,0x55,0x41,0x31,0x21,
    0x12,0x13,0x41,0x11,0x11,0x41,0x31,0x21,
    0x12,0x13,0x44,0x44,0x44,0x44,0x31,0x21,
    0x12,0x33,0x33,0x33,0x33,0x33,0x33,0x21,
    0x12,0x25,0x25,0x25,0x52,0x52,0x52,0x21,
    0x12,0x22,0x22,0x22,0x22,0x22,0x22,0x21,
    0x12,0x22,0x22,0x22,0x22,0x22,0x22,0x21,
    0x11,0x11,0x11,0x11,0x11,0x11,0x11,0x11,
};

static void fill_sc_header(McSaveBlock *blk) {
    memset(blk->sc_header, 0, sizeof(blk->sc_header));
    blk->sc_header[0] = 'S';
    blk->sc_header[1] = 'C';
    blk->sc_header[2] = 0x11; /* 1 icon frame */
    blk->sc_header[3] = 0x01; /* 1 block (8192 B) */
    /* Shift-JIS title: "PSXGPT 4.0" */
    static const uint8_t sjis_title[] = {
        0x82,0x6F, 0x82,0x72, 0x82,0x77, 0x82,0x66, 0x82,0x6F, 0x82,0x73, /* PSXGPT */
        0x81,0x40,                                                         /* space */
        0x82,0x53, 0x81,0x44, 0x82,0x4F,                                   /* 4.0 */
        0x00
    };
    memcpy(blk->sc_header + 4, sjis_title, sizeof(sjis_title));
    memcpy(blk->sc_header + 96, MC_ICON_PAL, sizeof(MC_ICON_PAL));
    memcpy(blk->sc_header + 128, MC_ICON_16X16, sizeof(MC_ICON_16X16));
}

static uint32_t mc_payload_crc(const McSaveBlock *blk) {
    const uint8_t *p = ((const uint8_t *)blk) + 512u + 12u;
    uint32_t len = MC_BLOCK_BYTES - (512u + 12u);
    return psxq_crc32(p, len);
}

static void mc_reset_blank(void) {
    memset(&g_mc, 0, sizeof(g_mc));
    fill_sc_header(&g_mc);
    g_mc.profile.magic   = MC_MAGIC;
    g_mc.profile.version = MC_VERSION;
    g_mc.profile.flags   = MC_FLAG_AUTOLOAD | MC_FLAG_BGM | MC_FLAG_SFX;
    g_mc.profile.last_expert_id = 0;
    g_mc_show_badge = 1;
    g_mc_voice      = 0;
}

static int mc_wait_sw_event(void) {
    for (volatile uint32_t i = 0; i < 600000u; i++) {
        if (TestEvent(g_ev_ioe) == 1)  return 1;  /* IOE */
        if (TestEvent(g_ev_new) == 1)  return 2;  /* NEW card */
        if (TestEvent(g_ev_err) == 1)  return -1; /* ERROR */
        if (TestEvent(g_ev_timo) == 1) return -2; /* TIMEOUT */
    }
    return -3;
}

static void mc_clear_sw_events(void) {
    TestEvent(g_ev_ioe);
    TestEvent(g_ev_err);
    TestEvent(g_ev_timo);
    TestEvent(g_ev_new);
}

static void mc_enter_bios(void) {
    DrawSync(0);
    StopPAD();
    StopCallback();
    ExitCriticalSection();

    InitCARD(0);
    StartCARD();
    _bu_init();

    EnterCriticalSection();
    if (g_ev_ioe < 0) {
        g_ev_ioe  = OpenEvent(SwCARD, EvSpIOE,    EvMdNOINTR, NULL);
        g_ev_err  = OpenEvent(SwCARD, EvSpERROR,  EvMdNOINTR, NULL);
        g_ev_timo = OpenEvent(SwCARD, EvSpTIMOUT, EvMdNOINTR, NULL);
        g_ev_new  = OpenEvent(SwCARD, EvSpNEW,    EvMdNOINTR, NULL);
    }
    EnableEvent(g_ev_ioe);
    EnableEvent(g_ev_err);
    EnableEvent(g_ev_timo);
    EnableEvent(g_ev_new);
    ExitCriticalSection();
}

static void mc_leave_bios(void) {
    StopCARD();
    EnterCriticalSection();
    RestartCallback();
    if (g_pad1 && g_pad2) {
        EnterCriticalSection();
        InitPAD(g_pad1, 34, g_pad2, 34);
        StartPAD();
        ChangeClearPAD(0);
        ExitCriticalSection();
    }
}

static int mc_ensure_mounted(int slot) {
    if (!g_mc_inited || slot < 0 || slot > 1) return -1;
    int chan = (slot == 1) ? 0x10 : 0x00;
    mc_clear_sw_events();
    int ci = _card_info(chan);
    (void)ci;
    int r1 = mc_wait_sw_event();
    if (r1 < 0) return -1;
    if (r1 == 2) {
        mc_clear_sw_events();
        int cl = _card_load(chan);
        (void)cl;
        int r2 = mc_wait_sw_event();
        if (r2 < 0) return -2;
    }
    return 0;
}

void memcard_init(uint8_t *pad1, uint8_t *pad2) {
    g_pad1 = pad1;
    g_pad2 = pad2;
    mc_reset_blank();
    g_mc_inited = 1;
}

static int try_read_slot_bios(int slot, McSaveBlock *out) {
    if (mc_ensure_mounted(slot) != 0) return -1;
    int fd = open(MC_PATHS[slot], FREAD);
    if (fd < 0) return -2;
    int n = read(fd, out, MC_BLOCK_BYTES);
    close(fd);
    if (n != (int)MC_BLOCK_BYTES) return -3;
    if (out->sc_header[0] != 'S' || out->sc_header[1] != 'C') return -4;
    if (out->profile.magic != MC_MAGIC || out->profile.version != MC_VERSION) return -5;
    if (out->profile.crc32 != mc_payload_crc(out)) return -6;
    return 0;
}

static int verify_slot_readback_bios(int slot, const McSaveBlock *expected) {
    if (mc_ensure_mounted(slot) != 0) return -1;
    int fd = open(MC_PATHS[slot], FREAD);
    if (fd < 0) return -2;
    uint8_t chunk[256];
    const uint8_t *exp = (const uint8_t *)expected;
    for (uint32_t off = 0; off < MC_BLOCK_BYTES; off += sizeof(chunk)) {
        int n = read(fd, chunk, sizeof(chunk));
        if (n != (int)sizeof(chunk) || memcmp(chunk, exp + off, sizeof(chunk)) != 0) {
            close(fd);
            return -3;
        }
    }
    close(fd);
    return 0;
}

int memcard_probe_and_autoload(void) {
    g_mc_has_save = 0;
    g_mc_loaded   = 0;
    if (!g_mc_inited) return -1;

    mc_enter_bios();
    int found_slot = -1;
    for (int s = 0; s < 2; s++) {
        if (try_read_slot_bios(s, &g_mc) == 0) {
            found_slot = s;
            break;
        }
    }
    mc_leave_bios();

    if (found_slot >= 0) {
        g_mc_has_save = 1;
        g_mc_slot     = found_slot;
        uint32_t fl     = g_mc.profile.flags;
        g_mc_autoload   = (fl & MC_FLAG_AUTOLOAD) ? 1 : 0;
        g_mc_bgm        = (fl & MC_FLAG_BGM) ? 1 : 0;
        g_mc_sfx        = (fl & MC_FLAG_SFX) ? 1 : 0;
        g_mc_show_badge = (fl & MC_FLAG_HIDE_BADGE) ? 0 : 1;
        g_mc_voice      = (int)((fl & MC_FLAG_VOICE_MASK) >> MC_FLAG_VOICE_SHIFT);
        if (g_mc_voice < 0 || g_mc_voice > 7) g_mc_voice = 0;
        if (g_mc_autoload) {
            g_mc_loaded = 1;
            return 0;
        }
        mc_reset_blank();
        g_mc.profile.flags = fl;
        g_mc_show_badge = (fl & MC_FLAG_HIDE_BADGE) ? 0 : 1;
        g_mc_voice      = (int)((fl & MC_FLAG_VOICE_MASK) >> MC_FLAG_VOICE_SHIFT);
        return -1;
    }
    mc_reset_blank();
    return -1;
}

int memcard_save(int slot) {
    if (!g_mc_inited || slot < 0 || slot > 1) return -1;
    g_mc_slot = slot;
    fill_sc_header(&g_mc);
    g_mc.profile.magic   = MC_MAGIC;
    g_mc.profile.version = MC_VERSION;
    g_mc.profile.save_count++;
    uint32_t fl = 0;
    if (g_mc_autoload)   fl |= MC_FLAG_AUTOLOAD;
    if (g_mc_bgm)        fl |= MC_FLAG_BGM;
    if (g_mc_sfx)        fl |= MC_FLAG_SFX;
    if (slot == 1)       fl |= MC_FLAG_SLOT2;
    if (!g_mc_show_badge) fl |= MC_FLAG_HIDE_BADGE;
    fl |= (((uint32_t)(g_mc_voice & 7)) << MC_FLAG_VOICE_SHIFT) & MC_FLAG_VOICE_MASK;
    g_mc.profile.flags = fl;
    g_mc.profile.crc32 = mc_payload_crc(&g_mc);

    mc_enter_bios();
    int rc = 0;
    if (mc_ensure_mounted(slot) != 0) {
        printf("[MC] mount failed slot=%d\n", slot);
        rc = -1;
        goto out;
    }

    const char *path = MC_PATHS[slot];
    erase(path);
    int fd = open(path, FCREATE | FWRITE | FNBLOCKS(1));
    if (fd < 0) {
        fd = open(path, FCREATE | FNBLOCKS(1));
        if (fd >= 0) {
            close(fd);
            fd = open(path, FWRITE);
        }
    }
    if (fd < 0) {
        printf("[MC] open failed errno=%d\n", _get_errno());
        rc = -2;
        goto out;
    }
    int nw = write(fd, &g_mc, MC_BLOCK_BYTES);
    close(fd);
    if (nw != (int)MC_BLOCK_BYTES) {
        printf("[MC] write failed nw=%d errno=%d\n", nw, _get_errno());
        rc = -3;
        goto out;
    }

    if (verify_slot_readback_bios(slot, &g_mc) != 0) {
        printf("[MC] verify readback failed\n");
        rc = -4;
        goto out;
    }
    g_mc_has_save = 1;
    g_mc_loaded   = 1;

out:
    mc_leave_bios();
    return rc;
}

int  memcard_has_save(void) { return g_mc_has_save; }
int  memcard_is_loaded(void) { return g_mc_loaded; }
int  memcard_get_slot(void) { return g_mc_slot; }
void memcard_set_slot(int slot) { g_mc_slot = (slot == 1) ? 1 : 0; }
int  memcard_get_autoload(void) { return g_mc_autoload; }
void memcard_set_autoload(int on) { g_mc_autoload = on ? 1 : 0; }
void memcard_set_audio_prefs(int bgm_on, int sfx_on) {
    g_mc_bgm = bgm_on ? 1 : 0;
    g_mc_sfx = sfx_on ? 1 : 0;
}
int  memcard_get_saved_bgm(void) { return g_mc_bgm; }
int  memcard_get_saved_sfx(void) { return g_mc_sfx; }
int  memcard_get_show_badge(void) { return g_mc_show_badge; }
void memcard_set_show_badge(int on) { g_mc_show_badge = on ? 1 : 0; }
int  memcard_get_saved_voice(void) { return g_mc_voice; }
void memcard_set_voice_mode(int mode) { g_mc_voice = (mode >= 0 && mode <= 5) ? mode : 0; }

void memcard_set_user_name(const char *name) {
    if (!name) return;
    strncpy(g_mc.profile.user_name, name, sizeof(g_mc.profile.user_name) - 1);
    g_mc.profile.user_name[sizeof(g_mc.profile.user_name) - 1] = 0;
}
const char *memcard_get_user_name(void) { return g_mc.profile.user_name; }

void memcard_set_mem_summary(const char *summary) {
    if (!summary) return;
    strncpy(g_mc.profile.mem_summary, summary, sizeof(g_mc.profile.mem_summary) - 1);
    g_mc.profile.mem_summary[sizeof(g_mc.profile.mem_summary) - 1] = 0;
}
const char *memcard_get_mem_summary(void) { return g_mc.profile.mem_summary; }
uint32_t memcard_get_save_count(void) { return g_mc.profile.save_count; }
void memcard_note_turn(int expert_id) {
    g_mc.profile.total_turns++;
    g_mc.profile.last_expert_id = expert_id;
}

static void norm_fact_key(const char *in, char *out, int outsz) {
    int n = 0;
    int sp = 0;
    for (const char *p = in; *p && n < outsz - 1; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c += 32;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (sp && n > 0) out[n++] = ' ';
            sp = 0;
            out[n++] = c;
        } else {
            sp = 1;
        }
    }
    out[n] = 0;
}

int memcard_fact_lookup(const char *nk, char *out, int outsz) {
    if (!nk || !nk[0] || !out || outsz < 2) return -1;
    char key[32];
    norm_fact_key(nk, key, sizeof(key));
    if (!key[0]) return -1;
    for (int i = 0; i < MC_MAX_FACTS; i++) {
        if (g_mc.facts[i].key[0] && strcmp(g_mc.facts[i].key, key) == 0) {
            strncpy(out, g_mc.facts[i].ans, (size_t)(outsz - 1));
            out[outsz - 1] = 0;
            return 0;
        }
    }
    return -1;
}

int memcard_fact_set(const char *key_in, const char *ans) {
    if (!key_in || !ans || !ans[0]) return -1;
    char key[32];
    norm_fact_key(key_in, key, sizeof(key));
    if (!key[0]) return -1;
    int slot = -1;
    for (int i = 0; i < MC_MAX_FACTS; i++) {
        if (g_mc.facts[i].key[0] && strcmp(g_mc.facts[i].key, key) == 0) {
            slot = i;
            break;
        }
        if (slot < 0 && g_mc.facts[i].key[0] == 0) slot = i;
    }
    if (slot < 0) {
        /* Shift oldest out */
        memmove(&g_mc.facts[0], &g_mc.facts[1], (MC_MAX_FACTS - 1) * sizeof(McFact));
        slot = MC_MAX_FACTS - 1;
    }
    strncpy(g_mc.facts[slot].key, key, sizeof(g_mc.facts[slot].key) - 1);
    g_mc.facts[slot].key[sizeof(g_mc.facts[slot].key) - 1] = 0;
    strncpy(g_mc.facts[slot].ans, ans, sizeof(g_mc.facts[slot].ans) - 1);
    g_mc.facts[slot].ans[sizeof(g_mc.facts[slot].ans) - 1] = 0;
    return 0;
}

int memcard_fact_count(void) {
    int c = 0;
    for (int i = 0; i < MC_MAX_FACTS; i++)
        if (g_mc.facts[i].key[0]) c++;
    return c;
}

int memcard_gallery_save(const char *title, const DrawOp *ops, int n_ops) {
    if (!ops || n_ops <= 0) return -1;
    if (n_ops > MC_GALLERY_OPS) n_ops = MC_GALLERY_OPS;
    /* Avoid duplicate back-to-back saves if user presses Triangle twice on the same art */
    if (g_mc.gallery[0].used && g_mc.gallery[0].n_ops == (uint16_t)n_ops) {
        int same = 1;
        for (int i = 0; i < n_ops && same; i++) {
            if (g_mc.gallery[0].ops[i].op != ops[i].op) { same = 0; break; }
            for (int k = 0; k < 6; k++) {
                if (g_mc.gallery[0].ops[i].v[k] != ops[i].v[k]) { same = 0; break; }
            }
        }
        if (same) return 0;
    }
    /* Shift newest to slot 0 */
    memmove(&g_mc.gallery[1], &g_mc.gallery[0],
            (MC_MAX_GALLERY - 1) * sizeof(McArtSlot));
    memset(&g_mc.gallery[0], 0, sizeof(McArtSlot));
    if (title && title[0]) {
        int lim = (int)sizeof(g_mc.gallery[0].title) - 1;
        strncpy(g_mc.gallery[0].title, title, (size_t)lim);
        g_mc.gallery[0].title[lim] = 0;
        if ((int)strlen(title) > lim && title[lim] != ' ') {
            int cut = lim;
            while (cut > 10 && g_mc.gallery[0].title[cut - 1] != ' ') cut--;
            if (cut > 10) g_mc.gallery[0].title[cut - 1] = 0;
        }
    } else {
        strcpy(g_mc.gallery[0].title, "Saved Art");
    }
    g_mc.gallery[0].n_ops = (uint16_t)n_ops;
    g_mc.gallery[0].used  = 1;
    for (int i = 0; i < n_ops; i++) {
        g_mc.gallery[0].ops[i].op = ops[i].op;
        for (int k = 0; k < 6; k++) g_mc.gallery[0].ops[i].v[k] = ops[i].v[k];
    }
    return 0;
}

int memcard_gallery_count(void) {
    int c = 0;
    for (int i = 0; i < MC_MAX_GALLERY; i++)
        if (g_mc.gallery[i].used && g_mc.gallery[i].n_ops > 0) c++;
    return c;
}

int memcard_gallery_get(int idx, char *title_out, int tsz, DrawOp *ops_out, int max_ops) {
    if (idx < 0 || idx >= MC_MAX_GALLERY) return 0;
    const McArtSlot *s = &g_mc.gallery[idx];
    if (!s->used || s->n_ops == 0) return 0;
    if (title_out && tsz > 0) {
        strncpy(title_out, s->title, (size_t)(tsz - 1));
        title_out[tsz - 1] = 0;
    }
    int n = (int)s->n_ops;
    if (n > max_ops) n = max_ops;
    for (int i = 0; i < n; i++) {
        ops_out[i].op = s->ops[i].op;
        for (int k = 0; k < 6; k++) ops_out[i].v[k] = s->ops[i].v[k];
    }
    return n;
}

int memcard_jukebox_save(const char *title, int style, const uint16_t *freqs,
                         const uint8_t *durs, int n_notes) {
    if (!freqs || !durs || n_notes <= 0) return -1;
    if (n_notes > MC_JUKEBOX_NOTES) n_notes = MC_JUKEBOX_NOTES;
    /* Shift newest tune to slot 0 */
    memmove(&g_mc.profile.jukebox[1], &g_mc.profile.jukebox[0],
            (MC_MAX_JUKEBOX - 1) * sizeof(McMusicSlot));
    memset(&g_mc.profile.jukebox[0], 0, sizeof(McMusicSlot));
    if (title && title[0]) {
        strncpy(g_mc.profile.jukebox[0].title, title, sizeof(g_mc.profile.jukebox[0].title) - 1);
    } else {
        strcpy(g_mc.profile.jukebox[0].title, "Saved Tune");
    }
    g_mc.profile.jukebox[0].style   = (int8_t)((style >= -1 && style < 12) ? style : -1);
    g_mc.profile.jukebox[0].n_notes = (uint8_t)n_notes;
    for (int i = 0; i < n_notes; i++) {
        g_mc.profile.jukebox[0].freqs[i] = freqs[i];
        g_mc.profile.jukebox[0].durs[i]  = durs[i] ? durs[i] : 8;
    }
    return 0;
}

int memcard_jukebox_count(void) {
    int c = 0;
    for (int i = 0; i < MC_MAX_JUKEBOX; i++) {
        if (g_mc.profile.jukebox[i].n_notes > 0 &&
            g_mc.profile.jukebox[i].n_notes <= MC_JUKEBOX_NOTES) {
            c++;
        }
    }
    return c;
}

int memcard_jukebox_get(int idx, char *title_out, int tsz, int *style_out,
                        uint16_t *freqs_out, uint8_t *durs_out, int max_notes) {
    if (idx < 0 || idx >= MC_MAX_JUKEBOX) return 0;
    /* Index only across active slots cleanly */
    int seen = 0;
    for (int i = 0; i < MC_MAX_JUKEBOX; i++) {
        const McMusicSlot *s = &g_mc.profile.jukebox[i];
        if (s->n_notes == 0 || s->n_notes > MC_JUKEBOX_NOTES) continue;
        if (seen == idx) {
            if (title_out && tsz > 0) {
                strncpy(title_out, s->title, (size_t)(tsz - 1));
                title_out[tsz - 1] = 0;
            }
            if (style_out) *style_out = (int)s->style;
            int n = (int)s->n_notes;
            if (max_notes <= 0) return n;
            if (n > max_notes) n = max_notes;
            for (int k = 0; k < n; k++) {
                if (freqs_out) freqs_out[k] = s->freqs[k];
                if (durs_out)  durs_out[k]  = s->durs[k];
            }
            return n;
        }
        seen++;
    }
    return 0;
}

int memcard_jukebox_delete(int idx) {
    if (idx < 0 || idx >= MC_MAX_JUKEBOX) return -1;
    int seen = 0;
    for (int i = 0; i < MC_MAX_JUKEBOX; i++) {
        if (g_mc.profile.jukebox[i].n_notes == 0 ||
            g_mc.profile.jukebox[i].n_notes > MC_JUKEBOX_NOTES) continue;
        if (seen == idx) {
            if (i < MC_MAX_JUKEBOX - 1) {
                memmove(&g_mc.profile.jukebox[i], &g_mc.profile.jukebox[i + 1],
                        (size_t)(MC_MAX_JUKEBOX - 1 - i) * sizeof(McMusicSlot));
            }
            memset(&g_mc.profile.jukebox[MC_MAX_JUKEBOX - 1], 0, sizeof(McMusicSlot));
            return 0;
        }
        seen++;
    }
    return -1;
}

void memcard_append_chat(const char *line) {
    if (!line || !line[0]) return;
    int cap = (int)sizeof(g_mc.chat_tail);
    int cur = (int)strlen(g_mc.chat_tail);
    int add = (int)strlen(line);
    if (add >= cap - 4) {
        line += add - (cap - 4);
        add = (int)strlen(line);
    }
    if (cur + add + 2 >= cap) {
        int drop = (cur + add + 2) - (cap - 1);
        if (drop >= cur) {
            cur = 0;
            g_mc.chat_tail[0] = 0;
        } else {
            memmove(g_mc.chat_tail, g_mc.chat_tail + drop, (size_t)(cur - drop + 1));
            cur -= drop;
        }
    }
    if (cur > 0) g_mc.chat_tail[cur++] = '\n';
    memcpy(g_mc.chat_tail + cur, line, (size_t)add);
    cur += add;
    g_mc.chat_tail[cur] = 0;
}
