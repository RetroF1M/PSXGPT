# PSXGPT — Testing Status & Real-Hardware Verification Guide

PSXGPT is built and tested strictly against stock retail PlayStation 1 hardware limits (`2 MiB` Main RAM, `1 MiB` VRAM, `512 KiB` SPU RAM, 2× CD-ROM, 1-block `8 KiB` Memory Card). **Emulator testing is complete; physical PlayStation 1 console verification is the next milestone**, and community test reports are actively invited!

---

## 1. Three Levels of Verification (What Is Proven vs. Still Open)

| Verification Level | Current Status (`v4.1`) | What it proves | What it does NOT prove |
|---|---|---|---|
| **1. Emulator Runtime Verification** | **Verified** (Mednafen 1.32.1, PCSX-Redux `-2mb -1mbvram`, EmulatorJS) | Cold BIOS boot, all 6 brains, CD streaming, VRAM/SPU cache swaps, 48 kHz SPU BGM/music/7-voice speech WAV output, 8 KiB Memory Card flash write + cold-reboot reload, opt-in `SIO1` TCP & browser mailbox | Does not guarantee identical drive-seek timing or laser tolerances on every physical console revision |
| **2. Source Inspection & Reproducible Build** | **Verified** ([docs/BUILDING.md](BUILDING.md)) | Clean PSn00bSDK 0.24 build reproduces the exact shipped `PSXCHAT.EXE` bit-for-bit (`SHA-256: 3bcdbf0f...`, `_end = 0x801F3ED8`, `48.29 KiB` free stack, zero `-Wall -Wextra` warnings) | Does not replace physical console execution |
| **3. Physical PlayStation 1 Console** | **Pending community & creator hardware testing** | Real laser/CD-R or ODE reads, NTSC/PAL video output on real TVs/scalers, real Sony Memory Card flash timing, long-session stability | Single console pass does not cover every SCPH revision / modchip / ODE combination |

---

## 2. Emulator Verification Summary (`v4.1`)

| Environment | Config | Verified |
|---|---|---|
| **Mednafen 1.32.1** (cycle-accurate) | Stock `SCPH1001.BIN` BIOS, 2 MiB RAM, real 2× CD speed, real flash MC timing, local private test license sector | Cold `.cue` boot; all 6 brains (`E00..E05`); 2.38M Wiki & 547 Science; Art/Freehand/Dream/Music; VRAM+SPU cache swap stress with active SPU audio (0 CRC32 errors); 48 kHz stereo SPU WAV verified (`the void` MOD BGM + 4-ch music + live Klatt/SAM speech with `2/16` BGM ducking & zero-overlap music handoff); 7.21 s MC save + full cold-reboot persistence |
| **PCSX-Redux** | Retail `-2mb -1mbvram`, `SCPH1001.BIN` | All 5 automated Lua QA suites (`EXIT=0`): 6-brain runtime selftest (`2.5–2.6 tok/s`, warm swap `37` VBlanks / ~0.62 s), MOD BGM `< 0x20000`, Memory Card Jukebox, `E03_NEURALDRW`, and live `SIO1 Server` (`Raw`, port 6699) ↔ `tools/psxgpt_sio1_bridge.py` |
| **EmulatorJS (Browser Demo)** | `https://retrof1m.github.io/PSXGPT/` | Boot from cached ~189 MB ZIP, direct PC keyboard bar, Web Speech API mic (normal + fullscreen), ring-aware SPU WebAudio bridge (BGM + SFX + music + all 7 live voices matching Mednafen CRCs bit-for-bit), Memory Card `.png`/`.mp3` export, single-switch opt-in live lookups |

---

## 3. Physical Hardware Compatibility Notes (Important!)

- **Unlicensed Homebrew Disc (No Sony License Sector):**
  - The public release `.zip` disc intentionally omits Sony's copyrighted `licensea.dat` boot sector.
  - **Direct boot works on:** **FreePSXBoot / Unirom**, **Tonyhax International**, and ODE menus (**xStation**, **PSIO**).
  - **Classic modchip-only consoles & stock-BIOS Mednafen:** Require booting through Unirom/Tonyhax (or patching your own local copy with your region's license file via `mkpsxiso`).
- **PAL 50 Hz vs. NTSC 60 Hz:**
  - `ResetGraph(0)` reads `GPUSTAT` bit 20 from the console rather than hardcoding NTSC; `PutDispEnv` automatically keeps PAL 50 Hz mode and vertically centers `320×240` inside PAL's 256 visible lines (~8 px symmetric letterboxing top/bottom, zero UI clipping). Live physical PAL testing is still pending and especially welcome!
- **Experimental `SIO1` Serial Link (Separate Track):**
  - Tested in PCSX-Redux raw `SIO1` Server only — **NOT yet tested on a physical Fat PS1 or ESP32/UART adapter**. See safety warnings in [docs/SIO1_LIVE_TOOLS_GUIDE.md](SIO1_LIVE_TOOLS_GUIDE.md).

---

## 4. Physical PlayStation 1 Tester Checklist

If you burn the latest release `.bin` / `.cue` to a CD-R (recommended 4×–8× write speed on quality media) or load it on an xStation/PSIO, please open a **[Hardware Test Report](https://github.com/RetroF1M/PSXGPT/issues/new?template=hardware-test-report.md)** and record as many of these as you can:

| Area | What to test & note |
|---|---|
| **Setup** | Console model (`SCPH-xxxx`), region (`NTSC-U` / `NTSC-J` / `PAL`), boot method (FreePSXBoot / Unirom / Tonyhax / xStation / PSIO / modchip), CD-R brand/speed or SD card |
| **Boot & Display** | Clean boot to Start Screen; any cropping/overscan or PAL letterboxing issues; `SELECT` opens the 5-page About guide cleanly |
| **Inference & Chat** | 3–5 casual prompts (`"hello!"`, `"how are you?"`, `"my name is X"`, `"what is my name?"`), approximate response time, any lock-ups |
| **CD Streaming & Brain Swaps** | Cold swap (`"solve 3x + 7 = 22"`, `"why is ocean water salty?"`, `"draw a dragon at sunset"`, `"neural draw a robot"`), warm swap back to chat, 2.38M Wiki lookup (`"who is albert einstein"`), any CD-ROM read retries or drive stalls |
| **Audio & Retro Voices** | Ambient BGM (*"the void"*), UI SFX, `"compose spooky music"`; enable `SELECT -> Settings -> AI Voice` (`Paul`, `HAL`, `Cyborg`), test long Einstein reply (breath continuation) and `O` (`CIRCLE`) interrupt — check for any clicks, dropouts, or BGM corruption |
| **Graphics & Software Cache** | Switch repeatedly between Chat, Art View (`draw` / `dream` / `neural draw`), and Math/Science; check for any VRAM glitching or cache CRC fallback |
| **Memory Card** | Save in `Settings` (note ~7 s real flash write time), save 1 artwork (`△` in Art View) and 1 tune (`□` in Jukebox), power-cycle the console, and verify name, voice setting, art, and tune reload cleanly (Slot 1 and/or Slot 2) |
| **Long Session** | 10–15+ minutes of mixed chatting, drawing, music, and voice — note any freeze, reset, or drift |
