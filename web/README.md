# PSXGPT 4.1 — Browser Demo

Try **PSXGPT 4.1** directly in your browser at **[retrof1m.github.io/PSXGPT](https://retrof1m.github.io/PSXGPT/)** with full PlayStation 1 SPU audio (including 7 live on-PS1 retro speech voices), a direct PC keyboard & microphone input bar, reconfigurable controls, and optional single-switch Live Tools (powered by EmulatorJS).

## Features
- **Full PS1 SPU Audio & 7 Live Retro Voices:** Decodes PSXGPT's real 4-bit PS1 ADPCM audio directly from the running emulator's SPU RAM into WebAudio — playing the 4-channel lo-fi MOD soundtrack (*"the void"*), 4-channel AI Composer tunes (with smooth BGM ducking), all 21,679 melodies, the Saved Music Jukebox, tactile UI sound effects, and all 7 live on-PS1 Klatt/SAM speech voices (`Paul`, `Betty`, `SAM`, `Deep`, `Chip`, `HAL`, `Cyborg` — off by default in `SELECT -> Settings -> AI Voice`).
- **Instant PC Keyboard & Voice Mic Bridge:** Type normally below the PS1 screen and hit **Enter**, or click the **Mic button** (or press **`F2`** — even in fullscreen!) to speak prompts straight into PS1 RAM with automatic end-of-sentence detection. All keyboard bindings and the **End of sentence mic threshold** are configurable in the **Controls** tab.
- **Memory Card Art Preview & Export:** Open the **Memory Card** tab to preview saved (or current) PS1 artwork in a full-size lightbox, toggle the museum gallery frame, export `.png` artwork, or export saved/composed tunes as ID3-tagged `.mp3` files. Also loads `.mcd` / `.srm` Memory Card files from desktop emulators or real consoles.
- **Persistent Virtual Memory Card:** Your virtual PlayStation Memory Card saves automatically in your browser across visits (including your chosen AI Voice preset).
- **Opt-In Live Tools Bridge:** Leave Online Search off for 100% offline play, or toggle **`SELECT -> Settings -> Online Search: ON`** inside PSXGPT to fetch live weather, world clock, sports standings, currency, dictionary, recipes, TV/books, and live Wikipedia directly from your browser via free keyless APIs (zero cloud LLM).
- **100% Local Execution:** When you drop the PSXGPT 4.1 release `.zip` or `.bin` onto the page, nothing is uploaded — everything runs locally in WebAssembly.

## Running Locally
If you prefer to run the browser demo offline from your own machine, serve `web/` with any local HTTP server:

```bash
cd web
python -m http.server 8080
# Open http://localhost:8080 and drop the PSXGPT 4.1 release .zip (or .bin)
```
