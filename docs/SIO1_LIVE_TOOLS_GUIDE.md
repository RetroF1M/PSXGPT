# PSXGPT — Experimental Online Tools Guide (`SIO1` + Emulators + EmulatorJS + Untested Hardware Spec)

> **100% Offline First & Zero Cloud LLM:**
> Online Search (**Experimental Live Tools**) is **OFF by default** (`Settings -> [Online Search: OFF]`). Web tools work over the PS1 serial port, or EmulatorJS — running 100% on the PS1. When enabled, PSXGPT still runs **100% of its neural inference, routing, and chat strictly on the 1994 PlayStation 1's int8 transformer** — the external bridge acts solely as a raw factual ASCII snippet retriever across **free, keyless public APIs** (Open-Meteo Weather & World Clock, ESPN Sports Scores & Standings, Open Exchange Rate, Free Dictionary, TheMealDB Recipes, TVMaze, OpenLibrary, Wikipedia REST/Extracts via `certifi`, DuckDuckGo Instant, and Google News RSS).

---

## 1. Visual Header Status Icon & Controls

PSXGPT renders a live pixel-art **Globe / Signal icon** directly in the top chat header:

| Header Icon | Status | Meaning |
|---|---|---|
| **Muted Grey Globe** | `OFF` (Default) | 100% offline mode. `SIO1` hardware & IRQs are completely disabled. |
| **Bright Green Globe + Signal Arc (`NET`)** | `ON (Connected)` | `PING -> PONG` hardware/bridge handshake succeeded! Live factual search is active. |
| **Cyan Pulsing Globe (`WEB`)** | `Searching...` | Active live factual query in flight (hard 2.5s timeout, zero hang). |
| **Amber/Red Slashed Globe (`NOHW`)** | `ON (No Bridge)` | Online Search is toggled ON, but no `SIO1` adapter / TCP bridge / EmulatorJS bridge replied to `PING`. Falls back cleanly offline. |

### How to Toggle & Trigger
1. Open **`SELECT` → `Settings` → `[Online Search: OFF / ON]`**. Toggling ON immediately runs a 400 ms `PING -> PONG` link probe and updates the header icon.
2. **Smart Freshness Routing (when ON & Connected):**
   - **Live queries** (weather today/tomorrow, world clock, sports scores & standings, breaking news, currency conversion, dictionary, recipes, TV shows, books) go **straight to Web**.
   - **Encyclopedia `LOOKUP`s** (celebrities, leaders, world facts) query **Live Web FIRST** when connected (preventing stale Factbook facts like recent celebrity deaths or leadership changes!), seamlessly falling back to offline `FACTBK.BIN` on miss/timeout.
   - **`E04_MATH` & `E05_SCIENCE`** stay fast & local first (`SOLVE`/`CALC` & `SCIENCE.BIN`), escalating to Web automatically on a miss!
3. **Explicit Override:** Prefix any prompt with `web <query>` or `search <query>`.
4. **Anti-Misfire Guard:** Casual greetings (`"hello"`), pronoun follow-ups (`"what is it?"`, `"who is he?"`), jokes/naming/stories, drawing, music, and `chat <msg>` are **blocked** from touching the web even when Online Search is ON.

---

## 2. Unified Wire Protocol (`115,200 bps`, `8-N-1`)

Every target (real Fat PS1 + ESP32, PCSX-Redux, and EmulatorJS) uses the exact same minimal ASCII contract:

| Direction | Frame | Description |
|---|---|---|
| **PS1 → Bridge** | `PING\n` | Link detection handshake (sent on toggle ON). |
| **Bridge → PS1** | `PONG\x04` | Confirms working bridge/hardware (`0x04` = EOT). |
| **PS1 → Bridge** | `Q:<7-bit ASCII query>\n` | Live factual snippet request (`<= 92` bytes). |
| **Bridge → PS1 (Hit)** | `<sanitized 7-bit ASCII>\x04` | Clean 2–3 complete sentences (`<= 460` bytes, sentence-trimmed, zero mid-word cutoffs) ending with EOT (`0x04`). |
| **PS1 → Bridge** | `NEXT\n` | Fetches the next `<= 460`-byte sentence-complete page of a long reply (when reply ends with `(say "more")`). |
| **Bridge → PS1 (Miss)** | `ERR:SKIP\x04` / `ERR:END\x04` / `ERR:OFFLINE\x04` | Immediate clean fallback to offline PS1 brains (zero random links or unrelated headlines!). |

---

## 3. Target A — Desktop Emulator (PCSX-Redux `SIO1 Server`, Raw Mode)

> **Why `SIO1 Server` (and NOT `SIO1 Client`)?**
> In PCSX-Redux's source (`src/core/sio1-server.cc`), `SIO1 Client` explicitly rejects `Raw` mode (it only supports Protobuf). Only **`SIO1 Server`** supports **`Raw`** byte mode! Because of this, `tools/psxgpt_sio1_bridge.py` defaults to **auto-reconnecting TCP client mode**, connecting straight to PCSX-Redux's `SIO1 Server` on `127.0.0.1:6699`. *(Note: Recent standalone DuckStation builds removed `SIO1` TCP redirection from their UI and run PSXGPT in offline mode.)*

