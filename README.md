<p align="center">
  <img src="web/psxgpt-logo.png" alt="PSXGPT" width="240" />
</p>

<p align="center">
  <img src="docs/screenshots/start_screen.png" alt="PSXGPT 3.6 Start Screen on PlayStation 1" width="480" />
</p>

**PSXGPT 3.6** is an offline AI running natively on original **1994 PlayStation 1** hardware. There is no internet connection, no cloud backend, and no PC doing the thinking behind the scenes. Everything runs directly on the console's 33.8 MHz CPU, 2 MB of RAM, CD-ROM drive, and Memory Card.

It chats with you, draws original pictures from scratch, dreams up abstract art, composes original music live on the PS1 sound chip, and names what it creates. It also carries 2.38 million offline Wikipedia summaries, exact arithmetic and a 30,000+ shape drawing library + 21,000+ melodies on disc to supplement it's own creations.

> **Honest disclaimer:** PSXGPT is a tiny offline AI squeezed into 2 MB of 1994 PlayStation RAM. It has plenty of charm and can surprise you, but it also makes mistakes and will confidently get things wrong. Treat it like a quirky retro companion, not a modern cloud model.

*Non-commercial homebrew release: PSXGPT 3.6 is a free hobbyist project. It is not affiliated with or endorsed by Sony Interactive Entertainment.*

---

## Download & Play

