# PSXGPT — Internal Evaluation & Benchmark Notes

> **Methodology & Transparency Disclosure:**
> This document reports **both** (1) **standard human-authored, zero-LLM-judge benchmarks** (**BLiMP** — 67,000 human minimal pairs, and **SVAMP** — 300 human math word problems, plus a 150-item deterministic offline math tool suite, all run **100% offline** with Online Search disabled), and (2) **model-assisted internal regression evaluations** used to prevent regressions between releases (`v3.6 → v4.0 → v4.1`).
>
> For the internal regression evaluations in Section 4, benchmark design was assisted by Gemini, novel prompts were generated locally using **Qwen2.5-7B-Instruct** (via `llama.cpp`), and coherence/gibberish scores were judged locally by **Qwen2.5-7B-Instruct**, supplemented by creator playtesting and cycle-accurate emulator runs. Raw counts, denominators, and failure modes are reported honestly throughout.

---

## 1. Retail PlayStation 1 Runtime Performance (`v4.1`)

Measured on stock retail PS1 clock (`33.8688 MHz`, `2 MiB` Main RAM, `1 MiB` VRAM, `512 KiB` SPU RAM, 2× CD-ROM) in PCSX-Redux (`-2mb -1mbvram`, `SCPH1001.BIN`) and Mednafen 1.32.1 (`SCPH1001.BIN`):

| Metric | Measurement (`v4.1`) | How It Was Measured |
|---|---|---|
| **Decode Throughput (`E00_GENERAL`)** | **2.5 – 2.6 tok/s** (1.8 – 2.8 tok/s depending on context length) | BPE tokens generated per second during live reply generation (`g_vbl_count` @ 60 Hz, 3-token pipelined GTE `MVMVA`, `cluster_k = 4..8`) |
| **Warm Brain Swap (VRAM+SPU Software Cache)** | **~0.62 s** (`37` VBlanks) | DMA restore of `855 KiB` `.qexpert` from `640 KiB` VRAM + `384 KiB` SPU RAM with full IEEE CRC32 check (zero CD seek) |
| **Cold Brain Swap (2× CD-ROM Stream)** | **~4.15 s** (`249` VBlanks) | 128-sector burst read of `855 KiB` `.qexpert` from `EXPERTS.PAK` + CRC32 verification |
| **On-PS1 Speech Synthesis Latency** | **0.37 – 0.43 s** (Mednafen) | Time from `speech_say("Hello! PSXGPT ready.")` (`888` ADPCM blocks, ~2.25 s audio) to Hardware Voice 9 key-on via KSEG1 DMA4 |
| **Memory Card Save (Real Flash Timing)** | **7.21 s** (Mednafen) | Full 8 KiB block write + readback CRC32 verification under Mednafen cycle-accurate serial flash timing |
| **Retail Stack Headroom** | **48.41 KiB** (`_end = 0x801F3E58`) | `0x80200000 - 0x801F3E58 = 49,576 B` (`48.40 KiB` below `SP = 0x801FFFF0`; hard build floor `_end <= 0x801F3F00`) |

---

## 2. `R0_ROUTER` v3 Accuracy & Python/C Parity (`v4.0` / `v4.1`)

`R0_ROUTER` v3 is a `25,756 B` ALL-int8 6-class MLP (`0=GENERAL, 1=ARTIST, 2=COMPOSER, 3=NEURALDRW, 4=MATH, 5=SCIENCE`) combined with deterministic C intent guards (`src/router.c`):

| Metric | Score | Denominator / Notes |
|---|---|---|
| **Held-Out Dev Set Accuracy** | **98.61%** | Lowercased 6-class held-out dev split (`3,086` examples) |
| **Python ↔ PS1 C Bit-Exact Parity** | **100.00%** | `3,086 / 3,086` exact argmax match between PyTorch int8 export and `src/router.c` |
| **General Chat False-Positive Rate (`E00 FP`)** | **0.36%** | Fraction of general-chat prompts mistakenly routed to a specialist |
| **Multi-Turn Spurious Swap Rate (78-Turn A/B)** | **0.0%** | `0 / 18` multi-turn spurious swaps and `0 / 54` `E00` spurious swaps |

---

## 3. Standard Human-Authored Benchmarks (100% Offline, Zero LLM Judge)

To compare PSXGPT honestly against standard tiny-LLM benchmarks without any LLM judge or online lookup, we evaluated the exact shipped **`v4.1` int8 weights** (`SHARED.EMB` + `E00_GENERAL.qexpert`) and the exact **compiled PS1 C runtime** (`src/turn_engine.c`, `src/router.c`, `src/infer.c`, `src/tools.c`) with **Online Search OFF**.

### 3.1 BLiMP — Benchmark of Linguistic Minimal Pairs (`67,000` Human Pairs, Pure Neural `E00_GENERAL`)

