# PSXGPT — Technical Architecture & PS1 Memory Map

PSXGPT is an offline-first hybrid AI application engineered for stock **1994 retail Sony PlayStation 1** hardware: a 33.8688 MHz MIPS R3000A CPU + GTE coprocessor, **2 MiB Main RAM**, **1 MiB VRAM**, **512 KiB SPU RAM**, a **2× CD-ROM drive**, and an **8 KiB Memory Card block**.

All runtime code described below can be inspected directly in [`src/`](../src/) and [`include/`](../include/) and rebuilt bit-for-bit via [docs/BUILDING.md](BUILDING.md).

---

## 1. Hybrid Design: Neural vs. Deterministic vs. Retrieval

A 1.4M-parameter int8 model running in 2 MiB RAM cannot memorize an encyclopedia or draw 30,000 objects from weights alone. PSXGPT deliberately splits work across four clear layers:

| Layer | What it does | Examples |
|---|---|---|
| **Pure Neural Generation (On-PS1 Transformer)** | Conversational chat, routing, tool-call intent emission, freehand pixel-art GPU commands (`E03_NEURALDRW`), live musical note/rhythm composition (`E02_COMPOSER`), and original art/song titles | `"how are you?"`, `"neural draw a robot"`, `"compose spooky music"` |
| **Deterministic On-PS1 Engines** | Exact C linear-algebra / PEMDAS / percentage solver (`tools.c`), 10-style procedural Dream Art GPU renderer (`tools.c`, `art.c`), and 32-bit fixed-point Klatt/NRL speech synthesizer (`speech.c`) | `"solve 3x + 7 = 22"`, `"dream"`, all 7 retro voices |
| **Offline CD-ROM Retrieval (1-Sector Streaming)** | 2,383,303 Wikipedia lead summaries (`FACTBK.BIN`), 547 science guides (`SCIENCE.BIN`), 30,189 vector shapes (`OBJECTS.BIN`), 21,679 melodies (`MELODIES.BIN`) | `"who is stephen hawking?"`, `"why is ocean water salty?"`, `"draw a dragon"` |
| **Optional Online Live Lookups (OFF by Default)** | Keyless public factual APIs bridged over `SIO1` UART (115,200 bps) or EmulatorJS RAM mailbox (`net_search.c`) — zero cloud LLM | `"web weather in tokyo"`, `"convert 100 usd to gbp"` |

---

## 2. Exact Retail PlayStation 1 Memory Maps (`v4.1`)

### 2.1 Main RAM (`2 MiB`: `0x80000000 – 0x80200000`)

Measured directly from the released `v4.1` `psxgpt_chat.elf` linker map (`_end = 0x801F3E58`, `SYSTEM.CNF` `STACK=0x801FFFF0`):

| Address Range | Size | Owner / Contents |
|---|---|---|
| `0x80000000 – 0x8000FFFF` | `64.00 KiB` | PlayStation BIOS kernel & exception vectors |
| `0x80010000 – 0x8004C6F0` | `241.73 KiB` | `.text` + `.rodata` (`PSXCHAT.EXE` code, 231-rule G2P & formant tables, font, UI, GTE kernels) |
| `0x8004C6F0 – 0x8004CAC8` | `0.96 KiB` | `.data` (initialized globals, incl. `PNET` mailbox header at `0x8004CAE8`) |
| `0x8004CAC8 – 0x801F3ED8` | `1,692.99 KiB` | `.bss` static buffers (zero heap / zero `malloc` at runtime!): |
| └ `g_active_expert` | `856.00 KiB` | Active specialist `.qexpert` weights (`E00..E05`, `875,556 B` each) |
| └ `g_shared_emb` | `530.00 KiB` | Shared frozen int8 token embedding table (`SHARED.EMB`, `4,096 × 128`) |
| └ `G` (`infer.c`) | `161.83 KiB` | KV8 cache (`7L × 320 ctx × 32 Dkv`), activations, scratch buffers |
| └ `g_bpe_buf` + `g_ht_rank` | `64.19 KiB` | `BPE31.BIN` vocab (`56 KiB`) + 4,192-slot open-address merge hash table (`8.19 KiB`) |
| └ `g_router_buf` | `26.00 KiB` | `R0_ROUTER` v3 int8 MLP (`ROUTER.BIN`, `25,756 B`) |
| └ `R` (`chat_main.c`) | `24.30 KiB` | Double-buffered GPU ordering tables + `12 KiB/frame` primitive buffers |
| └ `g_mc` (`memcard.c`) | `8.00 KiB` | 1-block Sony Memory Card staging buffer |
| └ `g_bgm_*`, `g_lines`, `g_idx_sec`, etc. | `~22.67 KiB` | ProTracker MOD pattern data (`4.88 KiB`), chat scrollback, 1-sector Factbook index cache, ISR stack (`4 KiB`) |
| `0x801F3E58 – 0x80200000` | **`48.41 KiB`** | **Free Retail Stack** (`48.40 KiB` below `SP = 0x801FFFF0`; hard build floor `_end <= 0x801F3F00`) |

