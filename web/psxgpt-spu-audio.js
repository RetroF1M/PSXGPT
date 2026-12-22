/* PSXGPT 3.5 — Real-Time PS1 SPU ADPCM WebAudio Bridge
 *
 * EmulatorJS's pcsx_rearmed WASM core runs PSXGPT 3.5's CPU, GPU, CD-ROM,
 * VBlank ISR, SPU RAM uploads, and SPU register writes cleanly, but currently
 * outputs silent OpenAL PCM buffers for PSn00bSDK homebrew.
 *
 * This bridge reads PSXGPT's REAL decoded PS1 SPU ADPCM sample bank directly
 * from the running emulator's WASM memory (snd_data + all 12 ProTracker MOD
 * instruments of "the void" in SPU RAM), decodes the 4-bit Sony PS1 ADPCM
 * blocks natively, and drives a hardware-faithful 9-voice WebAudio mixer
 * locked to PSXGPT's live 60 Hz sound engine state:
 *   - Voices 5..8 : 4-channel ProTracker MOD Lo-Fi BGM ("the void") with
 *                   Amiga LRRL stereo panning, vibrato, portamento, 9xx
 *                   sample offset, smooth fade-in, and auto-ducking.
 *   - Voices 0,2,3,4 : 4-channel E02_COMPOSER AI Music (Lead + Harmony +
 *                   Bass + Percussion), 21,679 Motif Library, and Memory
 *                   Card Saved Music Jukebox.
 *   - Voice 1     : Tactile UI SFX (boot chime, key clicks, AI token ticker,
 *                   send / done / save chimes).
 *
 * If a future EmulatorJS core update starts outputting real native SPU audio,
 * this bridge detects non-zero OpenAL buffers and automatically steps aside.
 */