[BLiMP](https://huggingface.co/datasets/nyu-mll/blimp) (Warstadt et al., 2020) tests grammatical knowledge across 67 human-authored minimal-pair paradigms (`1,000` pairs each = `67,000` pairs; random chance = `50.00%`). Each pair is scored purely by comparing sequence log-probabilities on the dequantized **shipped int8 `E00_GENERAL` weights** (`1.4M` params, `4,096` BPE vocab, zero tools, zero online search):

| Prompt Conditioning | Overall (`67,000` pairs) | Morphology (`18,000`) | Syntax (`26,000`) | Syntax/Semantics (`14,000`) | Semantics (`9,000`) |
|---|---:|---:|---:|---:|---:|
| **`<bos><assistant>`** *(matches chat training format)* | **`58.27%`** (`39,041 / 67,000`) | `58.34%` | `57.02%` | `62.37%` | `55.37%` |
| **`<bos>`** *(start-of-sequence token only)* | `57.46%` (`38,500 / 67,000`) | `58.37%` | `57.48%` | `61.40%` | `49.49%` |
| **Raw** *(unprefixed sentence)* | `54.31%` (`36,389 / 67,000`) | `54.97%` | `54.25%` | `60.69%` | `43.26%` |
| *Random chance baseline* | *`50.00%`* | *`50.00%`* | *`50.00%`* | *`50.00%`* | *`50.00%`* |

- **Strongest paradigms (`<bos><assistant>`):** `principle_A_case_1` (`99.9%`), `sentential_negation_npi_licensor_present` (`98.2%`), `principle_A_domain_1` (`93.4%`), `wh_vs_that_no_gap_long_distance` (`93.4%`), `wh_questions_subject_gap_long_distance` (`92.4%`).
- **Weakest paradigms (`<bos><assistant>`):** `wh_vs_that_with_gap_long_distance` (`10.3%`), `wh_vs_that_with_gap` (`16.8%`), `principle_A_reconstruction` (`20.5%`), `superlative_quantifiers_1` (`23.3%`).
- **Takeaway & Scale Context:** Every linguistic field scores above random chance when conditioned with the model's native `<bos><assistant>` tokens (`+8.27 pp` overall). In BabyLM / TinyStories tiny-LLM evaluations, ~`1M`-parameter fp32 research models typically land around `52% – 56%` on BLiMP, ~`3M` models around `57% – 63%`, and ~`5M` optimized models around `64% – 68%` (while 124M-parameter GPT-2 Small — ~89× larger — scores ~`80.1%`, and human agreement is ~`88.6%`). Scoring **`58.27%`** with an ALL-int8 `1.4M`-parameter brain that also allocates capacity to chat formatting and tool calling shows it punches slightly above its parameter weight.

### 3.2 SVAMP & Structured Offline Math Tool Calling (Exact Compiled PS1 C Runtime)

Run end-to-end through the compiled PS1 C runtime (`R0_ROUTER` v3 + `E04_MATH` + deterministic C `SOLVE`/`CALC` solver, greedy deterministic decode, **100% offline**):

| Benchmark | Exact Match | Math Tool Routed | Why / Notes |
|---|---:|---:|---|
| **Structured Math Tool Suite** (`150` deterministic items, `seed=20261222`) | **`100.0%`** (`150 / 150`) | `150 / 150` | `25/25` each across 2-digit Addition, Subtraction, Multiplication, Linear Algebra (`ax + b = c`), Percentages (`p% of N`), and Multi-op PEMDAS (`a + b * c`) |
| **[SVAMP](https://huggingface.co/datasets/ChilleD/SVAMP) Full Test** (Patel et al., 2021 — `300` human multi-sentence word problems) | **`0.67%`** (`2 / 300`) | `0 / 300` | Median prompt length is `153` chars (max `331`) vs. PS1's `94`-char input bar (`289 / 300` truncated before the question), and multi-sentence stories route to `E00_GENERAL` chat |
| **SVAMP Short Subset** (`<= 92` chars, fits PS1 input bar without truncation) | **`0.00%`** (`0 / 9`) | `0 / 9` | Even without truncation, multi-sentence narrative word problems (*"Adam has 10 apples. Jackie has 2 apples. How many more..."*) fall outside `R0_ROUTER` / `E04_MATH`'s short single-clause training distribution |

This contrast cleanly illustrates PSXGPT's real boundary: **structured offline math routed into PSXGPT's C solver is 100% exact (`150 / 150`)**, whereas **multi-sentence human narrative math word problems (`SVAMP`) remain well beyond a 1.4M-parameter PlayStation 1 model**.

---

## 4. Model-Assisted Internal Regression Evaluations (`v3.6` vs. `v4.0` / `v4.1`)

All comparisons below used the **exact compiled PS1 C inference engine** (`src/infer.c`, `src/bpe_v2.c`, `src/router.c`, `src/turn_engine.c`, `src/tools.c`, `src/factbook.c`) with identical prompt sets and live sampling settings, and zero overlap against training data (`FORBIDDEN.jsonl` checked).

### 4.1 `v4.0` vs. `v4.1` Bit-Exact Regression Check
Because `v4.1` added live speech synthesis and runtime optimizations without altering any model weights, we compiled the exact `v4.0` and `v4.1` C inference engines side-by-side and verified:
- **7-prompt mixed suite:** **`7 / 7` (100%)** bit-for-bit identical answers.
- **Multi-turn temperature seed sweep (8 seeds × 4 turns):** **`8 / 8` (100%)** bit-for-bit identical outputs.

### 4.2 `v3.6` (4-Brain) → `v4.0 / v4.1` (6-Brain) Unseen-Prompt A/B Results

| Evaluation Bucket | `v3.6` Baseline | `v4.0 / v4.1` | Notes / Denominator |
|---|---|---|---|
| **Unseen Algebra / % / PEMDAS / Word Math (`E04_MATH`)** | `0.0%` | **`100.0%` (`34 / 34`)** | Exact numerical match via `<tool> SOLVE` + C `calc_eval()` |
| **Unseen Everyday Science (`E05_SCIENCE` + `SCIENCE.BIN`)** | `100%` Qwen gib | **`100.0%` (`24 / 24`)** | Clean factual answers on routed science questions |
| **78-Turn Multi-Turn A/B — Multi-Turn Gibberish (Qwen Judge)** | `41.7%` | **`20.8%` (`-20.8 pp`)** | 78-turn exploratory suite across 9 conversation buckets |
| **78-Turn Multi-Turn A/B — Overall Gibberish (Qwen Judge)** | `47.4%` | **`32.0%` (`-15.4 pp`)** | Zero regressions across all 9 buckets |
| **Fresh Unseen Suite (`eval40`, 127 prompts × 3 seeds) — Lexical Failures** | `0.79%` | **`0.0%`** | Zero broken/corrupted ASCII token streams |
| **Fresh Unseen Suite — Bare-Pronoun Lookup Hijack (`"what is it?"`)** | `14.3% – 22.2%` | **`0.0%`** | Fixed via hard-negative SFT + C pronoun guard |
| **Fresh Unseen Suite — Spurious `"I'm PSXGPT"` Self-Intros** | `6.25%` | **`0.0%`** | Fixed in `E00_GENERAL` v4 |
| **Fresh Unseen Suite — Compact Symbolic Math (`"9+10="`)** | `75.0% – 83.3%` | **`100.0%`** | Fixed in `E00_GENERAL` v4 |
| **Existing Specialists (`E01` Art / `E02` Composer / `E03` Freehand)** | `100% / 96.7% / 100%` | **`100% / 96.7% / 100%`** | Zero regression |

### 4.3 Opt-In Online Bridge Safeguard & Blind-Spot Audit (Desktop Python & Browser JS)
- **Safeguard Eval (`web_bridge_eval.py`):** **`30 / 30` (`100.0%`)** — `22 / 22` real-world factual hits across keyless providers (including `"more"` pagination and `0` URLs/HTML noise) + `8 / 8` fictional/nonsense trap queries cleanly returning `ERR:SKIP`.
- **Unseen Phrasing Blind-Spot Audit:** **`45 / 46` (`97.8%`)** (`15 / 16` unseen topics on known patterns, `20 / 20` completely unseen phrasings, `10 / 10` traps → `ERR:SKIP`); compiled C open-chat guard checked `0 / 15` open-chat misfires.

---

## 5. Honest Limitations & Empirical 1.4M Capacity Ceiling

Our internal evaluations intentionally surfaced real failure modes rather than hiding them:
- **Open-ended free-form prose & complex multi-turn chat:** At `1.4M` active int8 parameters (`855 KiB`), open-ended creative requests (original jokes, stories, poems), coding/how-to explanations, and long multi-turn conversations still produce frequent hallucinations, SODA-style random names, or occasional BPE subword stumbles (`83.3%` gibberish on our open-world blind-spot bucket — identical between `v3.6` and `v4.0/v4.1`).
- **Science & Math phrasing edges:** In our 78-turn exploratory audit, 4 of 9 indirectly worded science questions fell back to `E00` instead of routing to `E05_SCIENCE` (all `5 / 5` that routed answered accurately), and complex 4-term nested PEMDAS expressions can drop trailing terms.
- **Why hybrid tools matter:** Every structured tool-backed capability (`FACTBK.BIN`, `E04_MATH`, `E05_SCIENCE`, `E01_ARTIST`, `E02_COMPOSER`, `E03_NEURALDRW`) achieves high reliability, whereas pure open-ended text generation reflects the realistic ceiling of a 1.4M-parameter int8 model in 2 MiB RAM.