### 2.2 CPU Scratchpad SRAM (`1 KiB`: `0x1F800000 – 0x1F8003FF`)

Zero-wait-state data SRAM inside the R3000A (`include/fx.h`, `include/fx_gte.h`, `src/infer.c`):
- **`fx_linear_q16_batch3` / GTE matmul:** Holds the active 128-wide int16 input activation row and fused requantization/ReLU accumulators to avoid Main RAM bus stalls during inner loops.
- **`run_attn_for_token`:** Copies the 32-byte query head `qh` to `0x1F800000..0x1F80001F` and accumulates the 32-element `int64_t` context vector at `0x1F800040..0x1F80013F` (`256 B`, 64-byte aligned), then copies out to Main RAM.

### 2.3 Video RAM (`1 MiB`: `1024 × 512` 16-bit pixels)

| VRAM Region (`x`, `y`) | Size | Purpose |
|---|---|---|
| `x = 0..319, y = 0..239` | `150 KiB` | Display Framebuffer A (`320 × 240`, 16-bit) |
| `x = 0..319, y = 240..479` | `150 KiB` | Display Framebuffer B (`320 × 240`, double-buffered) |
| `x = 320..383, y = 0..511` | `64 KiB` | Relocated UI bitmap font (`320,0`), logo (`320,256`), and CLUTs |
| **`x = 384..1023, y = 0..511`** | **`640 KiB`** | **VRAM/SPU Software Brain Cache — Part 1** (`l2_cache.c`, 256-line `LoadImage`/`StoreImage` DMA strips) |

### 2.4 Sound RAM (`512 KiB`: `0x00000 – 0x7FFFF`)

Hardware SPU reverb is permanently disabled so the top `384 KiB` stays 100% clean for cached neural weights:

| SPU RAM Range | Size | Purpose |
|---|---|---|
| `0x00000 – 0x0100F` | `4.02 KiB` | PSn00bSDK reserved capture / dummy region |
| `0x01010 – 0x01AFF` | `2.73 KiB` | `snd_data` harmonic synth waveform (Voices 0, 1, 2, 3, 4: AI Composer, 21K Melodies, UI SFX) |
| `0x01B00 – 0x0B17F` | `37.62 KiB` | 12-instrument 4-channel ProTracker MOD ADPCM bank (`BGM.BIN`, Voices 5–8) |
| `0x0B200 – 0x1FFF0` | `83.48 KiB` | **Live On-PS1 Klatt/SAM ADPCM Speech Buffer** (Voice 9 + Voice 11 echo/chorus; ~13.56 s per chunk) |
| **`0x20000 – 0x7FFFF`** | **`384.00 KiB`** | **VRAM/SPU Software Brain Cache — Part 2** (`l2_cache.c`, 64 KiB SPU DMA bursts; **hard ceiling `0x20000` enforced in `sound.c` and `speech.c`**) |

---

## 3. Model Topology, GTE Matmul & Software Brain Cache

- **6-Brain Disc-Swapped Mixture of Experts (`EXPERTS.PAK`, `5.02 MiB`):**
  - 6 specialist 7-layer, 128-wide Transformers (`Hq=4`, `Dkv=32` MQA, `F=320` ReLU, `CTX_MAX=320` runtime KV window, adjacent-pair RoPE via Q15 LUT) sharing one frozen `SHARED.EMB` (`4,096 × 128` int8, `540,940 B`, CRC32 `0x94B095C4`).
  - **Active parameters per turn:** `1,394,560` (~1.4M). **Total parameters on disc:** ~`5.77M` (`5,745,920` transformer + `~25K` `R0_ROUTER` v3 int8 MLP = `5.56 MiB` total weights).
  - **Quantization (`PSXQ v2`, `src/psxq.c`):** ALL-int8 per-row weights with Q0.16 per-row scales; 4-byte unrolled IEEE 802.3 CRC32 verifies every expert load and software cache restore.
- **GTE `MVMVA` Acceleration (`include/fx_gte.h`):**
  - Packs 3 consecutive int8 weight rows into the GTE rotation matrix (`RT11..RT33`) and feeds int16 activations via `V0` (`mtc2`), executing `cop2 0x486012` (`MVMVA`) to compute 3 dot products in parallel per 3-element step (~2.5–2.6 tok/s on stock 33.87 MHz clock).
