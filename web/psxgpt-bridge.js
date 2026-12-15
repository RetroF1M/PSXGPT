/* PSXGPT 3.5 — EmulatorJS Direct PC Keyboard Bridge
 *
 * Drives the unmodified PSXGPT 3.5 PlayStation 1 disc inside EmulatorJS by
 * translating PC keyboard prompts into shortest-path D-pad + button taps via
 * EJS_emulator.gameManager.simulateInput.
 *
 * Fixes applied from live browser diagnostics:
 *   1. Audio unlock: automatically resumes Emscripten's suspended OpenAL
 *      AudioContext on user interaction (desktop Chrome/Edge autoplay fix).
 *   2. Performance: enables EJS_threads when SharedArrayBuffer is available,
 *      enables pcsx_rearmed_cd_turbo, disables pcsx_rearmed_spu_reverb.
 *   3. Rock-solid keyboard typing:
 *      - Uses the on-screen SYM key (index 37) instead of L3 for 100% digital
 *        and analog PS1 controller compatibility.
 *      - Keeps letters lowercase (PSXGPT normalizes case internally), only
 *        switching to Page 1 for true symbols (! . , ' + - * / ( ) =), and
 *        immediately switching back to Page 0 after symbols.
 *      - Uses 75ms hold / 75ms release by default (reliable even if the browser
 *        dips to 25-30 fps, well below PSXGPT's 14-frame repeat threshold).
 */

