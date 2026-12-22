<p align="center">
  <img src="web/psxgpt-logo.png" alt="PSXGPT" width="240" />
</p>

**PSXGPT** is an offline-first multimodal tiny LLM experiment running natively on original **1994 PlayStation 1** hardware, with optional live on-PS1 retro speech synthesis and experimental online lookup tools. All neural inference, routing, graphics, music, and speech synthesis execute directly on the console's 33.8 MHz CPU, 2 MiB of RAM, GPU, SPU sound chip, CD-ROM drive, and Memory Card — no cloud LLM and no PC doing the thinking behind the scenes.

> **Honest disclaimer:** PSXGPT is a tiny 1.4M-parameter offline model squeezed into 2 MiB of 1994 PlayStation RAM. It frequently makes mistakes, loses context on tricky follow-ups, and will confidently give wrong answers. Treat it as a quirky retro LLM experiment, not a dependable assistant.

*Non-commercial homebrew project: PSXGPT is free hobbyist software and is not affiliated with or endorsed by Sony Interactive Entertainment.*

---

## Try It Now

1. **[Play Directly in Your Browser (1-Click Demo)](https://retrof1m.github.io/PSXGPT/)** — Runs the actual PlayStation 1 disc image inside your browser via **EmulatorJS** (not a cloud LLM or browser-side AI). Caches the ~189 MB disc once locally and adds browser-only conveniences: full PS1 SPU audio decoding, PC keyboard typing, optional browser microphone input (Web Speech API, works in fullscreen), reconfigurable controls, and Memory Card `.png` / `.mp3` export. See [web/README.md](web/README.md) to run it locally.
2. **[Download the Latest PS1 Disc Image (`.zip`)](https://github.com/RetroF1M/PSXGPT/releases/latest)** — Extract the `.bin` and `.cue` files to run in offline emulators (PCSX-Redux, DuckStation, etc.) or burn to a CD-R / load on an ODE.

*Real hardware status:* PSXGPT is verified on strict retail-spec emulators (**Mednafen 1.32.1**, **PCSX-Redux**, **EmulatorJS**) and is **actively seeking physical PlayStation 1 console test reports**. Because this is an unlicensed homebrew disc (no Sony license sector), direct boot works via **FreePSXBoot / Unirom**, **Tonyhax International**, or ODE menus (**xStation / PSIO**). See [docs/TESTING.md](docs/TESTING.md) for the tester checklist!

---

## See It Running on PlayStation 1

<p align="center">
  <img src="docs/screenshots/psxgpt_demo.gif" alt="PSXGPT running live on PlayStation 1: boot, settings, chat, neural drawing and Dream Art" width="480" />
  <br />
  <sub><em>Live capture from PSXGPT (v4.1 on PCSX-Redux, <code>-2mb -1mbvram</code>, stock <code>SCPH1001.BIN</code> BIOS): boot, AI Voice selector, live chat, AI Freehand drawing, and Dream Art.</em></sub>
</p>

<p align="center">
  <img src="docs/screenshots/chat_open_convo.png" alt="Natural open conversation on PlayStation 1" width="320" />
  <img src="docs/screenshots/chat_conversation.png" alt="Math, Science and AI Composer tools on PlayStation 1" width="320" />
  <br />
  <sub><em>Left: Pure neural chat (<code>E00_GENERAL</code>). Right: Hybrid tool routing — exact C math solver, offline science retrieval, and live SPU music composition.</em></sub>
</p>

<p align="center">
  <img src="docs/screenshots/neural_draw_robot_ps1.png" alt="Live PS1 GPU freehand space robot drawn by PSXGPT" width="320" />
  <img src="docs/screenshots/dream_art_ps1.png" alt="Live PS1 GPU Dream Art painted and titled by PSXGPT" width="320" />
  <br />
  <sub><em>Left: AI Freehand (<code>E03_NEURALDRW</code> — pure neural PS1 GPU primitives, zero art files). Right: Procedural Dream Art painted on the PS1 GPU with an AI-generated title.</em></sub>
</p>

---

## What It Can Do

<details open>
<summary><b>Original AI Art (AI Freehand, Dream Art &amp; 30K Shape Library)</b></summary>

- **AI Freehand *(Pure Neural — zero CD art files)* (`neural draw a robot in space`, `draw a cat yourself`, `neural draw the eiffel tower at sunset`):** Instead of placing a vector from a library, `E03_NEURALDRW` generates colored PS1 GPU drawing primitives token-by-token from what it learned across 300 objects (plus open-ended attempts).
- **Dream Art *(Procedural GPU + Neural Title)* (`dream`, `dream art`, `abstract art`):** PSXGPT takes over the PlayStation GPU across 10 procedural styles (synthwave grids, moonlit skylines, cosmic orbits, glowing spirals) and invents an original title for the piece.
- **30K Art Library *(CD Retrieval + Neural Colors/Backdrop)* (`draw a dragon at sunset`, `draw a cozy cottage on a sunny day`):** Matches your prompt against 30,189 shapes stored on disc and lets `E01_ARTIST` pick the colors and sky. If an object isn't on disc, it falls back automatically to AI Freehand.

<p align="center">
  <img src="docs/screenshots/neural_draw_gallery.png" alt="PSXGPT 300-Object AI Freehand Gallery" width="760" />
  <br />
  <sub><em>AI Freehand (<code>E03_NEURALDRW</code>) examples rendered on PS1 GPU with zero CD shape files.</em></sub>
</p>

</details>

<details>
<summary><b>Live AI Music Composer &amp; 21K Melodies</b></summary>

- **AI Music Composer *(Pure Neural Notes)* (`[AI COMPOSE]` — `compose spooky music`, `jam a sci-fi synth loop`):** `E02_COMPOSER` generates brand-new notes and rhythms live, plays them across 4 PS1 SPU channels (lead, harmony, bass, percussion), and invents a track title.
- **21K Music Library *(CD Retrieval + Neural Title)* (`[MUSIC LIB]` — `play boss battle music`, `play a chill lofi beat`):** Picks a mood-matched tune from 21,679 melodies on disc, plays it on the PS1 SPU, and invents a song title.

</details>

<details>
<summary><b>Math, Science, 2.38M Offline Wiki &amp; Experimental Online Tools</b></summary>

- **Math &amp; Science Brains *(Neural Routing + Deterministic Solver / CD Guides)*:** `E04_MATH` translates algebra, percentages, PEMDAS, and word problems into an exact on-PS1 C solver (`solve 3x + 7 = 22`, `what is 15% of 240?`). `E05_SCIENCE` routes everyday science questions to 547 offline guides on disc (`why is ocean water salty?`).
- **2.38M Offline Wikipedia *(CD Retrieval)*:** Streams 2,383,303 Wikipedia lead summaries one `2 KiB` CD sector at a time (`who is stephen hawking?`, `what is formula 1?`).
- **Experimental Online Tools / Live Lookups *(Opt-In, OFF by Default)*:** Enable **`SELECT` -> `Settings` -> `Online Search: ON`** to retrieve live weather, world clock, sports scores/standings, currency, dictionary, recipes, TV/books, and live Wikipedia via free keyless public APIs. Web tools work over the PS1 serial port (`SIO1` + `tools/psxgpt_sio1_bridge.py` in PCSX-Redux), or EmulatorJS — running 100% on the PS1 with zero cloud LLM, falling back cleanly to offline brains on any miss.
- **Untested Real-Hardware Serial Link Spec:** The `SIO1` UART protocol (`115,200 bps`) is documented in [docs/SIO1_LIVE_TOOLS_GUIDE.md](docs/SIO1_LIVE_TOOLS_GUIDE.md). **It has only been tested in emulators and has NOT been tested on a physical Fat PS1 or ESP32 yet.**

<p align="center">
  <img src="docs/screenshots/v40_live_tools.png" alt="Opt-in Live Lookups weather example on PlayStation 1" width="320" />
  <img src="docs/screenshots/brains_menu.png" alt="6-Brain MoE selector on PlayStation 1" width="320" />
</p>

</details>

<details>
<summary><b>Live On-PS1 Retro Speech Synthesis (7 Voices &amp; Browser Mic Input)</b></summary>

- **7 Opt-In Retro Voices *(OFF by Default)*:** Enable in **`SELECT` -> `Settings` -> `AI Voice`** (`Paul (DECtalk)`, `Betty (Female)`, `SAM (1982)`, `Deep (Robot)`, `Chip (Droid)`, `HAL (Calm)`, `Cyborg (Synth)` — persisted to your Memory Card).
- **100% On-PS1 Synthesis *(Zero CD Voice Files)*:** Runs a clean-room 32-bit fixed-point English G2P (231 NRL-inspired rules + 122 irregular words) and a coarticulating Klatt 3-formant cascade synthesizer at `11,025 Hz` directly on the PS1 CPU, encodes Sony 4-bit ADPCM on the fly, and streams via DMA into `83.5 KiB` of free SPU RAM (`0x0B200..0x1FFF0`, strictly below the `0x20000` software brain cache).
- **Smooth BGM Ducking, Tool-Call Speech &amp; Auto-Breath:** BGM ducks while talking; music tools hold cleanly until song announcements finish (zero delay when Voice is OFF); long replies pause briefly at sentence boundaries (`~0.2 s` breath) to refill SPU RAM and continue to the end. Press **`○` (Circle)** anytime to stop talking.
- **Browser-Only Microphone Input (`web/`):** Click the mic button or press `F2` (reconfigurable in the **Controls** tab along with every gamepad button and the **End of sentence mic threshold**) to speak prompts into EmulatorJS — works in fullscreen too!

<p align="center">
  <img src="docs/screenshots/settings_voice.png" alt="PSXGPT AI Voice settings menu on PlayStation 1" width="320" />
  <img src="docs/screenshots/about_voices.png" alt="PSXGPT Retro SPU Voices About page on PlayStation 1" width="320" />
</p>

</details>

<details>
<summary><b>Sony Memory Card Support (Art Gallery, Music Jukebox &amp; Preferences)</b></summary>

Inside a single **8 KiB Memory Card block** (`Slot 1` or `Slot 2`, IEEE CRC32-verified), PSXGPT saves:
- Your name (`my name is X`) and up to 16 personal facts (`remember ...`)
- Up to **6 Saved Art pieces** (press `△` in Art View)
- Up to **6 Saved Music Jukebox tunes** (replay anytime from the Jukebox menu)
- Recent chat log, selected AI Voice preset, and audio/display preferences

<p align="center">
  <img src="docs/screenshots/music_jukebox.png" alt="Saved Music Jukebox on PlayStation 1" width="320" />
  <img src="docs/screenshots/prompt_library.png" alt="Prompt Library on PlayStation 1" width="320" />
</p>

</details>

---

## Quick Prompts to Try

Browse more examples anytime inside PSXGPT via **`SELECT` -> `Prompt Library`**.

| Mode | Example Prompts |
|---|---|
| **AI Freehand *(Neural)*** | `neural draw a robot in space` · `draw a cat yourself` |
| **Dream Art *(Procedural)*** | `dream` · `dream art` · `abstract art` |
| **30K Art Library *(CD)*** | `draw a dragon at sunset` · `draw a cozy cottage on a sunny day` |
| **AI Music Composer *(Neural)*** | `compose spooky music` · `jam a sci-fi synth loop` |
| **21K Music Library *(CD)*** | `play boss battle music` · `play a chill lofi beat` |
| **Math &amp; Science** | `solve 3x + 7 = 22` · `what is 15% of 240?` · `why is ocean water salty?` |
| **2.38M Offline Wiki** | `who is albert einstein?` · `what is the capital of japan?` |
| **Memory Card** | `my name is X` · `what is my name?` |
| **Live Lookups *(Opt-In)*** | `web weather in tokyo` · `convert 100 usd to gbp` · `what time is it in seoul?` |

---

## How It Works & Headline Specs

PSXGPT combines small specialist neural models with conventional software tools and offline reference data. The PlayStation 1 runs all local inference, routing, graphics, music, and optional speech synthesis; the CD image carries the model weights and offline datasets. The browser demo runs the PlayStation application through EmulatorJS for accessibility — it is not a cloud LLM or a browser-side replacement for the PS1 runtime.

| Spec | Current Build (`v4.1`) |
|---|---|
| **Target Hardware** | Stock retail PS1: MIPS R3000A @ 33.87 MHz + GTE, `2 MiB` Main RAM, `1 MiB` VRAM, `512 KiB` SPU RAM |
| **Model Topology** | 6-Brain Disc-Swapped MoE (7-layer, 128-wide Transformers sharing one int8 embedding table + 25 KiB int8 MLP router) |
| **Parameters &amp; Weights** | `1,394,560` active (~1.4M) / ~`5.77M` total across 6 brains + router (`5.56 MiB` of int8 weights on disc) |
| **Quantization &amp; Vocab** | ALL-int8 per-row (`PSXQ v2`, Q0.16 scales), 4,096-token BPE |
| **Free Retail Stack** | **`48.41 KiB`** (`0x801F3E58–0x80200000`; `48.40 KiB` below `SP = 0x801FFFF0`, hard `_end` limit `0x801F3F00`) |
| **Software Brain Cache** | `1 MiB` (`640 KiB` off-screen VRAM + `384 KiB` SPU RAM `0x20000..0x7FFFF`, CRC32-verified) |
| **Throughput &amp; Swaps** | `2.5–2.6 tok/s` (GTE `MVMVA` 3-token pipelined); ~`0.62 s` warm cache swap / ~`4.15 s` cold 2× CD stream |
| **Retro Speech Synth** | 7 selectable voices, on-PS1 `11,025 Hz` Klatt/NRL formant synthesis → Sony 4-bit ADPCM (`83.5 KiB` SPU RAM, OFF by default) |
| **Disc Footprint** | `387.79 MiB` (`406,623,168 B`, 13 ISO files, ~252 MiB free on CD) |
| **Verification Status** | Verified in Mednafen 1.32.1, PCSX-Redux, &amp; EmulatorJS; bit-for-bit reproducible `PSXCHAT.EXE`; **physical PS1 testing open** |

---

## Documentation, Source Code & Contributing

- **[src/](src/) &amp; [include/](include/) — Full PS1 C Runtime Source:** Audit the GTE `MVMVA` matmuls (`include/fx_gte.h`), transformer engine (`src/infer.c`), VRAM/SPU software brain cache (`src/l2_cache.c`), 4-ch MOD + music engine (`src/sound.c`), live Klatt/NRL speech synthesizer (`src/speech.c`), Memory Card driver (`src/memcard.c`), and `SIO1` bridge (`src/net_search.c`).
- **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)** — Exact 2 MiB RAM, 1 MiB VRAM, 512 KiB SPU RAM &amp; 1 KiB Scratchpad memory maps and subsystem design.
- **[docs/BUILDING.md](docs/BUILDING.md)** — Build `PSXCHAT.EXE` bit-for-bit from source with PSn00bSDK 0.24, or repack a full `.bin`/`.cue` with release assets.
- **[docs/TESTING.md](docs/TESTING.md)** — Emulator verification summary, unlicensed disc &amp; PAL/NTSC notes, and the physical PlayStation 1 tester checklist.
- **[docs/BENCHMARKS.md](docs/BENCHMARKS.md)** — Offline human-authored benchmarks (BLiMP, SVAMP, 150-item math tool suite), model-assisted internal evaluations, PS1 runtime timings, and honest 1.4M limits.
- **[docs/SIO1_LIVE_TOOLS_GUIDE.md](docs/SIO1_LIVE_TOOLS_GUIDE.md)** — Optional keyless live lookup protocol for PCSX-Redux, EmulatorJS, and untested Fat PS1 `SIO1` spec.
- **[CONTRIBUTING.md](CONTRIBUTING.md)** — How to submit physical hardware test reports, bug reports, or PS1 C optimizations.

---

## How It Was Built &amp; Credits

PSXGPT was built with **[PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK)** (MPL-2.0) and local consumer-GPU distillation using **Qwen2.5-7B-Instruct** (Apache-2.0 via [llama.cpp](https://github.com/ggml-org/llama.cpp)), with coding and benchmark-design assistance from Gemini Neon; design, hardware constraints, integration, and iterative testing were driven by the project author.

Full per-component provenance, licenses, and upstream dataset links are documented in **[CREDITS.md](CREDITS.md)** and **[LICENSE](LICENSE)**:
- **MIT-licensed in this repo:** PS1 C runtime (`src/`, `include/`, `CMakeLists.txt`), browser demo (`web/`), desktop `SIO1` bridge (`tools/`), and documentation.
- **Non-commercial release ZIP only:** Prebuilt neural weights and compiled third-party offline assets (Simple/English Wikipedia, OpenMoji, Twemoji, Game-Icons.net, Google Quick, Draw!, TheSession.org, Nottingham Music Database, and *"the void"* BGM by `#wavemaker/centolos`). Raw third-party training datasets are not redistributed.