- **VRAM/SPU Software Brain Cache (`src/l2_cache.c`, `src/expert_loader.c`):**
  - When swapping away from `E00_GENERAL` (or another active expert), the `855 KiB` binary is DMA'd into `640 KiB` off-screen VRAM + `384 KiB` SPU RAM (`0x20000..0x7FFFF`).
  - Restoring a cached brain takes **~0.62 s** (37 VBlanks) with full CRC32 verification — zero CD-ROM seek — vs. **~4.15 s** (249 VBlanks) for a cold 2× CD-ROM stream (128-sector bursts). If CRC32 ever fails, it transparently falls back to CD-ROM.

---

## 4. Live On-PS1 Speech Synthesis (`src/speech.c`, `include/speech_tables.h`)

- **Zero voice files on CD:** Entirely synthesized on the 33.8 MHz PS1 CPU in pure 32-bit fixed-point C (zero floats, zero heap).
- **Stage 1 — Contextual English G2P:** 122 irregular words + 231 contextual NRL-inspired letter-to-sound rules (packed in `3,702 B` `.rodata`) + smart number and year-range expansion (`1879-1955` → *"eighteen seventy nine to nineteen fifty five"*).
- **Stage 2 — Coarticulating Klatt Cascade + SAM Synth:** 3-resonator cascade (`R1 -> R2 -> R3`) + parallel bandpass fricative resonator (`RF`) at `11,025 Hz` (hardware SPU pitch `0x0400`), with consonant-vowel locus transitions, 3-phase stop closure/burst/VOT, gliding diphthongs, Rosenberg glottal pulse (`Paul`, `Betty`, `Deep`, `Chip`, `HAL`) or buzz pulse + 36 Hz ring-modulation (`SAM`, `Cyborg`).
- **Stage 3 — Streaming Sony 4-bit ADPCM + Hardware Playback:** Hot `-O2` register-resident `synth_encode_frame84()` encodes 84 samples (3 ADPCM blocks) per 7.62 ms frame into an `8 KiB` stack buffer and uploads via KSEG1 DMA4 to SPU `0x0B200..0x1FFF0` (`~0.37–0.43 s` on Mednafen). Hardware SPU Voice 9 plays asynchronously at 0% CPU load; Voice 11 adds a 66 ms slapback echo (`Deep`) or `-4.3%` detuned dual-voice chorus (`Cyborg`).
- **Seamless Breath Continuation:** Replies longer than the `83.5 KiB` (~13.56 s) buffer cleanly break at the last sentence (`. ! ?`) or word boundary, hold BGM smoothly ducked at `2/16` (`12.5%`) for a `0.20 s` breath pause, refill SPU `0x0B200` from the main loop (`speech_poll()` in `present()`, keeping 60 Hz VSync BGM uninterrupted), and continue to the end. Pressing `O` (`CIRCLE`) halts immediately.

---

## 5. CD-ROM Streaming & 1-Block Memory Card Layout

- **CD-ROM Image (`406,623,168 B` / `387.79 MiB`, 13 files, ~252 MiB free):**
  - `FACTBK.IDX` (`32.00 MiB`) + `FACTBK.BIN` (`291.77 MiB`): Open-addressed FNV-1a hash index with `#REDIRECT` support, streaming one `2 KiB` sector at a time (`src/factbook.c`, stack-local data sector buffer).
  - `OBJECTS.BIN` (`4.28 MiB`, 30,189 shapes), `MELODIES.BIN` (`1.49 MiB`, 21,679 tunes), `SCIENCE.BIN` (`182.2 KiB`, 547 guides), `BGM.BIN` (`44.0 KiB`, ProTracker MOD).
- **Memory Card (`src/memcard.c`, 1 block = `8,192 B`):**
  - Shift-JIS SC header + custom 16×16 PSXGPT icon, user profile name, up to 16 personal facts, 6 saved artworks (34 GPU `DrawOp`s each), 6 saved Music Jukebox tunes, 1,280-byte rolling ASCII chat tail, audio/display prefs + 3-bit voice preset (`MC_FLAG_VOICE_MASK`, bits 5–7), protected by IEEE CRC32 with readback verification.
- **Opt-In Online Tools (`src/net_search.c`):**
  - Completely disabled until toggled ON in Settings. Supports bare-metal `SIO1` UART (`0x1F801050`, 115,200 bps 8-N-1) and the 624-byte `PNET` Main RAM mailbox (`0x8004CAE8`) used by EmulatorJS. See [docs/SIO1_LIVE_TOOLS_GUIDE.md](SIO1_LIVE_TOOLS_GUIDE.md).
