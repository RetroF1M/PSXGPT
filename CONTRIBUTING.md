# Contributing to PSXGPT

PSXGPT is feature-complete for the current release and focused on **real-hardware verification, bug fixes, clarity, and low-level PS1 runtime polish**. Contributions from PlayStation 1 developers, hardware owners, and curious testers are very welcome!

## What Help Is Most Useful Right Now

1. **Physical PlayStation 1 Hardware Reports** (highest priority!)
   - Booting the latest release ZIP on real NTSC or PAL consoles via FreePSXBoot/Unirom, Tonyhax International, xStation, PSIO, or modchip + boot disc.
   - Open a **[Hardware Test Report](https://github.com/RetroF1M/PSXGPT/issues/new?template=hardware-test-report.md)** issue following the checklist in [docs/TESTING.md](docs/TESTING.md).
2. **PS1 C Runtime Review & Optimizations (`src/`, `include/`)**
   - MIPS R3000A / GTE `MVMVA` throughput improvements, CD-ROM read stability on worn real drives, SPU DMA / Memory Card edge cases, or stack-headroom savings (hard ceiling: `_end <= 0x801F3F00`, keeping `>= 48.25 KiB` free retail stack).
   - See [docs/BUILDING.md](docs/BUILDING.md) to compile `PSXCHAT.EXE` bit-for-bit with PSn00bSDK 0.24.
3. **Bug Reports (Emulator or Browser Demo)**
   - Open a **[Bug Report](https://github.com/RetroF1M/PSXGPT/issues/new?template=bug-report.md)** with the exact emulator/browser version, prompt or steps, and whether Online Search / AI Voice were enabled.
4. **Experimental Real-Hardware `SIO1` Link Testing**
   - Experienced PS1 hardware tinkerers testing a real Fat PS1 `SIO1` + 3.3V UART/ESP32 bridge against [docs/SIO1_LIVE_TOOLS_GUIDE.md](docs/SIO1_LIVE_TOOLS_GUIDE.md) are welcome to share verified wiring notes or PRs.

## Ground Rules

- **Retail Hardware Floor:** All runtime PRs must stay within stock retail PS1 limits (`2 MiB` Main RAM with `_end <= 0x801F3F00`, `1 MiB` VRAM, `512 KiB` SPU RAM with audio strictly `< 0x20000`, `<= 640 MiB` CD-ROM) and compile cleanly with `-Wall -Wextra` under PSn00bSDK 0.24.
- **Offline-First & Zero Cloud LLM:** Keep core inference and speech 100% local to the PlayStation 1. Online tools remain strictly opt-in and keyless factual lookups only.
- **Licensing Hygiene:** Do not submit copyrighted Sony SDK/BIOS/license files, third-party model weights, or raw third-party datasets in pull requests.