(() => {
  "use strict";

  // PSXGPT 4.1 PS1 Main RAM symbol offsets (psxgpt_chat.elf, _end=0x801F3E58)
  const OFF_SND_DATA      = 0x04A884;
  const SND_DATA_BLOCKS   = 172;       // 2752 bytes / 16
  const OFF_VOX_DUCK      = 0x04CE24;  // u8: 16=100% BGM, 5=~31% BGM during speech
  const OFF_PLAY_STYLE    = 0x04CE2C;
  const OFF_BGM_ON        = 0x04CE30;
  const OFF_SFX_ON        = 0x04CE34;
  const OFF_VOX_PITCH     = 0x04CE38;  // u16: SPU pitch (0x0400 = 11,025 Hz)
  const OFF_MOD_FADE      = 0x04D012;
  const OFF_MOD_ACTIVE    = 0x04D014;
  const OFF_MOD_ROW       = 0x04D020;
  const OFF_MOD_ORD       = 0x04D021;
  const OFF_BGM_LOADED    = 0x04D024;
  const OFF_BGM_PAT_BYTES = 0x04D028;
  const OFF_BGM_N_EFF     = 0x04D02A;
  const OFF_BGM_N_PAT     = 0x04D02C;
  const OFF_BGM_SONG_LEN  = 0x04D02E;
  const OFF_BGM_N_SMP     = 0x04D030;
  const OFF_SFX_PLAYING   = 0x04D034;
  const OFF_SFX_NEXT      = 0x04D038;
  const OFF_SFX_POS       = 0x04D03C;
  const OFF_SFX_LEN       = 0x04D040;
  const OFF_SFX_DUR       = 0x04D044;
  const OFF_SFX_FREQ      = 0x04D04C;
  const OFF_PLAY_DELAY    = 0x04D060;
  const OFF_GAP_FRAME     = 0x04D064;
  const OFF_PLAYING       = 0x04D068;
  const OFF_SEQ_POS       = 0x04D06C;
  const OFF_SEQ_LEN       = 0x04D070;
  const OFF_NEXT_FRAME    = 0x04D074;
  const OFF_READY         = 0x04D078;
  const OFF_FRAME         = 0x04D07C;
  const OFF_VOX_ECHO      = 0x04D090;  // s32: 1 for Deep preset subtle slapback echo
  const OFF_VOX_SIG_OFF   = 0x04D09C;  // u32: byte offset of 8-byte utterance signature
  const OFF_VOX_CRC       = 0x04D0A0;  // u32: full-utterance FNV-1a checksum (4 B/block)
  const OFF_VOX_BLOCKS    = 0x04D0A4;  // u32: continuous ADPCM blocks at SPU 0x0B200
  const OFF_VOX_SEQ       = 0x04D0A8;  // u32: monotonic utterance sequence counter
  const OFF_VOX_SPEAKING  = 0x04D0AC;  // s32: 1 while hardware Voice 9 is active
  const OFF_VOX_SIG       = 0x04D094;  // u8[8]: 8-byte utterance signature at voxSigOff
  const OFF_INFER_LOG     = 0x07E8E4;
  const OFF_MOD_CH        = 0x1F0EA0;  // ModChan[4], 12 bytes each
  const OFF_BGM_PAT_DATA  = 0x1F0EF0;  // u8[5120]
  const OFF_BGM_EFF_TBL   = 0x1F2270;  // u8[128]
  const OFF_BGM_PAT_OFFS  = 0x1F22F0;  // u16[32]
  const OFF_BGM_ORDERS    = 0x1F2320;  // u8[128]
  const OFF_BGM_SMPS      = 0x1F23A0;  // BgmSample[16], 8 bytes each
  const OFF_SEQ_DUR       = 0x1F2450;  // u16[16]
  const OFF_SEQ_FREQ      = 0x1F2470;  // u16[16]
  const VOICE_SPU_BASE    = 0x0B200;   // Live Klatt/SAM ADPCM stream in free SPU RAM

  const ANCHOR_BYTES = Array.from("INFER_V3_READY vocab=4096").map((c) => c.charCodeAt(0));
  // First 24 bytes of BGM.BIN ADPCM bank at SPU 0x1B00 (silent block + smp01 head)
  const BGM_SPU_SIG = [
    0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xB1, 0x72, 0xE4, 0xFE,
  ];

  // Exact Sony PS1 SPU 4-bit ADPCM prediction filter tables
  const ADPCM_F0 = [0, 60, 115, 98, 122];
  const ADPCM_F1 = [0, 0, -52, -55, -60];

  const PT_SINE = [
      0,  24,  49,  74,  97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253,
    255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120,  97,  74,  49,  24,
  ];

  const SPU_RATE = 44100;
  const MASTER_BOOST = 2.4;
  let micDuckActive = false;
  let voxScheduled = [];   // Active continuous ADPCM voice node(s)
  let lastVoxSeq = 0;      // Last utterance sequence counter played
  let prevVoxSpeaking = false;

  // Detect if EmulatorJS's own OpenAL ever produces real non-zero audio
  let nativeAudioDetected = false;
  if (window.AudioBufferSourceNode) {
    const origStart = AudioBufferSourceNode.prototype.start;
    AudioBufferSourceNode.prototype.start = function (...args) {
      const isOffline = (typeof OfflineAudioContext !== "undefined" && this.context instanceof OfflineAudioContext);
      if (!this._psxgptSpuNode && !isOffline && !nativeAudioDetected) {
        try {
          if (this.buffer && this.buffer.numberOfChannels > 0) {
            const ch = this.buffer.getChannelData(0);
            for (let i = 0; i < ch.length; i += 16) {
              if (Math.abs(ch[i]) > 0.01) {
                nativeAudioDetected = true;
                break;
              }
            }
          }
        } catch (_) {}
      }
      return origStart.apply(this, args);
    };
  }

  let actx = null;
  let masterGain = null;
  let compressor = null;
  let analyser = null;
  let analyserBuf = null;
  let userMuted = false;

  let ramBase = -1;
  let spuMemBase = -1;
  let spuRingBases = [];
  let lastVoxRingBase = -1;
  let lastVoxNextOff = -1;
  let lastScanMs = 0;
  let sndDecoded = null;       // { buffer, looped, loopStartSec, loopEndSec }
  let bgmDecoded = null;       // Array of 12 decoded sample descriptors
  let bgmMeta = null;          // { nSmp, songLen, nPat, orders, smps, rowMap }

  // Active voices
  const bgmVoices = [null, null, null, null];
  const musicVoices = [];
  let sfxVoice = null;

  // State edge trackers
  let prevModActive = 0;
  let prevOrd = -1;
  let prevRow = -1;
  let prevMusicKey = "";
  let prevSfxKey = "";
  let running = false;
  let lastTickMs = 0;
  let stalledPaused = false;

  function pauseForStall() {
    if (stalledPaused) return;
    stalledPaused = true;
    stopVoice(sfxVoice, 0.005);
    sfxVoice = null;
    prevSfxKey = "";
    stopAllMusic();
    prevMusicKey = "";
    if (actx && actx.state === "running") {
      actx.suspend().catch(() => {});
    }
  }

  function resumeFromStall() {
    if (!stalledPaused) return;
    stalledPaused = false;
    if (actx && actx.state === "suspended" && !userMuted) {
      actx.resume().catch(() => {});
    }
  }

  document.addEventListener("visibilitychange", () => {
    if (document.hidden) pauseForStall();
    else resumeFromStall();
  });

  setInterval(() => {
    if (!running || !actx) return;
    if (document.hidden || (lastTickMs > 0 && performance.now() - lastTickMs > 260)) {
      pauseForStall();
    }
  }, 200);

  function ensureAudioContext() {
    if (actx) {
      if (actx.state === "suspended") {
        actx.resume().catch(() => {});
      }
      return actx;
    }
    const AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return null;
    actx = new AC();
    compressor = actx.createDynamicsCompressor();
    compressor.threshold.value = -6;
    compressor.knee.value = 12;
    compressor.ratio.value = 4;
    compressor.attack.value = 0.003;
    compressor.release.value = 0.12;

    masterGain = actx.createGain();
    masterGain.gain.value = 0.85;

    analyser = actx.createAnalyser();
    analyser.fftSize = 1024;
    analyserBuf = new Float32Array(1024);

    compressor.connect(masterGain);
    masterGain.connect(analyser);
    analyser.connect(actx.destination);

    if (actx.state === "suspended") {
      actx.resume().catch(() => {});
    }
    return actx;
  }

  function unlock() {
    ensureAudioContext();
  }
  window.addEventListener("pointerdown", unlock, true);
  window.addEventListener("keydown", unlock, true);
  window.addEventListener("click", unlock, true);

  function getHeapU8() {
    const emu = window.EJS_emulator;
    const mod = emu && emu.gameManager && emu.gameManager.Module;
    if (mod && mod.HEAPU8) return mod.HEAPU8;
    if (mod && mod.wasmMemory && mod.wasmMemory.buffer) {
      return new Uint8Array(mod.wasmMemory.buffer);
    }
    return null;
  }

  function locateRamBase(heap) {
    if (ramBase >= 0 && ramBase + OFF_INFER_LOG + ANCHOR_BYTES.length < heap.length) {
      let ok = true;
      for (let i = 0; i < ANCHOR_BYTES.length; i++) {
        if (heap[ramBase + OFF_INFER_LOG + i] !== ANCHOR_BYTES[i]) { ok = false; break; }
      }
      if (ok) return ramBase;
    }
    const first = ANCHOR_BYTES[0];
    const limit = Math.min(heap.length - ANCHOR_BYTES.length, 48 * 1024 * 1024);
    for (let p = OFF_INFER_LOG; p < limit; p++) {
      if (heap[p] !== first) continue;
      let match = true;
      for (let j = 1; j < ANCHOR_BYTES.length; j++) {
        if (heap[p + j] !== ANCHOR_BYTES[j]) { match = false; break; }
      }
      if (match) {
        ramBase = p - OFF_INFER_LOG;
        return ramBase;
      }
    }
    return -1;
  }

  function locateSpuMemBase(heap) {
    if (spuMemBase >= 0 && spuMemBase + 0x1B00 + BGM_SPU_SIG.length < heap.length) {
      let ok = true;
      for (let i = 0; i < BGM_SPU_SIG.length; i++) {
        if (heap[spuMemBase + 0x1B00 + i] !== BGM_SPU_SIG[i]) { ok = false; break; }
      }
      if (ok) return spuMemBase;
    }
    const limit = Math.min(heap.length - BGM_SPU_SIG.length, 48 * 1024 * 1024);
    for (let p = 0x1B00; p < limit; p++) {
      // Skip PS1 Main RAM itself
      if (ramBase >= 0 && p >= ramBase && p < ramBase + 0x200000) {
        p = ramBase + 0x200000 - 1;
        continue;
      }
      if (heap[p] !== 0x00 || heap[p + 1] !== 0x05 || heap[p + 16] !== 0x01 || heap[p + 20] !== 0xB1) {
        continue;
      }
      let match = true;
      for (let j = 0; j < BGM_SPU_SIG.length; j++) {
        if (heap[p + j] !== BGM_SPU_SIG[j]) { match = false; break; }
      }
      if (match) {
        spuMemBase = p - 0x1B00;
        // Detect the true 512 KiB SPU RAM base for pcsx_rearmed's sequential DMA4 ring:
        // If snd_data (2816 B = 0xB00) sits right before BGM.BIN at p - 0xB00, actual
        // spuMem starts at p - 0xB00 (spuAddr started at 0) or p - 0x1B10 (started at 0x1010).
        const cands = [];
        const addCand = (b) => {
          if (b >= 0 && b + 0x80000 <= heap.length && !cands.includes(b)) cands.push(b);
        };
        if (ramBase >= 0 && p >= 0x0B00) {
          let sndSeq = true;
          for (let k = 0; k < 32; k++) {
            if (heap[p - 0x0B00 + k] !== heap[ramBase + OFF_SND_DATA + k]) { sndSeq = false; break; }
          }
          if (sndSeq) addCand(p - 0x0B00);
        }
        addCand(spuMemBase);
        addCand(p - 0x0B00);
        addCand(p - 0x1B10);
        spuRingBases = cands;
        return spuMemBase;
      }
    }
    return -1;
  }

  function decodePs1Adpcm(heap, byteOffset, maxBlocks) {
    let s1 = 0;
    let s2 = 0;
    let loopStart = -1;
    let looped = false;
    const out = [];

    for (let blk = 0; blk < maxBlocks; blk++) {
      const base = byteOffset + blk * 16;
      if (base + 16 > heap.length) break;
      const hdr = heap[base];
      const flags = heap[base + 1];
      const shift = Math.min(hdr & 0x0F, 12);
      const filter = Math.min((hdr >> 4) & 0x0F, 4);
      const f0 = ADPCM_F0[filter];
      const f1 = ADPCM_F1[filter];

      if (flags & 0x04) {
        loopStart = out.length;
      }

      for (let i = 0; i < 14; i++) {
        const b = heap[base + 2 + i];
        for (let nib = 0; nib < 2; nib++) {
          let n = nib === 0 ? (b & 0x0F) : ((b >> 4) & 0x0F);
          if (n >= 8) n -= 16;
          let sample = (n << 12) >> shift;
          sample += (s1 * f0 + s2 * f1 + 32) >> 6;
          if (sample > 32767) sample = 32767;
          else if (sample < -32768) sample = -32768;
          s2 = s1;
          s1 = sample;
          out.push(sample / 32768);
        }
      }

      if (flags & 0x01) {
        if (flags & 0x02) looped = true;
        break;
      }
    }

    if (out.length === 0) return null;
    const pcm = new Float32Array(out);
    const buffer = actx.createBuffer(1, pcm.length, SPU_RATE);
    buffer.copyToChannel(pcm, 0);
    const isLooped = looped && loopStart >= 0 && loopStart < pcm.length - 1;
    return {
      buffer,
      looped: isLooped,
      loopStartSec: isLooped ? loopStart / SPU_RATE : 0,
      loopEndSec: pcm.length / SPU_RATE,
      numSamples: pcm.length,
    };
  }

  function parseBgmMetadata(heap, dv) {
    const nSmp = dv.getUint16(OFF_BGM_N_SMP, true);
    const songLen = dv.getUint16(OFF_BGM_SONG_LEN, true);
    const nPat = dv.getUint16(OFF_BGM_N_PAT, true);
    const nEff = dv.getUint16(OFF_BGM_N_EFF, true);
    const patBytes = dv.getUint16(OFF_BGM_PAT_BYTES, true);
    if (nSmp === 0 || nSmp > 16 || nPat === 0 || nPat > 32 || songLen === 0) return null;

    const smps = [];
    for (let i = 0; i < nSmp; i++) {
      const o = OFF_BGM_SMPS + i * 8;
      smps.push({
        spuAddr8: dv.getUint16(o + 0, true),
        nBlocks:  dv.getUint16(o + 2, true),
        vol:      heap[ramBase + o + 4],
        finetune: dv.getInt8(o + 5),
        looped:   heap[ramBase + o + 6],
        leadPad:  heap[ramBase + o + 7],
      });
    }

    const orders = new Uint8Array(songLen);
    for (let i = 0; i < songLen; i++) {
      orders[i] = heap[ramBase + OFF_BGM_ORDERS + i];
    }

    const effTbl = new Uint8Array(nEff * 2);
    for (let i = 0; i < nEff * 2; i++) {
      effTbl[i] = heap[ramBase + OFF_BGM_EFF_TBL + i];
    }

    const patOffs = new Uint16Array(nPat);
    for (let i = 0; i < nPat; i++) {
      patOffs[i] = dv.getUint16(OFF_BGM_PAT_OFFS + i * 2, true);
    }

    // Unpack all patterns once (mirrors sound.c mod_step_row exactly)
    const rowMap = new Array(nPat);
    for (let p = 0; p < nPat; p++) {
      const rows = new Array(64);
      let ptr = patOffs[p];
      let skip = 0;
      for (let r = 0; r < 64; r++) {
        const chEv = [
          { note: 0, smp: 0, eff: 0, prm: 0 },
          { note: 0, smp: 0, eff: 0, prm: 0 },
          { note: 0, smp: 0, eff: 0, prm: 0 },
          { note: 0, smp: 0, eff: 0, prm: 0 },
        ];
        if (skip > 0) {
          skip--;
        } else {
          while (ptr < patBytes) {
            const b = heap[ramBase + OFF_BGM_PAT_DATA + ptr++];
            if (b < 0x40) {
              skip = b;
              break;
            } else if (b < 0x80) {
              const ch = (b >> 4) & 3;
              const ei = b & 0x0F;
              if (ei < nEff) {
                chEv[ch].eff = effTbl[ei * 2];
                chEv[ch].prm = effTbl[ei * 2 + 1];
              }
            } else {
              const ch = (b >> 5) & 3;
              if ((b & 0x10) && ptr < patBytes) {
                chEv[ch].note = heap[ramBase + OFF_BGM_PAT_DATA + ptr++];
              }
              if ((b & 0x08) && ptr < patBytes) {
                chEv[ch].smp = heap[ramBase + OFF_BGM_PAT_DATA + ptr++];
              }
              if ((b & 0x04) && ptr < patBytes) {
                const ei = heap[ramBase + OFF_BGM_PAT_DATA + ptr++];
                if (ei < nEff) {
                  chEv[ch].eff = effTbl[ei * 2];
                  chEv[ch].prm = effTbl[ei * 2 + 1];
                }
              }
            }
          }
        }
        rows[r] = chEv;
      }
      rowMap[p] = rows;
    }

    return { nSmp, songLen, nPat, orders, smps, rowMap };
  }

  function modPeriodToRate(period) {
    let p = period;
    if (p < 113) p = 113;
    if (p > 1712) p = 1712;
    const spuPitch = Math.min(0x3FFF, Math.floor((329435 + (p >> 1)) / p));
    return spuPitch / 4096;
  }

  function composeHarmHz(style, f, pos) {
    if (f < 20) return 0;
    switch (style) {
      case 3: // BOSS
      case 6: // SAD
      case 10: // ADVENTURE
        return (pos & 1) ? Math.floor((f * 3) / 2) : Math.floor((f * 6) / 5);
      case 7: // SPOOKY
        return (pos & 1) ? Math.floor((f * 8) / 5) : Math.floor((f * 45) / 32);
      case 9: // SCIFI
        return (pos & 1) ? (f * 2) : Math.floor((f * 4) / 3);
      case 11: // JAZZ
        return (pos & 1) ? Math.floor((f * 6) / 5) : Math.floor((f * 9) / 5);
      default:
        return (pos & 1) ? Math.floor((f * 3) / 2) : Math.floor((f * 5) / 4);
    }
  }

  function stopVoice(v, releaseSec = 0.015) {
    if (!v || !actx) return;
    try {
      const now = actx.currentTime;
      if (v.env) {
        v.env.gain.cancelScheduledValues(now);
        v.env.gain.setValueAtTime(Math.max(0.0001, v.env.gain.value), now);
        v.env.gain.exponentialRampToValueAtTime(0.0001, now + releaseSec);
      }
      if (v.src) {
        v.src.stop(now + releaseSec + 0.01);
      }
    } catch (_) {}
  }

  function startBgmVoice(ch, smpIdx, period, vol64, fade, offsetSamples = 0) {
    if (!actx || !bgmDecoded || smpIdx < 1 || smpIdx > bgmDecoded.length) return;
    const desc = bgmDecoded[smpIdx - 1];
    if (!desc) return;

    stopVoice(bgmVoices[ch], 0.018);

    const now = actx.currentTime;
    const src = actx.createBufferSource();
    src._psxgptSpuNode = true;
    src.buffer = desc.buffer;
    src.playbackRate.setValueAtTime(modPeriodToRate(period), now);
    if (desc.looped) {
      src.loop = true;
      src.loopStart = desc.loopStartSec;
      src.loopEnd = desc.loopEndSec;
    }

    const env = actx.createGain();
    env.gain.setValueAtTime(1.0, now);

    // Stereo Amiga LRRL mixer (left + right separate gains into ChannelMerger)
    const gainL = actx.createGain();
    const gainR = actx.createGain();
    const merger = actx.createChannelMerger(2);

    const { l, r } = calcBgmStereoGain(ch, vol64, fade);
    gainL.gain.setValueAtTime(l, now);
    gainR.gain.setValueAtTime(r, now);

    src.connect(env);
    env.connect(gainL);
    env.connect(gainR);
    gainL.connect(merger, 0, 0);
    gainR.connect(merger, 0, 1);
    merger.connect(compressor);

    const startOffset = Math.min(
      Math.max(0, offsetSamples / SPU_RATE),
      Math.max(0, desc.loopEndSec - 0.005)
    );
    src.start(now, startOffset);

    const voiceObj = { src, env, gainL, gainR, smpIdx };
    src.onended = () => {
      if (bgmVoices[ch] === voiceObj) bgmVoices[ch] = null;
    };
    bgmVoices[ch] = voiceObj;
  }

  function calcBgmStereoGain(ch, vol64, fade) {
    const v = Math.max(0, Math.min(64, vol64));
    const f = Math.max(0, Math.min(16, fade));
    const mainV  = ((v * f * 34) >> 4) / 0x3FFF * MASTER_BOOST;
    const crossV = ((v * f * 15) >> 4) / 0x3FFF * MASTER_BOOST;
    return (ch === 0 || ch === 3)
      ? { l: mainV, r: crossV }
      : { l: crossV, r: mainV };
  }

  function stopAllBgm(releaseSec = 0.022) {
    for (let ch = 0; ch < 4; ch++) {
      if (bgmVoices[ch]) {
        stopVoice(bgmVoices[ch], releaseSec);
        bgmVoices[ch] = null;
      }
    }
  }

  function startSndTone(freqHz, vol16, attackSec = 0.003, decaySec = 0) {
    if (!actx || !sndDecoded || freqHz < 20) return null;
    const f = Math.min(3200, freqHz);
    const rate = (f * 200) / SPU_RATE;
    const gainVal = (vol16 / 0x3FFF) * MASTER_BOOST;
    const now = actx.currentTime;

    const src = actx.createBufferSource();
    src._psxgptSpuNode = true;
    src.buffer = sndDecoded.buffer;
    src.playbackRate.setValueAtTime(rate, now);
    if (sndDecoded.looped) {
      src.loop = true;
      src.loopStart = sndDecoded.loopStartSec;
      src.loopEnd = sndDecoded.loopEndSec;
    }

    const env = actx.createGain();
    if (attackSec > 0.004) {
      env.gain.setValueAtTime(0.0001, now);
      env.gain.linearRampToValueAtTime(gainVal, now + attackSec);
    } else {
      env.gain.setValueAtTime(gainVal, now);
    }
    if (decaySec > 0) {
      env.gain.setTargetAtTime(0.0001, now + Math.max(0.005, attackSec), decaySec);
    }

    src.connect(env);
    env.connect(compressor);
    src.start(now);
    return { src, env };
  }

  function stopAllMusic(releaseSec = 0.012) {
    while (musicVoices.length > 0) {
      stopVoice(musicVoices.pop(), releaseSec);
    }
  }

  function readModChan(heap, dv, ch) {
    const o = OFF_MOD_CH + ch * 12;
    return {
      period:  dv.getUint16(o + 0, true),
      sample:  heap[ramBase + o + 4],
      vol:     heap[ramBase + o + 5],
      eff:     heap[ramBase + o + 6],
      param:   heap[ramBase + o + 7],
      vibParam: heap[ramBase + o + 9],
      vibPos:  heap[ramBase + o + 10],
      lastOff: heap[ramBase + o + 11],
    };
  }

  function updateMasterGain() {
    if (!actx || !masterGain) return;
    const emu = window.EJS_emulator;
    const emuMuted = !!(emu && emu.muted);
    const emuVol = (emu && typeof emu.volume === "number") ? emu.volume : 0.75;
    const target = (nativeAudioDetected || userMuted || emuMuted) ? 0
      : Math.max(0, Math.min(1, emuVol)) * (micDuckActive ? 0.12 : 1.0);
    masterGain.gain.setTargetAtTime(target, actx.currentTime, 0.015);
  }

  function tick() {
    if (!running) return;
    requestAnimationFrame(tick);
    lastTickMs = performance.now();
    if (document.hidden) {
      pauseForStall();
      return;
    }
    if (stalledPaused) resumeFromStall();

    const heap = getHeapU8();
    if (!heap) return;

    const nowMs = performance.now();
    if (ramBase < 0) {
      if (nowMs - lastScanMs < 500) return;
      lastScanMs = nowMs;
      if (locateRamBase(heap) < 0) return;
    }

    const dv = new DataView(heap.buffer, heap.byteOffset + ramBase, 0x200000);
    const ready = dv.getInt32(OFF_READY, true);
    if (ready !== 1) return;

    // Wait for AudioContext to exist & be unlocked by a user gesture
    if (!actx || actx.state !== "running") return;

    updateMasterGain();
    if (nativeAudioDetected) {
      stopAllBgm(0.02);
      stopAllMusic(0.02);
      return;
    }

    // 1. Decode snd_data once directly from PS1 Main RAM
    if (!sndDecoded) {
      sndDecoded = decodePs1Adpcm(heap, ramBase + OFF_SND_DATA, SND_DATA_BLOCKS);
    }

    // 2. Decode BGM.BIN's 12 PS1 ADPCM instruments once from PS1 SPU RAM
    const bgmLoaded = dv.getInt32(OFF_BGM_LOADED, true);
    if (bgmLoaded === 1 && !bgmDecoded) {
      if (nowMs - lastScanMs > 400 || spuMemBase >= 0) {
        lastScanMs = nowMs;
        if (locateSpuMemBase(heap) >= 0) {
          bgmMeta = parseBgmMetadata(heap, dv);
          if (bgmMeta) {
            bgmDecoded = bgmMeta.smps.map((s) =>
              decodePs1Adpcm(heap, spuMemBase + (s.spuAddr8 * 8), s.nBlocks)
            );
          }
        }
      }
    }

    const bgmOn = dv.getInt32(OFF_BGM_ON, true) === 1;
    const sfxOn = dv.getInt32(OFF_SFX_ON, true) === 1;

    // 3. 4-Channel ProTracker MOD BGM ("the void", Voices 5..8) with smooth AI Voice ducking
    const modActive = dv.getInt32(OFF_MOD_ACTIVE, true) === 1;
    const rawFade   = heap[ramBase + OFF_MOD_FADE];
    const voxDuck   = heap[ramBase + OFF_VOX_DUCK] || 16;
    const modFade   = (rawFade * voxDuck) / 16;
    const modOrd    = heap[ramBase + OFF_MOD_ORD];
    const modRow    = heap[ramBase + OFF_MOD_ROW];

    if (modActive && bgmOn && bgmDecoded && bgmMeta) {
      if (!prevModActive) {
        // Re-entering BGM: resume active looped ambient pads (mirrors sound.c:955-971)
        prevOrd = modOrd;
        prevRow = modRow;
        for (let ch = 0; ch < 4; ch++) {
          const c = readModChan(heap, dv, ch);
          if (c.period > 0 && c.vol > 0 && c.sample >= 1 && c.sample <= bgmMeta.nSmp) {
            if (bgmMeta.smps[c.sample - 1].looped) {
              startBgmVoice(ch, c.sample, c.period, c.vol, modFade, 0);
            }
          }
        }
      } else if (modOrd !== prevOrd || modRow !== prevRow) {
        // Determine the row sound.c just triggered (it advances row/ord at end of mod_step_row)
        const execOrd = (prevOrd >= 0 && prevOrd < bgmMeta.songLen) ? prevOrd : modOrd;
        const execRow = (prevRow >= 0 && prevRow < 64) ? prevRow : ((modRow + 63) & 63);
        const pat = bgmMeta.orders[execOrd % bgmMeta.songLen] % bgmMeta.nPat;
        const rowEv = bgmMeta.rowMap[pat][execRow];

        for (let ch = 0; ch < 4; ch++) {
          const ev = rowEv[ch];
          const c = readModChan(heap, dv, ch);
          const isPorta = (ev.eff === 3 || ev.eff === 5);
          if (ev.note > 0 && !isPorta && c.sample >= 1 && c.sample <= bgmMeta.nSmp && c.period > 0) {
            let offSamples = 0;
            if (ev.eff === 9) {
              offSamples = c.lastOff * 256 + bgmMeta.smps[c.sample - 1].leadPad;
            }
            startBgmVoice(ch, c.sample, c.period, c.vol, modFade, offSamples);
          }
        }
        prevOrd = modOrd;
        prevRow = modRow;
      }

      // Live pitch (vibrato/porta) + stereo volume + silky fade tracking every frame
      const now = actx.currentTime;
      for (let ch = 0; ch < 4; ch++) {
        const v = bgmVoices[ch];
        if (!v) continue;
        const c = readModChan(heap, dv, ch);
        if (c.period > 0) {
          let effPeriod = c.period;
          if (c.eff === 4 || c.eff === 6) {
            const dep = c.vibParam & 0x0F;
            const delta = (PT_SINE[c.vibPos & 31] * dep) >> 7;
            effPeriod = (c.vibPos & 32) ? (effPeriod - delta) : (effPeriod + delta);
          }
          v.src.playbackRate.setTargetAtTime(modPeriodToRate(effPeriod), now, 0.008);
          const { l, r } = calcBgmStereoGain(ch, c.vol, modFade);
          v.gainL.gain.setTargetAtTime(l, now, 0.01);
          v.gainR.gain.setTargetAtTime(r, now, 0.01);
        }
      }
      prevModActive = 1;
    } else if (prevModActive) {
      stopAllBgm(0.025);
      prevModActive = 0;
      prevOrd = -1;
      prevRow = -1;
    }

    // 4. 4-Channel E02_COMPOSER / 21K Motifs / Jukebox (Voices 0, 2, 3, 4)
    const playing   = dv.getInt32(OFF_PLAYING, true) === 1;
    const playDelay = dv.getInt32(OFF_PLAY_DELAY, true);
    const gapFrame  = dv.getInt32(OFF_GAP_FRAME, true);
    const seqPos    = dv.getInt32(OFF_SEQ_POS, true);
    const seqLen    = dv.getInt32(OFF_SEQ_LEN, true);
    const nextFrame = dv.getUint32(OFF_NEXT_FRAME, true);
    const playStyle = dv.getInt32(OFF_PLAY_STYLE, true);

    if (playing && sfxOn && playDelay === 0 && gapFrame === 0 && seqPos >= 0 && seqPos < seqLen && seqPos < 16) {
      const mKey = `${seqPos}:${nextFrame}:${playStyle}`;
      if (mKey !== prevMusicKey) {
        prevMusicKey = mKey;
        stopAllMusic(0.01);
        const f = dv.getUint16(OFF_SEQ_FREQ + seqPos * 2, true);
        if (f >= 20) {
          const fc = Math.min(3200, f);
          // Voice 0: Lead
          const v0 = startSndTone(fc, 0x1500, 0.003, 0);
          if (v0) musicVoices.push(v0);

          if (playStyle >= 0) {
            // Voice 2: Harmony
            const fh = composeHarmHz(playStyle, fc, seqPos);
            if (fh >= 20) {
              const v2 = startSndTone(fh, 0x0900, 0.018, 0);
              if (v2) musicVoices.push(v2);
            }
            // Voice 3: Bass on even steps
            if ((seqPos & 1) === 0) {
              let fb = fc >> 1;
              if (fb < 65) fb = fb << 1;
              const v3 = startSndTone(fb, 0x0C80, 0.010, 0);
              if (v3) musicVoices.push(v3);
            }
            // Voice 4: Percussion (except lullaby=4 and sad=6)
            if (playStyle !== 4 && playStyle !== 6) {
              if (playStyle === 3 || playStyle === 8 || (seqPos & 1) === 0) {
                const fp = (seqPos & 1) ? 1480 : 196;
                const v4 = startSndTone(fp, 0x0680, 0.002, 0.045);
                if (v4) musicVoices.push(v4);
              }
            }
          }
        }
      }
    } else if (prevMusicKey !== "") {
      stopAllMusic(0.012);
      prevMusicKey = "";
    }

    // 5. Tactile UI SFX (Voice 1: boot chime, key clicks, token ticker, chimes)
    const sfxPlaying = dv.getInt32(OFF_SFX_PLAYING, true) === 1;
    const sfxPos     = dv.getInt32(OFF_SFX_POS, true);
    const sfxLen     = dv.getInt32(OFF_SFX_LEN, true);
    const sfxNext    = dv.getUint32(OFF_SFX_NEXT, true);

    if (sfxPlaying && sfxOn && sfxPos >= 0 && sfxPos < sfxLen && sfxPos < 4) {
      const sKey = `${sfxPos}:${sfxNext}`;
      if (sKey !== prevSfxKey) {
        prevSfxKey = sKey;
        stopVoice(sfxVoice, 0.005);
        sfxVoice = null;
        const sf = dv.getUint16(OFF_SFX_FREQ + sfxPos * 2, true);
        const sd = dv.getUint16(OFF_SFX_DUR + sfxPos * 2, true);
        if (sf >= 20) {
          const vol = (sd <= 1 || (sf === 740 && sd === 2)) ? 0x0780 : 0x0D00;
          sfxVoice = startSndTone(sf, vol, 0.002, 0);
        }
      }
    } else if (prevSfxKey !== "") {
      stopVoice(sfxVoice, 0.008);
      sfxVoice = null;
      prevSfxKey = "";
    }

    // 6. On-PS1 Live Coarticulating Klatt/DECtalk + SAM Speech Synthesizer (Voices 9 & 11)
    // Decodes the SINGLE continuous PS1 4-bit ADPCM buffer written by PS1 CPU via DMA4!
    // Fast-path reads SPU 0x0B200 directly; if EmulatorJS pcsx_rearmed's SPU DMA4 appended
    // sequentially in its 512 KiB SPU RAM ring instead of resetting H_SPUaddr, locates the
    // exact full-utterance CRC-verified clip inside that 512 KiB ring in < 0.2 ms!
    const voxSpeaking = dv.getInt32(OFF_VOX_SPEAKING, true) === 1;
    const voxSeq      = dv.getUint32(OFF_VOX_SEQ, true);
    const voxBlocks   = dv.getUint32(OFF_VOX_BLOCKS, true);
    const voxCrc      = dv.getUint32(OFF_VOX_CRC, true);
    const voxSigOff   = dv.getUint32(OFF_VOX_SIG_OFF, true);
    const voxEcho     = dv.getInt32(OFF_VOX_ECHO, true);
    const voxPitch    = dv.getUint16(OFF_VOX_PITCH, true) || 0x0400;

    function cancelScheduledSpeech() {
      for (const n of voxScheduled) stopVoice(n, 0.015);
      voxScheduled = [];
    }

    function matchVoxCrcRing(ringBase, startOff, nBlocks, targetCrc) {
      let h = 2166136261 >>> 0;
      const totalBytes = nBlocks * 16;
      for (let i = 0; i < totalBytes; i += 16) {
        const b = (startOff + i) & 0x7FFFF;
        h = Math.imul((h ^ heap[ringBase + b]) >>> 0, 16777619) >>> 0;
        h = Math.imul((h ^ heap[ringBase + ((b + 1) & 0x7FFFF)]) >>> 0, 16777619) >>> 0;
        h = Math.imul((h ^ heap[ringBase + ((b + 4) & 0x7FFFF)]) >>> 0, 16777619) >>> 0;
        h = Math.imul((h ^ heap[ringBase + ((b + 12) & 0x7FFFF)]) >>> 0, 16777619) >>> 0;
      }
      return h === targetCrc;
    }

    function matchVoxSigRing(ringBase, startOff, sigOff, s0, s1, s2, s3, s4, s5, s6, s7) {
      const p = (startOff + sigOff) & 0x7FFFF;
      return heap[ringBase + p] === s0 &&
             heap[ringBase + ((p + 1) & 0x7FFFF)] === s1 &&
             heap[ringBase + ((p + 2) & 0x7FFFF)] === s2 &&
             heap[ringBase + ((p + 3) & 0x7FFFF)] === s3 &&
             heap[ringBase + ((p + 4) & 0x7FFFF)] === s4 &&
             heap[ringBase + ((p + 5) & 0x7FFFF)] === s5 &&
             heap[ringBase + ((p + 6) & 0x7FFFF)] === s6 &&
             heap[ringBase + ((p + 7) & 0x7FFFF)] === s7;
    }

    function locateVoxBuffer() {
      const s0 = heap[ramBase + OFF_VOX_SIG + 0];
      const s1 = heap[ramBase + OFF_VOX_SIG + 1];
      const s2 = heap[ramBase + OFF_VOX_SIG + 2];
      const s3 = heap[ramBase + OFF_VOX_SIG + 3];
      const s4 = heap[ramBase + OFF_VOX_SIG + 4];
      const s5 = heap[ramBase + OFF_VOX_SIG + 5];
      const s6 = heap[ramBase + OFF_VOX_SIG + 6];
      const s7 = heap[ramBase + OFF_VOX_SIG + 7];

      // 1. Direct PS1 hardware path (SPU 0x0B200)
      if (spuMemBase >= 0 && spuMemBase + 0x80000 <= heap.length &&
          matchVoxSigRing(spuMemBase, VOICE_SPU_BASE, voxSigOff, s0, s1, s2, s3, s4, s5, s6, s7) &&
          matchVoxCrcRing(spuMemBase, VOICE_SPU_BASE, voxBlocks, voxCrc)) {
        return { ringBase: spuMemBase, startOff: VOICE_SPU_BASE, mode: "direct" };
      }

      // 2. O(1) hint: right where previous pcsx_rearmed sequential DMA4 ended
      if (lastVoxRingBase >= 0 && lastVoxNextOff >= 0 &&
          matchVoxSigRing(lastVoxRingBase, lastVoxNextOff, voxSigOff, s0, s1, s2, s3, s4, s5, s6, s7) &&
          matchVoxCrcRing(lastVoxRingBase, lastVoxNextOff, voxBlocks, voxCrc)) {
        return { ringBase: lastVoxRingBase, startOff: lastVoxNextOff, mode: "hint" };
      }

      // 3. Fast O(512 KiB / 16) scan inside pcsx_rearmed's 512 KiB SPU RAM ring (< 0.2 ms!)
      for (const rb of spuRingBases) {
        if (rb < 0 || rb + 0x80000 > heap.length) continue;
        for (let off = 0; off < 0x80000; off += 16) {
          const sp = (off + voxSigOff) & 0x7FFFF;
          if (heap[rb + sp] !== s0) continue;
          if (heap[rb + ((sp + 1) & 0x7FFFF)] !== s1) continue;
          if (heap[rb + ((sp + 2) & 0x7FFFF)] !== s2) continue;
          if (heap[rb + ((sp + 3) & 0x7FFFF)] !== s3) continue;
          if (!matchVoxSigRing(rb, off, voxSigOff, s0, s1, s2, s3, s4, s5, s6, s7)) continue;
          if (matchVoxCrcRing(rb, off, voxBlocks, voxCrc)) {
            return { ringBase: rb, startOff: off, mode: "ring" };
          }
        }
      }
      return null;
    }

    if (voxSpeaking && spuMemBase >= 0 && voxBlocks > 0 && voxBlocks <= 5340) {
      if (!prevVoxSpeaking || voxSeq !== lastVoxSeq) {
        cancelScheduledSpeech();
        lastVoxSeq = voxSeq;
        const hit = locateVoxBuffer();
        let dec = null;
        if (hit) {
          const totalBytes = voxBlocks * 16;
          const aligned64 = (totalBytes + 63) & ~63;
          lastVoxRingBase = hit.ringBase;
          lastVoxNextOff = (hit.startOff + aligned64) & 0x7FFFF;
          if (hit.startOff + totalBytes <= 0x80000) {
            dec = decodePs1Adpcm(heap, hit.ringBase + hit.startOff, voxBlocks);
          } else {
            const raw = new Uint8Array(totalBytes);
            for (let i = 0; i < totalBytes; i++) {
              raw[i] = heap[hit.ringBase + ((hit.startOff + i) & 0x7FFFF)];
            }
            dec = decodePs1Adpcm(raw, 0, voxBlocks);
          }
        }
        if (dec && dec.buffer) {
          const t0 = actx.currentTime + 0.008;
          const rate = voxPitch / 4096;
          const playSrc = (delaySec, gainVal, playRate) => {
            const src = actx.createBufferSource();
            src._psxgptSpuNode = true;
            src.buffer = dec.buffer;
            src.playbackRate.setValueAtTime(playRate, t0 + delaySec);
            const env = actx.createGain();
            env.gain.setValueAtTime(gainVal, t0 + delaySec);
            src.connect(env);
            env.connect(masterGain);
            src.start(t0 + delaySec);
            voxScheduled.push({ src, env });
          };
          playSrc(0, 0.90, rate);
          if (voxEcho === 1) {
            playSrc(0.066, 0.22, rate);
          } else if (voxEcho === 2) {
            playSrc(0.016, 0.44, Math.max(0.05, (voxPitch - 0x001C) / 4096));
          }
        }
      }
      prevVoxSpeaking = true;
    } else if (prevVoxSpeaking) {
      cancelScheduledSpeech();
      prevVoxSpeaking = false;
    }
  }

  function start() {
    if (running) return;
    running = true;
    requestAnimationFrame(tick);
  }

  function getPeak() {
    if (!analyser || !analyserBuf) return 0;
    analyser.getFloatTimeDomainData(analyserBuf);
    let peak = 0;
    for (let i = 0; i < analyserBuf.length; i++) {
      const a = Math.abs(analyserBuf[i]);
      if (a > peak) peak = a;
    }
    return Number(peak.toFixed(5));
  }

  window.PSXGPT_SPU_AUDIO = {
    start,
    unlock,
    setMuted(m) { userMuted = !!m; updateMasterGain(); },
    isMuted() { return userMuted; },
    setMicDuck(on) { micDuckActive = !!on; updateMasterGain(); },
    getPeak,
    getRamBase() { return ramBase; },
    getHeapU8,
    getSndDecoded() { return sndDecoded; },
    getAudioContext() { return ensureAudioContext(); },
    composeHarmHz,
    getState() {
      return {
        running,
        ctxState: actx ? actx.state : "none",
        ramBase,
        spuMemBase,
        sndDecoded: !!sndDecoded,
        bgmSamplesDecoded: bgmDecoded ? bgmDecoded.filter(Boolean).length : 0,
        activeBgmVoices: bgmVoices.filter(Boolean).length,
        activeMusicVoices: musicVoices.length,
        sfxActive: !!sfxVoice,
        nativeAudioDetected,
        muted: userMuted,
        peak: getPeak(),
      };
    },
  };
})();
