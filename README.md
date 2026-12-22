<p align="center">
  <img src="web/psxgpt-logo.png" alt="PSXGPT" width="240" />
</p>

<p align="center">
  <img src="docs/screenshots/start_screen.png" alt="PSXGPT Start Screen on PlayStation 1" width="480" />
</p>

**PSXGPT 4.1** is an offline-first multimodal tiny LLM running natively on original **1994 PlayStation 1** hardware, with opt-in live retro speech synthesis and experimental online lookup tools. Everything neural — plus all speech synthesis — runs directly on the console's 33.8 MHz CPU, 2 MB of RAM, SPU sound chip, CD-ROM drive, and Memory Card — no cloud LLM and no PC doing the thinking behind the scenes.

It chats casually, speaks its replies aloud with 7 live retro formant voices, tries to draw pictures from scratch, generates abstract art, composes short melodies on the PS1 sound chip, and handles basic algebra, percentages, and science questions. To help out the tiny 1.4M models, the disc also carries 2.38 million offline Wikipedia summaries, 547 offline science guides, a 30,000+ shape drawing library, and 21,000+ melodies. An optional **Experimental Online Tools** mode (OFF by default) can also pull live weather, world clock, sports standings, currency, recipes, and live Wikipedia — web tools work over the PS1 serial port, or EmulatorJS — running 100% on the PS1 with no cloud LLM.

> **Honest disclaimer:** PSXGPT is a tiny 1.4M-parameter offline LLM squeezed into 2 MB of 1994 PlayStation RAM. It frequently makes mistakes, loses context on tricky follow-ups, and will confidently give wrong answers. Treat it as a quirky retro LLM experiment, not a dependable assistant.

*Non-commercial homebrew release: PSXGPT is a free hobbyist project. It is not affiliated with or endorsed by Sony Interactive Entertainment.*

---

## Download & Play

