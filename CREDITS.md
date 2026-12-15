# Credits, Datasets & Licenses

PSXGPT 3.6 stands on the shoulders of incredible open-source PlayStation homebrew tools, public datasets, creative-commons artists, and demoscene musicians. Every external source used in PSXGPT 3.6 is credited below.

---

## PlayStation 1 SDK & Homebrew Toolchain

- **PSn00bSDK** by Lameguy64, spicyjpeg, and contributors — Open-source Sony PlayStation 1 SDK used to build the PSXGPT runtime, GPU renderer, CD-ROM streamer, SPU audio engine, and Memory Card driver.
  - License: [Mozilla Public License 2.0 (MPL-2.0)](https://mozilla.org/MPL/2.0/)
  - Project: <https://github.com/Lameguy64/PSn00bSDK>
- **MKPSXISO** — PlayStation 1 ISO-9660 disc image builder.
  - License: GPL-2.0 (build-time packaging tool)
  - Project: <https://github.com/Lameguy64/mkpsxiso>
- **EmulatorJS** — Browser-based PlayStation emulation wrapper powering the optional web demo in `web/`.
  - License: GPL-3.0 (loaded via official EmulatorJS CDN in `web/index.html`)
  - Project: <https://github.com/EmulatorJS/EmulatorJS>
- **lamejs** — Pure-JavaScript MP3 encoder lazy-loaded on demand via jsDelivr CDN when exporting saved Memory Card tunes to `.mp3` in `web/`.
  - License: LGPL-3.0
  - Project: <https://github.com/zhuker/lamejs>

---

## Music & Audio

- **Ambient Background Music (`the_void.mod` → `BGM.BIN`)**
  - **Title:** *the void*
  - **Artist:** `#wavemaker/centolos` (`wmk/ctl '99`)
  - **Source:** [The Mod Archive — Module #132004](https://modarchive.org/index.php?request=view_by_moduleid&query=132004)
  - **Notes:** 4-channel Amiga ProTracker `.MOD` converted to PS1 4-bit SPU ADPCM and played live across 4 dedicated SPU hardware voices at 50 Hz. Used with attribution for free, non-commercial homebrew.
- **21,679-Melody CD Music Library (`MELODIES.BIN`)**
  - **TheSession.org Open Data** — Traditional folk, jig, reel, waltz, march, hornpipe, and air melodies.
    - License: [Open Database License (ODbL 1.0)](https://opendatacommons.org/licenses/odbl/1-0/)
    - Source: <https://thesession.org/> / <https://github.com/adactio/TheSession-data>
  - **Nottingham Music Database** (Eric Foxley / University of Nottingham, ABC conversion by James Allwright & contributors) — Traditional British and American public-domain folk melodies.
    - License: Public-domain traditional melodies / open academic compilation.

---

## 30,189-Shape Vector Art Library (`OBJECTS.BIN`)

Compiled from four open vector/illustration collections plus 300+ of our own custom parametric shapes:

- **OpenMoji** (~4,495 multi-color illustrations) — [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/) · <https://openmoji.org/>
- **Twemoji** (~4,009 multi-color illustrations) — [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) · <https://github.com/jdecked/twemoji>
- **Game-Icons.net** (~4,239 fantasy, sci-fi, vehicle, creature, and item icons) — [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/) · <https://game-icons.net/>
- **Google Quick, Draw!** (~17,250 human-drawn vector stroke sketches across 345 categories) — [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) · <https://quickdraw.withgoogle.com/data>

*(Because OpenMoji is CC BY-SA 4.0, the compiled derivative vector library follows CC BY-SA 4.0 terms.)*

---

## 2.38M Offline Encyclopedia (`FACTBK.BIN` / `FACTBK.IDX`)

- **English Wikipedia** & **Simple English Wikipedia** (early December 2026 dumps; 2,383,303 searchable entries & redirects distilled to crisp lead summaries).
  - License: [Creative Commons Attribution-ShareAlike 4.0 (CC BY-SA 4.0)](https://creativecommons.org/licenses/by-sa/4.0/)
  - Attribution: Wikipedia contributors · <https://www.wikipedia.org/>

---

## Dialogue Datasets & Teacher Distillation Model

PSXGPT's tiny 4-brain models were trained locally on a single consumer GPU using the following open-source teacher model and public datasets:

- **Teacher Model (Distillation):** **Qwen2.5-7B-Instruct** (Alibaba Cloud), run locally via **[llama.cpp](https://github.com/ggml-org/llama.cpp)** (MIT).
  - License: [Apache-2.0](https://www.apache.org/licenses/LICENSE-2.0) · <https://huggingface.co/Qwen/Qwen2.5-7B-Instruct>
- **SODA** (`allenai/soda`) — [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **WildChat-1M** (`allenai/WildChat-1M`, filtered English short prompts) — [ODC-BY](https://opendatacommons.org/licenses/by/1-0/)
- **SmolTalk Everyday** (`HuggingFaceTB/smoltalk`) — [Apache-2.0](https://www.apache.org/licenses/LICENSE-2.0)
- **OpenAssistant OASST2** (`OpenAssistant/oasst2`) — [Apache-2.0](https://www.apache.org/licenses/LICENSE-2.0)
- **TinyStories** (`roneneldan/TinyStories`) — [CDLA-Sharing-1.0](https://cdla.dev/sharing-1-0/)
- **EmpatheticDialogues** (`facebook/empathetic_dialogues`) — [CC BY-NC 4.0](https://creativecommons.org/licenses/by-nc/4.0/) *(Non-Commercial)*
- **DailyDialog** — [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/) *(Non-Commercial, ShareAlike)*

---

## Trademarks & Legal

- **PlayStation** and the PlayStation logo are registered trademarks of Sony Interactive Entertainment Inc. PSXGPT is an independent, non-commercial homebrew project and is not affiliated with or endorsed by Sony Interactive Entertainment.
