# Building PSXGPT From Source

This guide explains how to compile the PlayStation 1 runtime executable (**`PSXCHAT.EXE`**) from scratch using the C sources in this repository, and how to optionally repack a full bootable `.bin` / `.cue` disc image using the prebuilt assets from the release ZIP.

## What Can (and Cannot) Be Built From This Repo

| Artifact | Buildable here? | Notes |
|---|---|---|
| **PS1 Runtime Executable (`PSXCHAT.EXE` / `psxgpt_chat.elf`)** | **Yes (100% bit-for-bit reproducible!)** | Compiles cleanly with zero warnings from `src/`, `include/`, and `CMakeLists.txt` using PSn00bSDK 0.24. |
| **Bootable Disc Image (`psxgpt_chat.bin` + `.cue`)** | **Yes (with extracted release assets)** | Extract the 11 prebuilt `assets/*` data files from the latest release `.zip` into `assets/` and rebuild with `mkpsxiso`. |
| **Browser Demo (`web/`) & `SIO1` Bridge (`tools/`)** | **Ready to run directly** | Pure HTML/CSS/JS and Python — no build step required. |
| **Model Weights & Offline Datasets (`SHARED.EMB`, `EXPERTS.PAK`, `FACTBK.*`, etc.)** | **Not built here** | Raw third-party datasets and local GPU training scripts are not redistributed in this repository; prebuilt assets are distributed in the release ZIP. |

---

## 1. Prerequisites

1. **[PSn00bSDK 0.24](https://github.com/Lameguy64/PSn00bSDK/releases)** (includes `mipsel-none-elf-gcc` 12.3.0, `libpsn00b`, and `mkpsxiso` / `dumpsxiso`).
2. **CMake** `>= 3.21` and **Ninja** (or GNU Make).
3. Ensure the PSn00bSDK `bin/` directory is on your `PATH`, and note the path to `lib/libpsn00b/cmake/sdk.cmake`.

---

## 2. Build `PSXCHAT.EXE` From Source (No Assets Required)

From the root of this repository:

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="/path/to/PSn00bSDK/lib/libpsn00b/cmake/sdk.cmake"

cmake --build build
```

*(Note: `CMakeLists.txt` defaults to `Release` if `CMAKE_BUILD_TYPE` is unset, because Debug builds exceed the strict retail 2 MiB PS1 stack floor.)*

### Example Verification Against the `v4.1` Release Binary

With PSn00bSDK 0.24 (`mipsel-none-elf-gcc` 12.3.0), a clean unmodified build of the `v4.1` tree reproduces the released `v4.1` executable **bit-for-bit**:

```bash
mipsel-none-elf-nm build/psxgpt_chat.elf | grep ' _end$'
# Expected: ffffffff801f3ed8 B _end  (48.29 KiB free retail stack below 0x80200000)

sha256sum build/psxgpt_chat.exe
# Expected: 3bcdbf0f4a35ff050a4f31a575221b342548bfed8d6059c7bf5c231760ff288f
```

> **Retail Hardware Floor:** If you modify the C code, always verify `_end <= 0x801F3F00` (`>= 48.25 KiB` free stack below `0x80200000`) and keep all SPU audio addresses strictly `< 0x20000` so they never collide with the `384 KiB` SPU Software Brain Cache.

---

## 3. Optional: Repack a Full Bootable `.bin` / `.cue` Disc Image

To test your modified `PSXCHAT.EXE` in an emulator or on a PlayStation 1:

1. Download the latest release `.zip` (e.g. `PSXGPT-v4.1-PS1.zip`) from the [Releases](https://github.com/RetroF1M/PSXGPT/releases) page and extract its `.bin` disc image.
2. Extract the 11 prebuilt data files from the `.bin` using `dumpsxiso` (bundled with `mkpsxiso`) into an `assets/` folder at the repository root:
   ```bash
   dumpsxiso -x .tmp_iso PSXGPT_*.bin
   mkdir -p assets
   cp .tmp_iso/SHARED.EMB .tmp_iso/BPE31.BIN .tmp_iso/ROUTER.BIN \
      .tmp_iso/EXPERTS.IDX .tmp_iso/EXPERTS.PAK \
      .tmp_iso/FACTBK.IDX .tmp_iso/FACTBK.BIN \
      .tmp_iso/OBJECTS.BIN .tmp_iso/MELODIES.BIN \
      .tmp_iso/SCIENCE.BIN .tmp_iso/BGM.BIN assets/
   rm -rf .tmp_iso
   ```
3. Re-run CMake configure & build — once `assets/SHARED.EMB` is present, CMake automatically enables the `psxgpt3` CD image target:
   ```bash
   cmake -S . -B build -G Ninja \
     -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_TOOLCHAIN_FILE="/path/to/PSn00bSDK/lib/libpsn00b/cmake/sdk.cmake"
   cmake --build build
   ```
4. Boot `build/psxgpt_chat.cue` in PCSX-Redux, DuckStation, or via FreePSXBoot/Unirom/Tonyhax.

*(Note: If you modify global RAM symbol addresses in `src/` and want to use your custom `.bin` with the `web/` EmulatorJS audio/keyboard/mailbox bridges, update the `OFF_*` symbol offsets at the top of `web/psxgpt-spu-audio.js`, `web/psxgpt-bridge.js`, and `web/psxgpt-net-bridge.js` from `mipsel-none-elf-nm build/psxgpt_chat.elf`.)*