1. **Play directly in your browser** with the **[1-Click Browser Demo](https://retrof1m.github.io/PSXGPT/)** ([local instructions](web/README.md)) powered by EmulatorJS — it downloads the ~189 MB disc once into your browser cache (or lets you drop in your own copy), plays full PS1 SPU audio (including all 7 live retro speech voices), lets you type or talk into your microphone (even in fullscreen) with reconfigurable keyboard bindings, previews/exports Memory Card art (`.png`) and music (`.mp3`), and supports the opt-in Live Tools toggle straight from PSXGPT's Settings menu.
2. **Download the disc image** from the **[Releases](https://github.com/RetroF1M/PSXGPT/releases)** page to run in offline PS1 emulators or burn to a CD-R:
   - Extract the `.bin` and `.cue` files from the release ZIP.
   - Boot the `.cue` file in your chosen PS1 emulator, or burn the `.bin`/`.cue` to a CD-R for a modded / FreePSXBoot PlayStation 1.

*Note on real hardware: PSXGPT is built and verified against strict retail PS1 hardware limits (2 MB RAM, 1 MB VRAM, 512 KB SPU RAM), and is still due to be tested on a physical PlayStation 1 console. Because this is an unlicensed homebrew disc (no Sony license sector), it boots directly via **FreePSXBoot / Unirom**, **Tonyhax International**, or ODE menus (xStation/PSIO), while classic modchip-only consoles (and strict stock-BIOS emulators like Mednafen) require booting through Unirom/Tonyhax or patching the disc locally with your own region's license file.*

---

## What It Can Do

<p align="center">
  <img src="docs/screenshots/chat_open_convo.png" alt="Natural open conversation on PlayStation 1" width="320" />
  <img src="docs/screenshots/chat_conversation.png" alt="Math, Science and AI Composer tools on PlayStation 1" width="320" />
</p>

<p align="center">
  <img src="docs/screenshots/neural_draw_robot_ps1.png" alt="Live PS1 GPU freehand space robot drawn by PSXGPT" width="320" />
  <img src="docs/screenshots/dream_art_ps1.png" alt="Live PS1 GPU Dream Art painted and titled by PSXGPT" width="320" />
</p>

<details open>
<summary><b>Original AI Art (AI Freehand, Dream Art &amp; 30K Shape Library)</b></summary>

- **AI Freehand (`neural draw a robot in space`, `draw a cat yourself`, `neural draw the eiffel tower at sunset`):** Instead of placing a vector from a library, the AI tries to draw the object itself directly onto the PlayStation screen from what it knows (300 trained colored pixel-art objects plus open-ended guesses), with zero art files involved.
- **Dream Art (`dream`, `dream art`, `abstract art`):** When PSXGPT dreams, it takes full control of the PlayStation GPU across 10 procedural styles (from synthwave horizon grids and moonlit skylines to cosmic orbits and glowing spirals), paints whatever it feels like, and invents its own title for it.
- **Art Library (`draw a dragon at sunset`, `draw a cozy cottage on a sunny day`):** Matches your prompt against 30,000+ shapes on disc and picks the colors and backdrop. If you ask for something that isn't in the library, it falls back to AI Freehand and has a go at drawing it itself.

<p align="center">
  <img src="docs/screenshots/neural_draw_gallery.png" alt="PSXGPT 300-Object AI Freehand Gallery" width="760" />
</p>

</details>

<details>
<summary><b>Live AI Music Composer &amp; 21K Melodies</b></summary>

- **AI Music Composer (`[AI COMPOSE]` — `compose spooky music`, `jam a sci-fi synth loop`):** Writes brand-new notes and rhythms live on its own, plays them straight through the PS1 SPU sound chip, and comes up with a title for the track.
- **Music Library (`[MUSIC LIB]` — `play boss battle music`, `play a chill lofi beat`):** Picks from 21,000+ melodies on disc to fit the mood, plays them on the PS1 sound chip, and invents a song title.

</details>

<details>
<summary><b>Math, Science, 2.38M Offline Wiki &amp; Experimental Online Tools</b></summary>

- **Math & Science Brains (`E04_MATH` / `E05_SCIENCE`):** Brains trained on answering math and science questions — backed by an on-PS1 C solver for algebra/percentages/PEMDAS (`solve 3x + 7 = 22`, `what is 15% of 240?`) and 547 offline science guides on CD (`why is ocean water salty?`).
- **2.38M Offline Wikipedia (`FACTBK.BIN`):** Streams 2.38 million offline Wikipedia lead summaries one CD sector at a time (`who is stephen hawking?`, `what is formula 1?`).
- **Experimental Online Tools (Opt-In, OFF by default):** Enable **`SELECT` -> `Settings` -> `Online Search: ON`** to try live factual lookups (weather, world clock, sports scores/standings, news, currency, dictionary, recipes, TV/books, and live Wikipedia) via free keyless public APIs — web tools work over the PS1 serial port, or EmulatorJS — running 100% on the PS1 with no cloud LLM, so open-ended Google-style questions may miss and fall back to the offline PS1 brains. Works in EmulatorJS out of the box and in PCSX-Redux (`SIO1 Server` Raw mode + `tools/psxgpt_sio1_bridge.py`).
- **Untested Real-Hardware Serial Link Spec:** The `SIO1` UART protocol spec is documented in [docs/SIO1_LIVE_TOOLS_GUIDE.md](docs/SIO1_LIVE_TOOLS_GUIDE.md). **It has only been tested in emulators so far and has NOT been tested on a physical PlayStation 1 or microcontroller** — experienced PS1 hardware tinkerers who want to experiment (at their own risk) and share findings are welcome!

<p align="center">
  <img src="docs/screenshots/v40_live_tools.png" alt="Opt-in Live Tools weather lookup on PlayStation 1" width="320" />
  <img src="docs/screenshots/brains_menu.png" alt="6-Brain MoE selector on PlayStation 1" width="320" />
</p>

</details>

<details>
<summary><b>Live On-PS1 Retro Speech Synthesis (7 Voices &amp; Browser Mic Input)</b></summary>

- **Opt-In Voices (OFF by default):** Enable inside **`SELECT` -> `Settings` -> `AI Voice`** to choose from **7 retro voices** saved automatically to your Memory Card: `Paul (DECtalk)`, `Betty (Female)`, `SAM (1982)`, `Deep (Robot)` (bass + 66 ms room slapback on Voice 11), `Chip (Droid)`, `HAL (Calm)`, and `Cyborg (Synth)` (36 Hz metallic ring-mod + detuned dual-voice chorus on Voice 11).
- **How It Works on a 1994 PS1:** There are **zero pre-recorded voice files on the disc**. PSXGPT runs a clean-room 32-bit fixed-point English text-to-phoneme engine (231 contextual NRL-inspired rules + 122 irregular words + smart number/year reading) and a coarticulating 3-formant Klatt cascade + parallel fricative synthesizer directly on the 33.8 MHz PS1 CPU at 11,025 Hz, encodes it on the fly to Sony 4-bit ADPCM, and streams it via DMA into `83.5 KiB` of free SPU RAM (`0x0B200..0x1FFF0`, strictly below the `0x20000` L2 brain cache).
- **Smooth BGM Ducking, Tool-Call Speech & "Take a Breath" Continuation:** Background music smoothly ducks down while speaking and swells back afterward. Music tools wait to play their melody until the song title announcement finishes (with zero delay when Voice is OFF). If a long Wikipedia or Web answer exceeds the ~13.5 s SPU buffer, PSXGPT pauses cleanly at the end of a sentence (`~0.2 s` breath while BGM stays smoothly ducked), refills SPU RAM, and keeps reading until the end. Press **`O` (Circle)** anytime to stop speaking immediately.
- **Browser Microphone Input (EmulatorJS):** Click the mic button or press your configured hotkey (`F2` by default, reconfigurable in the **Controls** tab along with every gamepad button and the **End of sentence mic threshold**) to speak prompts straight into PS1 RAM — works in fullscreen too!

</details>

<details>
<summary><b>Sony Memory Card Support (Art Gallery, Music Jukebox &amp; Preferences)</b></summary>

Inside a single **8 KiB Memory Card block** (`Slot 1` or `Slot 2`), PSXGPT saves:
- Your name (`my name is X`)
- Up to **6 Saved Art pieces** (press `△` in Art View)
- Up to **6 Saved Music Jukebox tunes** (replay anytime from the Jukebox menu)
- Recent chat log, selected AI Voice preset, and audio/display preferences

<p align="center">
  <img src="docs/screenshots/music_jukebox.png" alt="Saved Music Jukebox on PlayStation 1" width="320" />
  <img src="docs/screenshots/prompt_library.png" alt="Prompt Library on PlayStation 1" width="320" />
</p>

<p align="center">
  <img src="docs/screenshots/about_art_modes.png" alt="How Art Works guide on PlayStation 1" width="320" />
  <img src="docs/screenshots/about_web_tools.png" alt="Web RAG and Credits guide on PlayStation 1" width="320" />
</p>

</details>

---

## Prompt Cheat Sheet

You can also open **`SELECT` -> `Prompt Library`** on the PS1 to browse working examples anytime.

| Feature | Verified prompts to try |
|---|---|
| **AI Freehand (zero CD art)** | `neural draw a robot in space` · `draw a cat yourself` · `draw a castle at sunset from scratch` |
| **Dream Art (AI paints & names it)** | `dream` · `dream art` · `abstract art` |
| **30K Art Library** | `draw a dragon at sunset` · `draw a cozy cottage on a sunny day` |
| **AI Music Composer (live notes)** | `compose spooky music` · `compose retro music` · `jam a sci-fi synth loop` |
| **21K Music Library** | `play boss battle music` · `play a chill lofi beat` · `play a cheerful melody` |
| **Math Brain (`E04_MATH`)** | `solve 3x + 7 = 22` · `what is 15% of 240?` · `what is 24 times 17?` |
| **Science Brain (`E05_SCIENCE`)** | `why is ocean water salty?` · `how does photosynthesis work?` |
| **2.38M Offline Wiki** | `who is stephen hawking?` · `what is formula 1?` · `what is the capital of japan?` |
| **Retro SPU Voices (opt-in)** | `SELECT` -> `Settings` -> `AI Voice` (`Paul`, `Betty`, `SAM`, `Deep`, `Chip`, `HAL`, `Cyborg`) · Press `O` to stop |
| **Memory Card Name** | `my name is X` · `what is my name?` |
| **Live Tools (opt-in)** | `web weather in tokyo` · `convert 100 usd to gbp` · `what time is it in seoul?` |

---

## How It Was Built

PSXGPT was built with PSn00bSDK, local model distillation and quantization, with help from Gemini Neon. This repository holds the disc releases, documentation, screenshots, the optional `SIO1` bridge (`tools/`), and the browser demo (`web/`). See the **[Releases](https://github.com/RetroF1M/PSXGPT/releases)** page for full version changelogs and release benchmark notes.

---

## Credits & Licenses

Full license links and provenance are listed in **[CREDITS.md](CREDITS.md)**.

- **SDK & Tools:** [PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK) (MPL-2.0), [MKPSXISO](https://github.com/Lameguy64/mkpsxiso), [llama.cpp](https://github.com/ggml-org/llama.cpp) (MIT), [EmulatorJS](https://github.com/EmulatorJS/EmulatorJS).
- **Distillation Teacher:** **Qwen2.5-7B-Instruct** (Alibaba Cloud, Apache-2.0) — also used locally to distill the 547 offline `SCIENCE.BIN` guides.
- **Background Music:** *"the void"* by `#wavemaker/centolos` ([ModArchive #132004](https://modarchive.org/index.php?request=view_by_moduleid&query=132004)).
- **Retro Speech Synthesis (Clean-Room Code):** Original 32-bit C implementation based on published formant synthesis math by **Dennis Klatt (1980)** (*JASA*) and contextual English letter-to-sound rules inspired by the **Naval Research Laboratory (Elovitz et al., 1976, public domain)**, paying tribute to classic 1984 DECtalk and 1982 SAM voices (no original code or samples used).
- **Offline Wiki (2.38M):** English Wikipedia & Simple English Wikipedia contributors (CC BY-SA 4.0).
- **Vector Library (30K):** OpenMoji (CC BY-SA 4.0), Twemoji (CC BY 4.0), Game-Icons.net (CC BY 3.0), Google Quick, Draw! (CC BY 4.0).
- **Music Library (21K):** TheSession.org (ODbL 1.0), Nottingham Music Database.
- **Dialogue Datasets:** SODA (CC BY 4.0), WildChat-1M (ODC-BY), SmolTalk (Apache-2.0), OpenAssistant OASST2 (Apache-2.0), TinyStories (CDLA-Sharing-1.0), EmpatheticDialogues (CC BY-NC 4.0), DailyDialog (CC BY-NC-SA 4.0).
- **Opt-In Live Tools (Zero Cloud LLM):** Open-Meteo, Wikipedia REST/MediaWiki, ESPN Public Scoreboard & Standings, Open Exchange Rate API, Free Dictionary API, TheMealDB, TVMaze, OpenLibrary, DuckDuckGo Instant Answer, Google News RSS.

The browser demo in `web/` is MIT-licensed (see [LICENSE](LICENSE)). Because some chat training datasets are Non-Commercial, the PSXGPT release ISO is strictly for free, non-commercial use.

---

## Technical Architecture

All builds are verified against stock retail PS1 hardware limits (`-2mb -1mbvram`, no expansion RAM).

| Spec | PSXGPT 4.1 |
|---|---|
| Target Hardware | MIPS R3000A @ 33.8688 MHz + GTE, 2 MiB Main RAM, 1 MiB VRAM, 512 KiB SPU RAM |
| Model Topology | 6-Brain Disc-Swapped MoE (7-layer, 128-wide Transformers sharing one embedding table + 25 KiB int8 MLP router) |
| Parameters & Neural Size | 1,394,560 active (~1.4M) / ~5.77M total across 6 brains + router (5.56 MiB of int8 weights on disc) |
| Quantization & Vocab | ALL-int8 per-row (`PSXQ v2`, Q0.16 scales), 4,096-token BPE |
| Live Speech Engine | Clean-room 32-bit Klatt cascade + NRL G2P -> 11,025 Hz Sony 4-bit ADPCM in `83.5 KiB` SPU RAM (`0x0B200..0x1FFF0`), 7 voices + auto-breath |
| Free Retail Stack | 48.29 KiB (`_end = 0x801F3ED8`, ceiling `0x801F3F00`) |
| Inference Throughput | 2.5 to 2.6 tok/s on retail PS1 clock |
| Expert Swap Latency | ~0.62s warm L2 cache hit (37 VBlanks) / ~4.15s cold 2x CD stream (249 VBlanks) |
| Disc Footprint | 387.79 MiB (`406,623,168` B, 13 ISO files, ~252 MiB free on CD) |

### Brains
- **`E00_GENERAL`**: Conversational chat, 2.38M Factbook lookups, quick arithmetic, and Memory Card name recall.
- **`E01_ARTIST`**: 30,189-object `OBJECTS.BIN` scene selection and 10-style Dream Art titling.
- **`E02_COMPOSER`**: Live SPU note composition, synth jams, and original mood-grounded song title generation for 21,679 `MELODIES.BIN` tunes.
- **`E03_NEURALDRW`**: Token-by-token PS1 GPU primitive generation (`DRAW2`) trained across 300 colored pixel-art objects, used for explicit freehand requests and automatic fallback when `OBJECTS.BIN` has no match.
- **`E04_MATH`**: Step-by-step linear algebra (`SOLVE`), percentages, PEMDAS, and word-problem translation backed by an exact C math engine.
- **`E05_SCIENCE`**: Everyday science and tech question routing backed by 547 offline `SCIENCE.BIN` guides on disc.

### Runtime Implementation Notes
- **GTE Matmul & Scratchpad SRAM:** Uses the PS1 Geometry Transformation Engine (`MVMVA`) with 3-token pipelined matmuls and fused requantization/ReLU inside the CPU's 1 KiB Scratchpad SRAM (`0x1F800000`).
- **1 MiB VRAM + SPU L2 Cache:** Relocates UI font and logo assets to `x = 320..383`, dedicating 640 KiB of off-screen VRAM (`x = 384..1023`) and 384 KiB of SPU RAM (`0x20000..0x7FFFF`) to cache an inactive 855 KiB brain via DMA with nibble-table CRC32 verification.
- **SPU Audio & Speech Isolation:** Keeps SFX/synth waveforms (`0x01010..0x01AFF`), the 4-channel MOD ADPCM bank (`0x01B00..0x0B180`, 37.62 KiB), and the live Klatt/SAM ADPCM speech buffer (`0x0B200..0x1FFF0`, 83.5 KiB) strictly below `0x20000` with hardware reverb disabled so the 384 KiB SPU L2 cache is never overwritten.
- **Web Tools Bridge:** Web tools work over the PS1 serial port, or EmulatorJS — running 100% on the PS1 (`115,200 bps` `SIO1` UART at `0x1F801050`, or 624-byte `PNET` Main RAM mailbox at `0x04C768`), staying completely disabled until toggled on in Settings.
- **Streaming CD Indexes:** `FACTBK.IDX`/`FACTBK.BIN` (2,383,303 entries), `SCIENCE.BIN` (547 guides), `OBJECTS.BIN` (30,189 objects), and `MELODIES.BIN` (21,679 motifs) stream one 2 KiB CD sector at a time.
- **1-Block Memory Card Layout:** Packs the Shift-JIS save icon header, profile name, 6 saved artworks (34 GPU DrawOps each), 6 Jukebox tunes, preferences, and a 1,280-byte rolling ASCII chat tail into one 8,192-byte Memory Card block with CRC32 checks.