Grab the ready-to-play disc image from the **[Releases](https://github.com/RetroF1M/PSXGPT/releases)** page (`PSXGPT-v3.6-PS1.zip`).

1. Extract `PSXGPT_3.6.bin` and `PSXGPT_3.6.cue`.
2. Boot `PSXGPT_3.6.cue` on your chosen PS1 emulator.
3. Or play directly in your browser with the **[1-Click Browser Demo](https://retrof1m.github.io/PSXGPT/)** ([local instructions](web/README.md)) powered by EmulatorJS — it downloads the ~187 MB disc once into your browser cache (or lets you drop in your own copy), plays full PS1 SPU audio, lets you type with your PC keyboard, and previews/exports Memory Card art (`.png`) and music (`.mp3`).

*Note on real hardware: PSXGPT 3.6 is built and verified against strict retail PS1 hardware limits (2 MB RAM, 1 MB VRAM, 512 KB SPU RAM), and is still due to be tested on a physical PlayStation 1 console.*

---

## What It Can Do

<p align="center">
  <img src="docs/screenshots/chat_conversation.png" alt="Live PSXGPT 3.6 conversation on PlayStation 1" width="320" />
  <img src="docs/screenshots/neural_draw_robot_ps1.png" alt="Live PS1 GPU freehand space robot drawn by PSXGPT" width="320" />
</p>

### Original AI Art (Plus a 30K Library)
- **AI Freehand (`neural draw a robot in space`, `draw a cat yourself`, `neural draw the eiffel tower at sunset`):** Instead of placing a vector from a library, the AI tries to draw the object itself directly onto the PlayStation screen from what it knows (300 trained colored pixel-art objects plus open-ended guesses), with zero art files involved.
- **Dream Art (`dream`, `dream art`, `abstract art`):** When PSXGPT dreams, it takes full control of the PlayStation GPU across 10 procedural styles (from synthwave horizon grids and moonlit skylines to cosmic orbits and glowing spirals), paints whatever it feels like, and invents its own title for it.
- **Art Library (`draw a dragon at sunset`, `draw a cozy cottage on a sunny day`):** Matches your prompt against 30,000+ shapes on disc and picks the colors and backdrop. If you ask for something that isn't in the library, it falls back to AI Freehand and has a go at drawing it itself.

<details>
<summary><b>More AI Freehand examples (drawn from scratch, zero CD art files)</b></summary>
<p align="center">
  <img src="docs/screenshots/neural_draw_gallery.png" alt="PSXGPT 3.6 300-Object AI Freehand Gallery" width="760" />
</p>
</details>

### Live AI Music (Plus 21K Melodies & Jukebox)
- **AI Music Composer (`compose spooky music`, `compose retro music`, `jam a sci-fi synth loop`):** Writes brand-new notes and rhythms live on its own, plays them straight through the PS1 SPU sound chip, and comes up with a title for the track.
- **Music Library (`play boss battle music`, `play a chill lofi beat`):** Picks from 21,000+ melodies on disc to fit the mood, plays them on the PS1 sound chip, and invents a unique song title for each one.

### Sony Memory Card Support
Inside a single **8 KiB Memory Card block** (`Slot 1` or `Slot 2`), PSXGPT saves:
- Your name (`my name is alex`)
- Up to **6 Saved Art pieces** (press `△` in Art View)
- Up to **6 Saved Music Jukebox tunes** (replay anytime from the Jukebox menu)
- Recent chat log and audio/display preferences

<p align="center">
  <img src="docs/screenshots/music_jukebox.png" alt="Saved Music Jukebox on PlayStation 1" width="320" />
  <img src="docs/screenshots/prompt_library.png" alt="Prompt Library on PlayStation 1" width="320" />
</p>

<p align="center">
  <img src="docs/screenshots/about_art_modes.png" alt="How Art Works guide on PlayStation 1" width="320" />
  <img src="docs/screenshots/about_sound_mc.png" alt="Sound, Wiki and Memory Card guide on PlayStation 1" width="320" />
</p>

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
| **2.38M Offline Wiki** | `who is stephen hawking?` · `what is formula 1?` · `what is the capital of japan?` |
| **Exact Math** | `what is 24 times 17?` · `what is 144 divided by 12?` |
| **Memory Card Name** | `my name is alex` · `what is my name?` |

---

## How It Was Built

PSXGPT 3.6 was built with PSn00bSDK, local model distillation and quantization, with help from Gemini Neon. This repository holds the disc releases, documentation, screenshots, and the browser demo (`web/`).

## What's Next

PSXGPT 3.6 uses around 385 MiB of the 640 MiB PlayStation CD, leaving roughly 250 MiB of disc space still open. Future work toward v4 is looking at adding more specialist brains to take advantage of that extra space, pushing total and active parameter budgets further within the 2 MB RAM ceiling, and squeezing more speed and quality out of the GTE and PS1 runtime.

---

## Credits & Licenses

Full license links and provenance are listed in **[CREDITS.md](CREDITS.md)**.

- **SDK & Tools:** [PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK) (MPL-2.0), [MKPSXISO](https://github.com/Lameguy64/mkpsxiso), [llama.cpp](https://github.com/ggml-org/llama.cpp) (MIT), [EmulatorJS](https://github.com/EmulatorJS/EmulatorJS).
- **Distillation Teacher:** **Qwen2.5-7B-Instruct** (Alibaba Cloud, Apache-2.0).
- **Background Music:** *"the void"* by `#wavemaker/centolos` ([ModArchive #132004](https://modarchive.org/index.php?request=view_by_moduleid&query=132004)).
- **Offline Wiki (2.38M):** English Wikipedia & Simple English Wikipedia contributors (CC BY-SA 4.0).
- **Vector Library (30K):** OpenMoji (CC BY-SA 4.0), Twemoji (CC BY 4.0), Game-Icons.net (CC BY 3.0), Google Quick, Draw! (CC BY 4.0).
- **Music Library (21K):** TheSession.org (ODbL 1.0), Nottingham Music Database.
- **Dialogue Datasets:** SODA (CC BY 4.0), WildChat-1M (ODC-BY), SmolTalk (Apache-2.0), OpenAssistant OASST2 (Apache-2.0), TinyStories (CDLA-Sharing-1.0), EmpatheticDialogues (CC BY-NC 4.0), DailyDialog (CC BY-NC-SA 4.0).

The browser demo in `web/` is MIT-licensed (see [LICENSE](LICENSE)). Because some chat training datasets are Non-Commercial, the PSXGPT 3.6 release ISO is strictly for free, non-commercial use.

---

## Technical Architecture

All builds are verified against stock retail PS1 hardware limits (`-2mb -1mbvram`, no expansion RAM).

| Spec | PSXGPT 3.6 |
|---|---|
| Target Hardware | MIPS R3000A @ 33.8688 MHz + GTE, 2 MiB Main RAM, 1 MiB VRAM, 512 KiB SPU RAM |
| Model Topology | 4-Brain Disc-Swapped MoE (7-layer, 128-wide Transformers sharing one embedding table + 25 KiB int8 MLP router) |
| Parameters | 1,394,560 active (~1.4M) / ~4.0M total on disc |
| Quantization & Vocab | ALL-int8 per-row (`PSXQ v2`, Q0.16 scales), 4,096-token BPE |
| Free Retail Stack | 48.51 KiB (`_end = 0x801F3DE8`, ceiling `0x801F3F00`) |
| Inference Throughput | 2.2 to 2.4 tok/s on retail PS1 clock |
| Expert Swap Latency | ~0.62s warm L2 cache hit (37 VBlanks) / ~4.15s cold 2x CD stream (249 VBlanks) |
| Disc Footprint | 385.63 MiB (12 ISO files) |

### Brains
- **`E00_GENERAL`**: Conversational chat, 2.38M Factbook lookups, exact arithmetic tool, and Memory Card name recall.
- **`E01_ARTIST`**: 30,189-object `OBJECTS.BIN` scene selection and 10-style Dream Art titling.
- **`E02_COMPOSER`**: Live SPU note composition, synth jams, and original mood-grounded song title generation for 21,679 `MELODIES.BIN` tunes.
- **`E03_NEURALDRW`**: Token-by-token PS1 GPU primitive generation (`DRAW2`) trained across 300 colored pixel-art objects, used for explicit freehand requests and automatic fallback when `OBJECTS.BIN` has no match.

### Runtime Implementation Notes
- **GTE Matmul & Scratchpad SRAM:** Uses the PS1 Geometry Transformation Engine (`MVMVA`) for int8 matrix-vector products alongside sparse-ReLU FFN accumulation inside the CPU's 1 KiB Scratchpad SRAM (`0x1F800000`).
- **1 MiB VRAM + SPU L2 Cache:** Relocates UI font and logo assets to `x = 320..383`, dedicating 640 KiB of off-screen VRAM (`x = 384..1023`) and 384 KiB of SPU RAM (`0x20000..0x7FFFF`) to cache an inactive 855 KiB brain via DMA with CRC32 verification.
- **SPU Audio Isolation:** Keeps SFX/synth waveforms (`0x01010..0x01AFF`) and the 4-channel MOD ADPCM bank (`0x01B00..0x0B180`, 37.62 KiB) strictly below `0x20000` with hardware reverb disabled so the SPU L2 cache is never overwritten.
- **Streaming CD Indexes:** `FACTBK.IDX`/`FACTBK.BIN` (2,383,303 entries), `OBJECTS.BIN` (30,189 objects), and `MELODIES.BIN` (21,679 motifs) use open-addressed FNV-1a hash tables streamed one 2 KiB CD sector at a time.
- **1-Block Memory Card Layout:** Packs the Shift-JIS save icon header, profile name, 6 saved artworks (34 GPU DrawOps each), 6 Jukebox tunes, preferences, and a 1,280-byte rolling ASCII chat tail into one 8,192-byte Memory Card block with CRC32 checks.