1. **In PCSX-Redux:**
   - Open **Configuration → Emulation** (or **Configuration → SIO1**):
     - **SIO1 Mode:** **`Raw`** *(NOT Protobuf!)*
     - **SIO1 Server:** **ON** (checked), Port **`6699`**
     - **SIO1 Client:** **OFF** (unchecked)
   - Boot the PSXGPT `.cue` disc image (2 MiB retail RAM).
2. **Start the zero-dependency Python factual bridge on your PC:**
   ```bash
   python tools/psxgpt_sio1_bridge.py
   ```
   *(Connects automatically to `127.0.0.1:6699` and auto-reconnects whenever you restart PCSX-Redux! Pass `--listen` only if you want server mode for a custom TCP client.)*
3. **In PSXGPT:**
   - Press `SELECT` → **Settings** → **`[Online Search: ON]`**.
   - The PS1 sends `PING\n`, receives `PONG\x04`, prints `Online Search: CONNECTED (SIO1/Web Bridge)`, and turns the header Globe icon **bright green (`NET`)**!
   - Try `"web what is the weather in tokyo?"`, `"who did man utd play last?"`, or `"convert 100 usd to gbp"`!

---

## 4. Target B — Browser Demo (`EmulatorJS` RAM Mailbox)

Because browser emulators do not expose raw TCP sockets, PSXGPT exports a discoverable 624-byte Main RAM mailbox (`g_psxgpt_net_mailbox`, magic `0x54454E50` `'PNET'`, offset `0x04CAE8` in the `v4.1` build; check `mipsel-none-elf-nm` for custom builds):

```c
typedef struct {
    uint32_t magic;         /* 0x54454E50 ('PNET') */
    uint32_t version;       /* 1 */
    volatile uint32_t cmd;  /* 0=IDLE, 1=REQ, 2=RESP_OK, 3=RESP_ERR, 4=PING, 5=NEXT */
    uint32_t seq;           /* increments on every request */
    char     query[96];     /* NUL-terminated ASCII query */
    char     reply[512];    /* NUL-terminated ASCII snippet */
} NetMailbox;
```

- When the web demo's opt-in Online toggle is enabled, `psxgpt-bridge.js` scans/reads `g_psxgpt_net_mailbox.cmd`:
  - On `cmd == 4 (PING)`: writes `"PONG\0"` to `reply` and sets `cmd = 2 (RESP_OK)` → header icon turns **bright green (`NET`)**!
  - On `cmd == 1 (REQ)`: reads `query`, fetches CORS-enabled public factual APIs (`Open-Meteo`, `ESPN`, `Open Exchange Rate`, `Free Dictionary`, `TheMealDB`, `TVMaze`, `OpenLibrary`, `Wikipedia REST/Extracts`), sanitizes to `<= 460` ASCII bytes on a sentence boundary, writes `reply`, and sets `cmd = 2 (RESP_OK)` (or `3` on miss).
- When the web toggle is OFF (default), JS never touches the mailbox, `PING` times out in 400 ms, and PSXGPT stays 100% offline.

---

## 5. Target C — Real 1994 Fat PlayStation 1 Serial Link (`SIO1`) *(UNTESTED DRAFT SPEC)*

> **Safety & Status Warning — Untested on Physical Hardware:**
> The `SIO1` UART protocol (`115,200 bps`, `8-N-1`) has so far **only been tested in emulators** (PCSX-Redux raw `SIO1` Server). We have **not** tested any microcontroller adapter or physical wiring on a real PlayStation 1 console yet, so we are intentionally **not** publishing a beginner wiring tutorial until it is physically verified.
>
> **For experienced PS1 hardware tinkerers only (at your own risk):** Improper wiring on the rear `SIO1` port — especially shorting the PS1's `+3.3V` rail — can blow internal PlayStation SMD fuses. Do not attempt hardware modifications unless you are comfortable verifying pinouts with a multimeter and powering your microcontroller independently.

### Hardware Compatibility & Feature Parity
- **Supported consoles (in theory):** Fat PlayStation 1 models with a rear `SIO1` Serial I/O port (`SCPH-1000`–`SCPH-9000`, native 3.3V TTL UART). *(PSone slim `SCPH-101` and PS2 PS1-mode do not have `SIO1` hardware.)*
- **Feature parity:** Because a Wi-Fi microcontroller (such as an ESP32) only needs to relay the plain ASCII wire frames (`PING\n`, `Q:...\n`, `NEXT\n` ↔ `<reply>\x04`) over TCP to `tools/psxgpt_sio1_bridge.py --listen` running on a PC or Raspberry Pi on your home LAN, a working adapter would have the **exact same capabilities** as the PCSX-Redux emulator bridge (weather, world clock, ESPN scores & standings, currency, dictionary, recipes, TV/books, Wikipedia, DuckDuckGo Instant Answer, Google News RSS, and `"more"` pagination — zero cloud LLM).

### Bridge Server Command (For Hardware Testing on a Trusted LAN)
```bash
python tools/psxgpt_sio1_bridge.py --listen --host 0.0.0.0 --port 6699
```
*(By default without `--host 0.0.0.0`, the bridge binds strictly to `127.0.0.1` localhost.)*

If you have the hardware experience and want to test a real Fat PS1 + ESP32/UART bridge against the protocol in Section 2, pull requests and verified hardware notes are very welcome!
