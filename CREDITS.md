# Credits, Datasets & Licenses

PSXGPT stands on the shoulders of open-source PlayStation homebrew tools, public datasets, creative-commons artists, and demoscene musicians. Every external source used in PSXGPT is credited below.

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

## 2.38M Offline Encyclopedia & 547 Science Guides (`FACTBK.BIN` / `SCIENCE.BIN`)

- **English Wikipedia** & **Simple English Wikipedia** (early December 2026 dumps; 2,383,303 searchable entries & redirects distilled to crisp lead summaries).
  - License: [Creative Commons Attribution-ShareAlike 4.0 (CC BY-SA 4.0)](https://creativecommons.org/licenses/by-sa/4.0/)
  - Attribution: Wikipedia contributors · <https://www.wikipedia.org/>
- **547 Offline Science Guides (`SCIENCE.BIN`):** Everyday physics, biology, space, earth science, and tech explanations distilled locally via **Qwen2.5-7B-Instruct** (Apache-2.0) and streamed one CD sector at a time for `E05_SCIENCE`.

---

## Experimental `SIO1` Live Tools (Opt-In, Zero Cloud LLM)

Online Search is OFF by default. When enabled, the optional desktop/ESP32 bridge (`tools/psxgpt_sio1_bridge.py`) and EmulatorJS RAM mailbox bridge (`web/psxgpt-net-bridge.js`) only query free, keyless public factual APIs — no cloud LLMs:

- **Open-Meteo** (live weather forecasts & worldwide timezone geocoding) — <https://open-meteo.com/>
- **Wikipedia REST & MediaWiki API** (live encyclopedia summaries, infoboxes & passage extracts, CC BY-SA 4.0) — <https://www.wikipedia.org/>
- **ESPN Public Scoreboard & Standings API** (live scores and league/F1 standings) — <https://www.espn.com/>
- **Open Exchange Rate API** (live currency conversion across 160+ ISO currencies) — <https://www.exchangerate-api.com/>
- **Free Dictionary API** (English word definitions) — <https://dictionaryapi.dev/>
- **TheMealDB** (recipes, ingredients & multi-page steps) — <https://www.themealdb.com/>
- **TVMaze** (TV show metadata & summaries, CC BY-SA) — <https://www.tvmaze.com/>
- **OpenLibrary** (books & authors) — <https://openlibrary.org/>
- **DuckDuckGo Instant Answer API** (quick structured infobox lookups) — <https://duckduckgo.com/>
- **Google News RSS** (desktop `SIO1` bridge headlines) — <https://news.google.com/>

---

## Dialogue, Math & Science Training Data

PSXGPT's 6-brain MoE models (including synthetic `E04_MATH` algebra/PEMDAS/%/word problems and `E05_SCIENCE` routing data) were trained locally on a single consumer GPU using the following open-source teacher model and public datasets:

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