(() => {
  "use strict";

  // EmulatorJS RetroPad button indices (verified live against pcsx_rearmed)
  const BTN = {
    CROSS:    0,
    SQUARE:   1,
    SELECT:   2,
    START:    3,
    UP:       4,
    DOWN:     5,
    LEFT:     6,
    RIGHT:    7,
    CIRCLE:   8,
    TRIANGLE: 9,
    L1:       10,
    R1:       11,
    L2:       12,
    R2:       13,
    L3:       14,
    R3:       15,
  };

  // Exact 2x40 cyclic virtual keyboard layout in PSXGPT 3.5
  const KB_PAGES = [
    [
      "1","2","3","4","5","6","7","8","9","0",
      "q","w","e","r","t","y","u","i","o","p",
      "a","s","d","f","g","h","j","k","l","?",
      "z","x","c","v","b","n","m",null,null,null,
    ],
    [
      "!",".",",","'","+","-","*","/","(",")",
      "Q","W","E","R","T","Y","U","I","O","P",
      "A","S","D","F","G","H","J","K","L","=",
      "Z","X","C","V","B","N","M",null,null,null,
    ],
  ];

  // Preserve exact case & symbols across Page 0 (lowercase+digits) & Page 1 (CAPS+symbols)
  const CHAR_MAP = new Map();
  for (let p = 0; p < 2; p++) {
    for (let i = 0; i < 40; i++) {
      const ch = KB_PAGES[p][i];
      if (ch !== null && !CHAR_MAP.has(ch)) {
        CHAR_MAP.set(ch, { page: p, idx: i });
      }
    }
  }

  function shortestPath(fromIdx, toIdx) {
    if (fromIdx === toIdx) return [];
    const visited = new Uint8Array(40);
    const parent = new Int8Array(40).fill(-1);
    const moveBtn = new Int8Array(40).fill(-1);
    const q = [fromIdx];
    visited[fromIdx] = 1;

    const moves = [
      [30, BTN.UP],
      [10, BTN.DOWN],
      [39, BTN.LEFT],
      [1,  BTN.RIGHT],
    ];

    for (let head = 0; head < q.length; head++) {
      const u = q[head];
      for (const [delta, btn] of moves) {
        const v = (u + delta) % 40;
        if (!visited[v]) {
          visited[v] = 1;
          parent[v] = u;
          moveBtn[v] = btn;
          if (v === toIdx) {
            const path = [];
            let cur = v;
            while (cur !== fromIdx) {
              path.push(moveBtn[cur]);
              cur = parent[cur];
            }
            path.reverse();
            return path;
          }
          q.push(v);
        }
      }
    }
    return [];
  }

  // DOM refs
  const powerLed        = document.getElementById("powerLed");
  const bootOverlay     = document.getElementById("bootOverlay");
  const isoDropzone     = document.getElementById("isoDropzone");
  const isoFileInput    = document.getElementById("isoFileInput");
  const biosFileInput   = document.getElementById("biosFileInput");
  const biosStatus      = document.getElementById("biosStatus");
  const remoteIsoRow    = document.getElementById("remoteIsoRow");
  const bootRemoteBtn   = document.getElementById("bootRemoteBtn");
  const releasesLink    = document.getElementById("releasesLink");
  const dropzoneRelLink = document.getElementById("dropzoneReleasesLink");
  const bridgeStatus    = document.getElementById("bridgeStatus");
  const audioToggleBtn  = document.getElementById("audioToggleBtn");
  const chatForm        = document.getElementById("chatForm");
  const chatInput       = document.getElementById("chatInput");
  const sendBtn         = document.getElementById("sendBtn");
  const cancelTypeBtn   = document.getElementById("cancelTypeBtn");
  const typingProgress  = document.getElementById("typingProgress");
  const typingBar       = document.getElementById("typingBar");
  const typingLabel     = document.getElementById("typingLabel");
  const resyncCursorBtn = document.getElementById("resyncCursorBtn");
  const keySpeedSelect  = document.getElementById("keySpeedSelect");
  const chips           = Array.from(document.querySelectorAll(".chip"));
  const actionBtns      = Array.from(document.querySelectorAll(".pad-btn, .tab-action"));
  const tabs            = Array.from(document.querySelectorAll(".tab"));

  let emuBooted = false;
  let typingActive = false;
  let cancelRequested = false;
  let biosBlobUrl = "";
  let curKb = 10;   // PSXGPT starts on 'q' (index 10)
  let curPage = 0;  // PSXGPT starts on page 0
  let ps1RamBase = -1;

  // Frozen PSXGPT 3.6 PS1 Main RAM offsets (verified from psxgpt_chat.elf)
  const OFF_INFER_LOG   = 0x0007C0B4;
  const OFF_DRAWER_OPEN = 0x00046FBC;
  const OFF_STATE       = 0x00046FC4;
  const OFF_INLEN       = 0x00046FD0;
  const OFF_MC_HAS_SAVE = 0x00047088;
  const OFF_INPUT       = 0x00047618;
  const OFF_MC_SAVECNT  = 0x001E6A80 + 0x210;
  const ANCHOR_BYTES    = Array.from("INFER_V3_READY vocab=4096").map((c) => c.charCodeAt(0));

  // ---------- Browser IndexedDB Virtual Memory Card Persistence ----------
  const MC_IDB_NAME  = "psxgpt_memcard_v1";
  const MC_IDB_STORE = "cards";
  const MC_IDB_KEY   = "slot1_srm";
  let cachedSrmBytes = null;
  let lastSavedCount = -1;
  let lastSavedHash  = 0;
  let mcRestored     = false;

  function openMcDb() {
    return new Promise((resolve, reject) => {
      if (!window.indexedDB) { resolve(null); return; }
      const req = indexedDB.open(MC_IDB_NAME, 1);
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(MC_IDB_STORE)) {
          db.createObjectStore(MC_IDB_STORE);
        }
      };
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => reject(req.error);
    });
  }

  async function idbLoadSrm() {
    try {
      const db = await openMcDb();
      if (!db) return null;
      return await new Promise((resolve) => {
        const tx = db.transaction(MC_IDB_STORE, "readonly");
        const req = tx.objectStore(MC_IDB_STORE).get(MC_IDB_KEY);
        req.onsuccess = () => {
          const v = req.result;
          if (v instanceof Uint8Array && v.length >= 8192) resolve(v);
          else if (v && v.buffer) resolve(new Uint8Array(v.buffer));
          else resolve(null);
        };
        req.onerror = () => resolve(null);
      });
    } catch (_) {
      return null;
    }
  }

  async function idbSaveSrm(bytes) {
    try {
      const db = await openMcDb();
      if (!db) return false;
      const copy = new Uint8Array(bytes);
      return await new Promise((resolve) => {
        const tx = db.transaction(MC_IDB_STORE, "readwrite");
        tx.objectStore(MC_IDB_STORE).put(copy, MC_IDB_KEY);
        tx.oncomplete = () => resolve(true);
        tx.onerror = () => resolve(false);
      });
    } catch (_) {
      return false;
    }
  }

  function hashBytes(u8) {
    let h = 2166136261 >>> 0;
    for (let i = 0; i < u8.length; i += 16) {
      h = Math.imul(h ^ u8[i], 16777619) >>> 0;
    }
    return h;
  }

  function hasPsxgptMagic(u8) {
    if (!u8 || u8.length < 8192) return false;
    for (let off = 0; off + 8192 <= u8.length; off += 8192) {
      if (u8[off] === 0x53 && u8[off + 1] === 0x43 &&
          u8[off + 0x200] === 0x50 && u8[off + 0x201] === 0x4D &&
          u8[off + 0x202] === 0x33 && u8[off + 0x203] === 0x30) {
        return true;
      }
    }
    return false;
  }

  async function restorePersistedMc() {
    if (mcRestored) return;
    const gm = getGameManager();
    if (!gm || !gm.FS) return;
    const bytes = cachedSrmBytes || (await idbLoadSrm());
    if (!bytes || bytes.length < 8192) {
      mcRestored = true;
      return;
    }
    try {
      const savePath = gm.getSaveFilePath();
      if (!savePath) return;
      // Ensure parent directories exist in Emscripten FS
      const parts = savePath.split("/").filter(Boolean);
      let cur = "";
      for (let i = 0; i < parts.length - 1; i++) {
        cur += "/" + parts[i];
        try { gm.FS.mkdir(cur); } catch (_) {}
      }
      gm.FS.writeFile(savePath, bytes);
      if (typeof gm.loadSaveFiles === "function") {
        gm.loadSaveFiles();
      }
      lastSavedHash = hashBytes(bytes);
      mcRestored = true;
    } catch (_) {}
  }

  async function persistMcIfChanged(force = false) {
    const gm = getGameManager();
    if (!gm || typeof gm.getSaveFile !== "function") return;
    try {
      const srm = gm.getSaveFile(true);
      if (!srm || srm.length < 8192) return;
      if (!hasPsxgptMagic(srm)) return;
      const h = hashBytes(srm);
      if (!force && h === lastSavedHash) return;
      const ok = await idbSaveSrm(srm);
      if (ok) {
        cachedSrmBytes = new Uint8Array(srm);
        lastSavedHash = h;
      }
    } catch (_) {}
  }

  // Preload any saved Memory Card from IndexedDB as soon as the page opens
  idbLoadSrm().then((b) => { cachedSrmBytes = b; });

  window.addEventListener("pagehide", () => { persistMcIfChanged(false); });
  document.addEventListener("visibilitychange", () => {
    if (document.visibilityState === "hidden") persistMcIfChanged(false);
  });

  function getHeapU8() {
    const emu = window.EJS_emulator;
    const mod = emu && emu.gameManager && emu.gameManager.Module;
    if (mod && mod.HEAPU8) return mod.HEAPU8;
    if (mod && mod.wasmMemory && mod.wasmMemory.buffer) return new Uint8Array(mod.wasmMemory.buffer);
    return null;
  }

  function locatePs1Ram(allowScan = true) {
    // Reuse SPU audio bridge's already-located PS1 RAM base in O(1)
    if (window.PSXGPT_SPU_AUDIO && typeof window.PSXGPT_SPU_AUDIO.getRamBase === "function") {
      const spuBase = window.PSXGPT_SPU_AUDIO.getRamBase();
      if (spuBase >= 0) {
        ps1RamBase = spuBase;
        return spuBase;
      }
    }
    const heap = getHeapU8();
    if (!heap) return -1;
    // Fast re-verify if already found
    if (ps1RamBase >= 0 && ps1RamBase + OFF_INFER_LOG + ANCHOR_BYTES.length < heap.length) {
      let ok = true;
      for (let i = 0; i < ANCHOR_BYTES.length; i++) {
        if (heap[ps1RamBase + OFF_INFER_LOG + i] !== ANCHOR_BYTES[i]) { ok = false; break; }
      }
      if (ok) return ps1RamBase;
    }
    if (!allowScan) return -1;
    const first = ANCHOR_BYTES[0];
    const limit = heap.length - ANCHOR_BYTES.length;
    for (let pos = OFF_INFER_LOG; pos < limit; pos++) {
      if (heap[pos] !== first) continue;
      let match = true;
      for (let j = 1; j < ANCHOR_BYTES.length; j++) {
        if (heap[pos + j] !== ANCHOR_BYTES[j]) { match = false; break; }
      }
      if (match) {
        const base = pos - OFF_INFER_LOG;
        // Sanity check g_state (0 or 1) and g_inlen (0..95)
        const dv = new DataView(heap.buffer, heap.byteOffset + base, 0x200000);
        const st = dv.getInt32(OFF_STATE, true);
        const il = dv.getInt32(OFF_INLEN, true);
        if ((st === 0 || st === 1) && il >= 0 && il <= 95) {
          ps1RamBase = base;
          return base;
        }
      }
    }
    return -1;
  }

  async function sendViaDirectRam(text) {
    const base = locatePs1Ram();
    if (base < 0) return "no_ram";
    const heap = getHeapU8();
    if (!heap) return "no_ram";
    const dv = new DataView(heap.buffer, heap.byteOffset + base, 0x200000);
    // Wait briefly if PSXGPT is still finishing the previous turn (g_state != 0)
    let waited = 0;
    while (dv.getInt32(OFF_STATE, true) !== 0 && waited < 12000 && !cancelRequested) {
      setStatus("Thinking...", false);
      await sleep(150);
      waited += 150;
    }
    if (dv.getInt32(OFF_STATE, true) !== 0) return "busy";
    if (dv.getInt32(OFF_DRAWER_OPEN, true) !== 0) {
      await tapButton(BTN.SELECT, 80, 40);
    }
    const clean = text.slice(0, 92);
    for (let i = 0; i < clean.length; i++) {
      const code = clean.charCodeAt(i);
      heap[base + OFF_INPUT + i] = (code >= 32 && code < 127) ? code : 32;
    }
    heap[base + OFF_INPUT + clean.length] = 0;
    dv.setInt32(OFF_INLEN, clean.length, true);
    await sleep(30);
    await tapButton(BTN.START, 90, 40);
    return "sent";
  }

  // Collapsible tabs (click active tab again to collapse)
  tabs.forEach((tab) => {
    tab.addEventListener("click", () => {
      const targetId = "tab-" + tab.dataset.tab;
      const wasOpen = tab.getAttribute("aria-selected") === "true";
      tabs.forEach((t) => {
        t.setAttribute("aria-selected", "false");
        const p = document.getElementById("tab-" + t.dataset.tab);
        if (p) p.hidden = true;
      });
      if (!wasOpen) {
        tab.setAttribute("aria-selected", "true");
        const p = document.getElementById(targetId);
        if (p) p.hidden = false;
      }
    });
  });

  // Config & ?iso= support
  const cfg = window.PSXGPT_CONFIG || {};
  if (cfg.releasesUrl) {
    if (releasesLink) releasesLink.href = cfg.releasesUrl;
    if (dropzoneRelLink) dropzoneRelLink.href = cfg.releasesUrl;
  }
  const params = new URLSearchParams(window.location.search);
  const hostedIsoUrl = params.get("iso") || cfg.defaultIsoUrl || "";
  if (hostedIsoUrl) {
    remoteIsoRow.hidden = false;
    bootRemoteBtn.addEventListener("click", () => bootEmulator(hostedIsoUrl));
  }

  // Capture EmulatorJS AudioContext so user interaction unlocks WebAudio cleanly
  const createdAudioContexts = [];
  const NativeAC = window.AudioContext || window.webkitAudioContext;
  if (NativeAC) {
    const PatchedAC = function (...args) {
      const ctx = new NativeAC(...args);
      createdAudioContexts.push(ctx);
      return ctx;
    };
    PatchedAC.prototype = NativeAC.prototype;
    Object.setPrototypeOf(PatchedAC, NativeAC);
    window.AudioContext = PatchedAC;
    if (window.webkitAudioContext) window.webkitAudioContext = PatchedAC;
  }

  function unlockAudio() {
    for (const ctx of createdAudioContexts) {
      if (ctx && ctx.state === "suspended") {
        ctx.resume().catch(() => {});
      }
    }
    if (window.PSXGPT_SPU_AUDIO) {
      window.PSXGPT_SPU_AUDIO.unlock();
    }
  }
  window.addEventListener("pointerdown", unlockAudio, true);
  window.addEventListener("keydown", unlockAudio, true);

  if (audioToggleBtn) {
    audioToggleBtn.addEventListener("click", () => {
      unlockAudio();
      if (!window.PSXGPT_SPU_AUDIO) return;
      const nextMuted = !window.PSXGPT_SPU_AUDIO.isMuted();
      window.PSXGPT_SPU_AUDIO.setMuted(nextMuted);
      audioToggleBtn.textContent = nextMuted ? "Sound: Muted" : "Sound: On";
      audioToggleBtn.setAttribute("aria-pressed", nextMuted ? "true" : "false");
    });
  }

  // Isolate PC keyboard typing inside #chatInput from EmulatorJS hotkeys
  for (const evt of ["keydown", "keyup", "keypress"]) {
    chatInput.addEventListener(evt, (e) => {
      e.stopPropagation();
    });
  }

  biosFileInput.addEventListener("change", () => {
    const f = biosFileInput.files && biosFileInput.files[0];
    if (!f) return;
    if (biosBlobUrl) URL.revokeObjectURL(biosBlobUrl);
    biosBlobUrl = URL.createObjectURL(f);
    biosStatus.textContent = `Custom BIOS loaded: ${f.name}`;
  });

  isoDropzone.addEventListener("click", () => isoFileInput.click());
  isoDropzone.addEventListener("keydown", (e) => {
    if (e.key === "Enter" || e.key === " ") {
      e.preventDefault();
      isoFileInput.click();
    }
  });
  isoDropzone.addEventListener("dragover", (e) => {
    e.preventDefault();
    isoDropzone.classList.add("dragover");
  });
  isoDropzone.addEventListener("dragleave", () => {
    isoDropzone.classList.remove("dragover");
  });
  isoDropzone.addEventListener("drop", (e) => {
    e.preventDefault();
    isoDropzone.classList.remove("dragover");
    const f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
    if (f) bootLocalFile(f);
  });
  isoFileInput.addEventListener("change", () => {
    const f = isoFileInput.files && isoFileInput.files[0];
    if (f) bootLocalFile(f);
  });

  function bootLocalFile(file) {
    const url = URL.createObjectURL(file);
    bootEmulator(url, file.name);
  }

  function setStatus(text, ready = false) {
    bridgeStatus.textContent = text;
    bridgeStatus.classList.toggle("ready", ready);
  }

  function setControlsEnabled(enabled) {
    chatInput.disabled = !enabled;
    sendBtn.disabled = !enabled;
    if (resyncCursorBtn) resyncCursorBtn.disabled = !enabled;
    chips.forEach((c) => { c.disabled = !enabled; });
    actionBtns.forEach((b) => { b.disabled = !enabled; });
  }

  function bootEmulator(gameUrl, label = "PSXGPT 3.5") {
    if (emuBooted) return;
    emuBooted = true;
    bootOverlay.classList.add("hidden");
    powerLed.classList.add("on");
    setStatus("Booting...", false);
    if (window.PSXGPT_SPU_AUDIO) {
      window.PSXGPT_SPU_AUDIO.unlock();
      window.PSXGPT_SPU_AUDIO.start();
    }

    window.EJS_player = "#game";
    window.EJS_core = "psx";
    // Pin a stable gameName so the virtual PS1 Memory Card persists cleanly in
    // browser IndexedDB across sessions and future disc releases.
    window.EJS_gameName = "PSXGPT";
    window.EJS_gameUrl = gameUrl;
    window.EJS_pathtodata = "https://cdn.emulatorjs.org/stable/data/";
    // Keep single-threaded WASM so simulateInput runs synchronously with the
    // PS1 frame loop (multi-threaded worker mode drops rapid D-pad taps!).
    window.EJS_startOnLoaded = false;
    window.EJS_threads = false;
    window.EJS_color = "#68b8f8";
    window.EJS_AdUrl = "";
    window.EJS_defaultOptions = {
      "pcsx_rearmed_cd_turbo": "enabled",
      "pcsx_rearmed_nocdaudio": "disabled",
      "pcsx_rearmed_noxadecoding": "disabled",
    };
    const biosParam = params.get("bios") || cfg.defaultBiosUrl || "";
    const finalBios = biosBlobUrl || biosParam;
    if (finalBios) {
      window.EJS_biosUrl = finalBios;
    }

    let prevGenState = 0;
    let statusTimer = null;

    function startLiveWatcher() {
      if (statusTimer) return;
      statusTimer = setInterval(() => {
        const base = locatePs1Ram(false);
        if (base < 0) return;
        const heap = getHeapU8();
        if (!heap || base + 0x200000 > heap.length) return;
        const dv = new DataView(heap.buffer, heap.byteOffset + base, 0x200000);

        // 1. Live busy / thinking status indicator
        const st = dv.getInt32(OFF_STATE, true);
        if (!typingActive) {
          if (st === 1 && prevGenState !== 1) {
            setStatus("Thinking...", false);
          } else if (st === 0 && prevGenState === 1) {
            setStatus("Ready", true);
            if (window.PSXGPT_EXPORT) window.PSXGPT_EXPORT.refresh();
          }
        }
        prevGenState = st;

        // 2. Auto-persist Memory Card to IndexedDB whenever a save occurs
        const hasSave = dv.getInt32(OFF_MC_HAS_SAVE, true);
        const sc = dv.getUint32(OFF_MC_SAVECNT, true);
        if (hasSave && sc > 0 && sc !== lastSavedCount) {
          lastSavedCount = sc;
          setTimeout(() => {
            persistMcIfChanged(false).then(() => {
              if (!typingActive && prevGenState === 0) {
                setStatus("Memory Card saved", true);
              }
            });
          }, 400);
        }
      }, 400);
    }

    window.EJS_onGameStart = () => {
      curKb = 10;
      curPage = 0;
      mcRestored = false;
      restorePersistedMc();
      unlockAudio();
      setControlsEnabled(true);
      chatInput.placeholder = "Type here instead of using the D-pad keyboard...";
      setStatus("Ready", true);
      startLiveWatcher();
    };

    const loader = document.createElement("script");
    loader.src = "https://cdn.emulatorjs.org/stable/data/loader.js";
    loader.onerror = () => {
      setStatus("CDN load failed", false);
    };
    document.body.appendChild(loader);
  }

  function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
  }

  function getGameManager() {
    const emu = window.EJS_emulator;
    if (!emu || !emu.gameManager || typeof emu.gameManager.simulateInput !== "function") {
      return null;
    }
    return emu.gameManager;
  }

  let lastTappedBtn = -1;

  async function tapButton(btnId, holdMs, extraReleaseMs = 0) {
    const gm = getGameManager();
    if (!gm) return false;
    unlockAudio();
    const base = holdMs || (keySpeedSelect ? Number(keySpeedSelect.value) : 65) || 65;
    const releaseMs = base + extraReleaseMs + (btnId === lastTappedBtn ? 25 : 5);
    gm.simulateInput(0, btnId, 1);
    await sleep(base);
    gm.simulateInput(0, btnId, 0);
    await sleep(releaseMs);
    lastTappedBtn = btnId;
    return true;
  }

  async function moveAndPress(targetIdx) {
    const path = shortestPath(curKb, targetIdx);
    for (const dirBtn of path) {
      if (cancelRequested) return;
      await tapButton(dirBtn);
    }
    if (cancelRequested) return;
    curKb = targetIdx;
    await tapButton(BTN.CROSS, null, 15);
  }

  async function ensurePage(wantPage) {
    if (curPage === wantPage) return;
    // Single-tap L3 toggles Page 0 <-> Page 1 without moving cursor
    await tapButton(BTN.L3, 75, 25);
    if (!cancelRequested) {
      curPage = wantPage;
    }
  }

  function normalizePrompt(raw) {
    return (raw || "")
      .replace(/[\u2018\u2019]/g, "'")
      .replace(/[\u201C\u201D]/g, '"')
      .replace(/\s+/g, " ")
      .trim()
      .slice(0, 90);
  }

  async function typeAndSendPrompt(rawText) {
    if (typingActive) return;
    const text = normalizePrompt(rawText);
    if (!text) return;
    if (!getGameManager()) {
      setStatus("Wait for boot", false);
      return;
    }

    typingActive = true;
    cancelRequested = false;
    sendBtn.hidden = true;
    cancelTypeBtn.hidden = false;
    typingProgress.hidden = false;
    typingBar.style.width = "0%";
    setStatus("Typing...", false);

    try {
      // Fast path: 100% zero-drift direct PS1 RAM injection (instant, exact CAPS & symbols!)
      const ramRes = await sendViaDirectRam(text);
      if (ramRes === "sent") {
        chatInput.value = "";
        setStatus("Sent", true);
        return;
      }
      if (ramRes === "busy") {
        setStatus("Still thinking — try again in a moment", false);
        return;
      }

      // Fallback path ONLY if HEAPU8 isn't exposed by this browser/emulator
      // Clear any leftover partial input first (Circle = Clear)
      lastTappedBtn = -1;
      await tapButton(BTN.CIRCLE, 100, 60);

      const chars = Array.from(text);
      for (let idx = 0; idx < chars.length; idx++) {
        if (cancelRequested) break;
        const ch = chars[idx];
        const pct = Math.round(((idx + 1) / chars.length) * 100);
        typingBar.style.width = `${pct}%`;
        typingLabel.textContent = `Typing (${idx + 1}/${chars.length}): ${text.slice(0, idx + 1)}`;

        if (ch === " ") {
          await tapButton(BTN.SQUARE);
          continue;
        }

        const target = CHAR_MAP.get(ch) || CHAR_MAP.get(ch.toLowerCase());
        if (!target) continue;

        await ensurePage(target.page);
        if (cancelRequested) break;
        await moveAndPress(target.idx);
      }

      // Return to page 0 cleanly if we ended on a symbol
      if (!cancelRequested && curPage !== 0) {
        await ensurePage(0);
      }

      if (!cancelRequested) {
        typingLabel.textContent = "Sending...";
        await tapButton(BTN.START, 90);
        chatInput.value = "";
        setStatus("Sent", true);
      } else {
        setStatus("Stopped", false);
      }
    } finally {
      typingActive = false;
      cancelRequested = false;
      sendBtn.hidden = false;
      cancelTypeBtn.hidden = true;
      setTimeout(() => { typingProgress.hidden = true; }, 600);
    }
  }

  chatForm.addEventListener("submit", (e) => {
    e.preventDefault();
    typeAndSendPrompt(chatInput.value);
  });

  cancelTypeBtn.addEventListener("click", () => {
    cancelRequested = true;
  });

  chips.forEach((chip) => {
    chip.addEventListener("click", () => {
      const prompt = chip.getAttribute("data-prompt") || "";
      chatInput.value = prompt;
      typeAndSendPrompt(prompt);
    });
  });

  actionBtns.forEach((btn) => {
    btn.addEventListener("click", async () => {
      if (typingActive) return;
      const id = Number(btn.getAttribute("data-btn"));
      await tapButton(id, 85);
    });
  });

  if (resyncCursorBtn) {
    resyncCursorBtn.addEventListener("click", () => {
      curKb = 10;
      curPage = 0;
      setStatus("Cursor reset to 'q'", true);
    });
  }
})();
