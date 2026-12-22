/* PSXGPT 4.0 — Opt-In EmulatorJS PNET RAM Mailbox Online Tools Bridge
 *
 * Strictly OFF by default. Zero Cloud LLMs: all language generation stays 100%
 * inside PSXGPT's PlayStation 1 int8 transformer. When the user enables BOTH
 * "Web RAG: On" in the browser header AND "Online Search: ON" inside PSXGPT
 * Settings, this script services g_psxgpt_net_mailbox (magic 'PNET') directly
 * inside EmulatorJS's live 2 MiB PS1 Main RAM (Module.HEAPU8):
 *   - cmd=4 (PING) -> writes "PONG" + cmd=2 (RESP_OK) -> PS1 header turns green [NET]
 *   - cmd=1 (REQ)  -> fetches keyless public factual APIs (local /api/search if running
 *                     preview server, else pure browser-native CORS APIs for GitHub Pages!)
 *   - cmd=5 (NEXT) -> serves next <=460B sentence-complete page ("more")
 */
(() => {
  "use strict";

  // PSXGPT 4.1 PS1 Main RAM symbol offsets (psxgpt_chat.elf, _end=0x801F3ED8)
  const OFF_NET_MAILBOX = 0x04C768;
  const OFF_NET_STATUS  = 0x04CC68;
  const NET_MAGIC       = 0x54454E50; // 'PNET'
  const CMD_IDLE        = 0;
  const CMD_REQ         = 1;
  const CMD_RESP_OK     = 2;
  const CMD_RESP_ERR    = 3;
  const CMD_PING        = 4;
  const CMD_NEXT        = 5;
  const MAX_CHUNK       = 460;

  // Single-Switch UX: Bridge sits silently ready like an attached ESP32 adapter,
  // making ZERO network requests until the user toggles Online Search ON inside PSXGPT!
  const statusEl = document.getElementById("webRagStatus");
  let inFlight = false;
  let lastSeq = -1;
  let lastNetSt = -1;
  let pendingPages = [];

  function syncStatusPill(nst) {
    if (!statusEl || nst === lastNetSt) return;
    lastNetSt = nst;
    if (nst === 1) {
      statusEl.textContent = "Web: Live";
      statusEl.style.color = "#6ee7b7";
    } else if (nst === 2) {
      statusEl.textContent = "Web: Searching";
      statusEl.style.color = "#67e8f9";
    } else {
      statusEl.textContent = "Web: Off";
      statusEl.style.color = "";
    }
  }

  // ---------- Clean ASCII + Sentence Pagination ----------

  function sanitizeAscii(text) {
    let s = (text || "").normalize("NFKD").replace(/[\u0300-\u036f]/g, "");
    s = s.replace(/<[^>]+>/g, " ");
    s = s.replace(/https?:\/\/\S+|www\.\S+/gi, "");
    s = s.replace(/\b[a-z0-9-]+(?:\.[a-z0-9-]+)*\.(?:com|org|net|co\.uk|gov|edu|io|tv|news)\b/gi, "");
    s = s.replace(/[^\x20-\x7e]/g, " ").replace(/\s+/g, " ").trim();
    return s;
  }

  function paginateAscii(text) {
    let clean = sanitizeAscii(text);
    if (!clean) return [];
    const pages = [];
    const suffix = ' (say "more")';
    while (clean && pages.length < 5) {
      if (clean.length <= MAX_CHUNK) {
        pages.push(clean);
        break;
      }
      const limit = MAX_CHUNK - suffix.length;
      const head = clean.slice(0, limit);
      let cut = -1;
      for (const sep of [". ", "! ", "? "]) {
        const idx = head.lastIndexOf(sep);
        if (idx >= Math.floor(limit * 0.45) && idx + 1 > cut) cut = idx + 1;
      }
      if (cut < 0) {
        const sp = head.lastIndexOf(" ");
        cut = sp >= Math.floor(limit * 0.5) ? sp : limit;
      }
      let chunk = clean.slice(0, cut).trim();
      let rest = clean.slice(cut).trim();
      if (!/[.!?]$/.test(chunk)) chunk += ".";
      pages.push(rest ? chunk + suffix : chunk);
      clean = rest;
    }
    return pages;
  }

  const STOPWORDS = new Set([
    "what","who","where","when","why","how","is","are","was","were","the","a","an",
    "of","in","on","at","to","for","with","about","tell","me","give","explain",
    "define","recipe","make","cook","bake","show","series","tv","book","wrote",
    "weather","forecast","today","tomorrow","latest","current","news","score",
    "last","play","played","match","game","did","do","does","still","alive","dead",
    "things","stuff","places","ways","anymore","really","good","best",
  ]);

  function isRelevant(query, ...texts) {
    const qToks = (query.toLowerCase().match(/[a-z0-9]{3,}/g) || []).filter((w) => !STOPWORDS.has(w));
    if (!qToks.length) return true;
    const hay = texts.join(" ").toLowerCase();
    const hits = qToks.filter((w) => hay.includes(w) || (w.length >= 5 && hay.includes(w.slice(0, -1)))).length;
    return qToks.length <= 2 ? hits >= 1 : hits >= Math.min(2, qToks.length);
  }

  async function fetchJson(url, timeoutMs = 4500) {
    const ctrl = new AbortController();
    const tid = setTimeout(() => ctrl.abort(), timeoutMs);
    try {
      const r = await fetch(url, { signal: ctrl.signal });
      if (!r.ok) return null;
      return await r.json();
    } catch {
      return null;
    } finally {
      clearTimeout(tid);
    }
  }

  // ---------- Pure Browser-Native CORS Providers (Works on Static GitHub Pages!) ----------

  const WMO = {
    0:"clear sky",1:"mostly clear",2:"partly cloudy",3:"overcast",45:"foggy",
    51:"light drizzle",53:"drizzle",61:"light rain",63:"rain",65:"heavy rain",
    71:"light snow",73:"snow",80:"rain showers",95:"thunderstorm",
  };

  const ISO_ALIASES = { uk: "GB", usa: "US", uae: "AE" };
  const TZ_OFFSETS = {
    utc: [0, "UTC"], gmt: [0, "GMT"], bst: [1, "BST"], cet: [1, "CET"], cest: [2, "CEST"],
    est: [-5, "EST"], edt: [-4, "EDT"], cst: [-6, "CST"], mst: [-7, "MST"],
    pst: [-8, "PST"], pdt: [-7, "PDT"], jst: [9, "JST"], kst: [9, "KST"], aest: [10, "AEST"],
  };

  async function geocodePlaceUniversal(rawPlace) {
    const place = (rawPlace || "").replace(/\b(?:today|now|right now|tomorrow|currently|like|this week|the|please)\b/gi, "").replace(/[?.,]+$/g, "").trim();
    if (!place || /\b(?:mars|moon|jupiter|saturn|venus|pluto|space)\b/i.test(place)) return null;
    const g1 = await fetchJson(`https://geocoding-api.open-meteo.com/v1/search?name=${encodeURIComponent(place)}&count=5&language=en&format=json`);
    if (g1 && g1.results && g1.results[0] && isRelevant(place, g1.results[0].name || "", g1.results[0].country || "")) {
      return g1.results[0];
    }
    const parts = place.split(/\s+/).map((p) => p.replace(/^[,.]+|[,.]+$/g, "")).filter(Boolean);
    for (const splitN of [1, 2]) {
      if (parts.length <= splitN) break;
      const city = parts.slice(0, -splitN).join(" ");
      const region = parts.slice(-splitN).join(" ").toLowerCase();
      const regionCC = ISO_ALIASES[region] || (region.length === 2 ? region.toUpperCase() : "");
      const g2 = await fetchJson(`https://geocoding-api.open-meteo.com/v1/search?name=${encodeURIComponent(city)}&count=10&language=en&format=json`);
      for (const cand of (g2 && g2.results) || []) {
        const cc = (cand.country_code || "").toUpperCase();
        const cn = (cand.country || "").toLowerCase();
        const adm = (cand.admin1 || "").toLowerCase();
        if ((regionCC && cc === regionCC) || cn.includes(region) || adm.includes(region)) {
          if (isRelevant(city, cand.name || "", cand.country || "")) return cand;
        }
      }
    }
    return null;
  }

  async function browserResolvePages(query) {
    const q = query.trim();
    const ql = q.toLowerCase().replace(/[?!.'"]+$/g, "").trim();
    if (ql.length < 3 || /^(?:hi|hey|hello|yo|more|what|who is it(?: now)?|who is president)$/.test(ql)) return [];

    // 0) Live Clock & World Time (works for ANY city/timezone worldwide, any phrasing!)
    const isTimeQ =
      /\b(?:what(?:'s| is)?\s+(?:the\s+)?(?:current\s+|local\s+)?time|what\s+time\s+is\s+it|current\s+time|local\s+time)\b/.test(ql) ||
      /^time\s+(?:in|at)\s+[a-z0-9 .,'-]{2,36}$/.test(ql) ||
      /^[a-z][a-z .,'-]{1,28}\s+time$/.test(ql);
    if (isTimeQ && !/\b(?:long|take|travel|flight|drive|cook|bake)\b/.test(ql)) {
      const now = new Date();
      const pad2 = (n) => String(n).padStart(2, "0");
      const tm = ql.match(/\b(?:in|at)\s+([a-z0-9 .,'-]{2,40})$/);
      const tr = !tm && ql.match(/^([a-z][a-z .,'-]{1,28})\s+time$/);
      let target = (tm && tm[1]) || (tr && tr[1]) || "";
      target = target.replace(/\s+(?:right\s+now|now|today|currently)\b.*$/i, "").trim();
      if (target) {
        if (TZ_OFFSETS[target]) {
          const [hrs, lbl] = TZ_OFFSETS[target];
          const dt = new Date(now.getTime() + hrs * 3600000);
          return paginateAscii(`Current time in ${lbl}: ${pad2(dt.getUTCHours())}:${pad2(dt.getUTCMinutes())} (${dt.toUTCString().slice(0, 16)}).`);
        }
        const loc = await geocodePlaceUniversal(target);
        if (loc) {
          const w = await fetchJson(`https://api.open-meteo.com/v1/forecast?latitude=${loc.latitude}&longitude=${loc.longitude}&current=temperature_2m&timezone=auto`);
          if (w && typeof w.utc_offset_seconds === "number") {
            const dt = new Date(now.getTime() + w.utc_offset_seconds * 1000);
            const place = loc.country ? `${loc.name}, ${loc.country}` : loc.name;
            return paginateAscii(`Current time in ${place}: ${pad2(dt.getUTCHours())}:${pad2(dt.getUTCMinutes())} ${w.timezone_abbreviation || ""} (${dt.toUTCString().slice(0, 16)}).`);
          }
        }
        if (tr) return []; // Don't treat "having a good time" / "bed time" as local clock!
      }
      return paginateAscii(`Current time: ${pad2(now.getHours())}:${pad2(now.getMinutes())} local / ${pad2(now.getUTCHours())}:${pad2(now.getUTCMinutes())} UTC (${now.toUTCString().slice(0, 16)}).`);
    }

    // 1) Weather (Open-Meteo — universal across all 195+ countries; supports any word order, today/tomorrow/5-day!)
    if (/\b(?:weather|forecast|temperature|raining|snowing|umbrella|degrees|outside|how\s+(?:cold|hot|warm))\b/.test(ql)) {
      let rawPlace = "";
      const mIn = q.match(/(?:weather|forecast|temperature|cold|hot|warm|raining|snowing|umbrella|degrees|outside)\s+(?:is\s+it\s+|like\s+|it\s+is\s+)?(?:tomorrow\s+|today\s+|this\s+week\s+|next\s+week\s+)?(?:in|for|at|on)\s+([A-Za-z0-9\s.,'-]{2,56})/i);
      const mIs = !mIn && q.match(/how\s+(?:cold|hot|warm)\s+is\s+(?:it\s+in\s+)?([A-Za-z0-9\s.,'-]{2,44})/i);
      const mRev = !mIn && !mIs && q.match(/^(?!weather\b|forecast\b|temperature\b)([A-Za-z][A-Za-z\s.,'-]{1,36}?)\s+(?:weather|forecast|temperature)\b/i);
      const mFc = !mIn && !mIs && !mRev && q.match(/(?:weather\s+forecast|forecast|weather)\s+([A-Za-z][A-Za-z0-9\s.,'-]{1,40})/i);
      rawPlace = (mIn && mIn[1]) || (mIs && mIs[1]) || (mRev && mRev[1]) || (mFc && mFc[1]) || "";
      rawPlace = rawPlace
        .replace(/^(?:the\s+|like\s+|in\s+|for\s+|at\s+)/i, "")
        .replace(/\s+(?:for\s+(?:the\s+)?next\s+week|for\s+this\s+week|this\s+weekend|next\s+week|this\s+week|tomorrow|today|tonight|right\s+now|now)\b.*$/i, "")
        .replace(/[?!.,'"]+$/g, "")
        .trim();
      const loc = rawPlace ? await geocodePlaceUniversal(rawPlace) : null;
      if (!loc) return [];
      const place = loc.country ? `${loc.name}, ${loc.country}` : loc.name;
      if (/\b(?:next\s+week|this\s+week|this\s+weekend|week|5[\s-]?day|7[\s-]?day)\b/.test(ql)) {
        const w = await fetchJson(`https://api.open-meteo.com/v1/forecast?latitude=${loc.latitude}&longitude=${loc.longitude}&daily=temperature_2m_max,temperature_2m_min,weather_code,precipitation_probability_max&forecast_days=5&timezone=auto`);
        const d = w && w.daily;
        if (d && d.time && d.time.length >= 3) {
          const days = d.time.slice(0, 5).map((dt, i) => `${dt.slice(5)}: ${WMO[d.weather_code[i]] || "mixed"} ${d.temperature_2m_min[i]}-${d.temperature_2m_max[i]}C (${d.precipitation_probability_max[i]}% rain)`);
          return paginateAscii(`5-day forecast for ${place}: ${days.join("; ")}.`);
        }
      } else if (ql.includes("tomorrow")) {
        const w = await fetchJson(`https://api.open-meteo.com/v1/forecast?latitude=${loc.latitude}&longitude=${loc.longitude}&daily=temperature_2m_max,temperature_2m_min,weather_code,precipitation_probability_max&forecast_days=2&timezone=auto`);
        const d = w && w.daily;
        if (d && d.temperature_2m_max && d.temperature_2m_max.length >= 2) {
          const cond = WMO[d.weather_code[1]] || "mixed conditions";
          return paginateAscii(`Tomorrow's forecast for ${place}: ${cond}, high ${d.temperature_2m_max[1]} C / low ${d.temperature_2m_min[1]} C, rain chance ${d.precipitation_probability_max[1]}%.`);
        }
      } else {
        const w = await fetchJson(`https://api.open-meteo.com/v1/forecast?latitude=${loc.latitude}&longitude=${loc.longitude}&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m`);
        const c = w && w.current;
        if (c && c.temperature_2m != null) {
          const cond = WMO[c.weather_code] || "mixed conditions";
          const tf = ((c.temperature_2m * 9) / 5 + 32).toFixed(1);
          return paginateAscii(`Live weather in ${place}: ${cond}, ${c.temperature_2m} C (${tf} F), humidity ${c.relative_humidity_2m}%, wind ${c.wind_speed_10m} km/h.`);
        }
      }
      return [];
    }

    // 2) Currency (Open Exchange Rate — CORS enabled; supports £/$/€, ISO codes, & multi-word names!)
    const curNorm = q
      .replace(/\u00a3\s*(\d+(?:\.\d+)?)/g, "$1 GBP")
      .replace(/\$\s*(\d+(?:\.\d+)?)/g, "$1 USD")
      .replace(/\u20ac\s*(\d+(?:\.\d+)?)/g, "$1 EUR")
      .replace(/\u00a5\s*(\d+(?:\.\d+)?)/g, "$1 JPY")
      .replace(/\bcanadian\s+dollars?\b/gi, "CAD")
      .replace(/\baustralian\s+dollars?\b/gi, "AUD")
      .replace(/\bnew\s+zealand\s+dollars?\b/gi, "NZD")
      .replace(/\bhong\s+kong\s+dollars?\b/gi, "HKD")
      .replace(/\bsingapore\s+dollars?\b/gi, "SGD")
      .replace(/\b(?:indian\s+)?rupees?\b/gi, "INR")
      .replace(/\bswiss\s+francs?\b/gi, "CHF")
      .replace(/\b(?:chinese\s+)?yuan\b/gi, "CNY")
      .replace(/\b(?:mexican\s+)?pesos?\b/gi, "MXN")
      .replace(/\b(?:brazilian\s+)?reals?\b/gi, "BRL")
      .replace(/\b(?:korean\s+)?won\b/gi, "KRW")
      .replace(/\b(?:us\s+)?dollars?\b/gi, "USD")
      .replace(/\b(?:british\s+|uk\s+)?(?:pounds?|quid|sterling)\b/gi, "GBP")
      .replace(/\beuros?\b/gi, "EUR")
      .replace(/\byen\b/gi, "JPY");
    const cm = curNorm.match(/(\d+(?:\.\d+)?)?\s*\b(USD|GBP|EUR|JPY|CAD|AUD|NZD|HKD|SGD|CHF|CNY|INR|MXN|BRL|KRW)\b\s+(?:to|in|into|=)\s+\b(USD|GBP|EUR|JPY|CAD|AUD|NZD|HKD|SGD|CHF|CNY|INR|MXN|BRL|KRW)\b/i);
    if (cm) {
      const amt = cm[1] ? parseFloat(cm[1]) : 1, src = cm[2].toUpperCase(), dst = cm[3].toUpperCase();
      const d = await fetchJson(`https://open.er-api.com/v6/latest/${src}`);
      if (d && d.rates && d.rates[dst]) {
        const conv = (amt * d.rates[dst]).toFixed(2);
        return paginateAscii(`Live exchange rate: ${amt} ${src} = ${conv} ${dst} (1 ${src} = ${d.rates[dst].toFixed(4)} ${dst}).`);
      }
    }

    // 3) Crypto (Coinbase — CORS enabled)
    if (/\b(?:price|worth|bitcoin|btc|ethereum|eth|solana|dogecoin)\b/.test(ql)) {
      const coins = [["bitcoin","BTC"],["btc","BTC"],["ethereum","ETH"],["eth","ETH"],["solana","SOL"],["dogecoin","DOGE"]];
      for (const [k, sym] of coins) {
        if (ql.includes(k)) {
          const d = await fetchJson(`https://api.coinbase.com/v2/prices/${sym}-USD/spot`);
          if (d && d.data && d.data.amount) {
            return paginateAscii(`Live ${sym} spot price: $${parseFloat(d.data.amount).toLocaleString("en-US", { maximumFractionDigits: 2 })} USD (Coinbase).`);
          }
        }
      }
    }

    // 4) Dictionary (Free Dictionary API — CORS enabled; handles polite prefixes & quoted words)
    const dClean = q.replace(/^(?:please\s+|can you\s+|could you\s+|what(?:'s| is)\s+the\s+)/i, "").trim();
    const dm = dClean.match(/^(?:define|definition of|meaning of|what does)\s+(?:the word\s+)?['"]?([A-Za-z-]{2,28})['"]?(?:\s+mean)?[?!.]*$/i);
    if (dm) {
      const w = dm[1].toLowerCase();
      const d = await fetchJson(`https://api.dictionaryapi.dev/api/v2/entries/en/${encodeURIComponent(w)}`);
      if (Array.isArray(d) && d[0] && d[0].meanings && d[0].meanings[0]) {
        const m0 = d[0].meanings[0];
        const def = m0.definitions && m0.definitions[0] && m0.definitions[0].definition;
        if (def) return paginateAscii(`${d[0].word} (${m0.partOfSpeech || "word"}): ${def}`);
      }
    }

    // 5) Recipes (TheMealDB — CORS enabled; handles "<dish> recipe", "recipe for <dish>", "how do you make/cook", "ingredients for")
    if (/\b(?:recipe|cook|bake|ingredients|how\s+(?:do\s+(?:i|you)|to)\s+make)\b/.test(ql)) {
      let dish = "";
      const mFor = q.match(/(?:recipe|ingredients(?:\s+do\s+i\s+need)?)\s+for\s+([A-Za-z0-9\s'-]{2,40})/i);
      const mMake = !mFor && q.match(/how\s+(?:do\s+(?:i|you)|to)\s+(?:make|cook|bake)\s+([A-Za-z0-9\s'-]{2,40})/i);
      const mRev = !mFor && !mMake && q.match(/^(?:(?:easy|quick|simple|best|homemade)\s+)?([A-Za-z0-9\s'-]{2,36}?)\s+recipe\b/i);
      dish = (mFor && mFor[1]) || (mMake && mMake[1]) || (mRev && mRev[1]) || "";
      dish = dish.replace(/^(?:a|an|some|the)\s+/i, "").replace(/[?!.'"]+$/g, "").trim();
      if (dish.length >= 2) {
        const d = await fetchJson(`https://www.themealdb.com/api/json/v1/1/search.php?s=${encodeURIComponent(dish)}`);
        const meal = d && d.meals && d.meals[0];
        if (meal && isRelevant(dish, meal.strMeal || "")) {
          const ings = [];
          for (let i = 1; i <= 10; i++) {
            const ing = (meal[`strIngredient${i}`] || "").trim();
            const ms = (meal[`strMeasure${i}`] || "").trim();
            if (ing) ings.push(ms ? `${ms} ${ing}` : ing);
          }
          return paginateAscii(`${meal.strMeal} recipe - Ingredients: ${ings.join(", ")}. Steps: ${meal.strInstructions || ""}`);
        }
      }
      return [];
    }

    // 6) TV Shows (TVMaze — CORS enabled; handles "tv show", "show", "series", trailing "about")
    if (/\b(?:tv\s+show|the\s+show|series)\b/.test(ql)) {
      const show = q
        .replace(/^(?:tell me about|what is|info on|describe)\s+(?:the\s+)?(?:tv\s+show|show|series)\s+/i, "")
        .replace(/\s+about[?!.'"]*$/i, "")
        .replace(/[?!.'"]+$/g, "")
        .trim();
      if (show.length >= 2) {
        const d = await fetchJson(`https://api.tvmaze.com/singlesearch/shows?q=${encodeURIComponent(show)}`);
        if (d && d.name && isRelevant(show, d.name)) {
          return paginateAscii(`${d.name} (${(d.premiered || "").slice(0, 4)}): ${d.summary || ""}`);
        }
      }
    }

    // 7) Books (OpenLibrary — CORS enabled; handles "who wrote", "author of", "when was X published")
    if (/\b(?:who wrote|author of|novel|book called|book titled)\b/.test(ql) || /^when\s+was\s+.+\s+(?:published|written)\b/.test(ql)) {
      let bk = "";
      const mPub = q.match(/^when\s+was\s+(.+?)\s+(?:first\s+)?(?:published|written)/i);
      if (mPub) bk = mPub[1];
      else {
        bk = q.replace(/^(?:who\s+(?:is\s+the\s+author\s+of|wrote)|tell\s+me\s+about\s+the\s+book|book\s+called|book\s+titled)\s+(?:the\s+novel\s+|the\s+book\s+)?/i, "");
      }
      bk = bk.replace(/[?!.'"]+$/g, "").trim();
      if (bk.length >= 2) {
        const d = await fetchJson(`https://openlibrary.org/search.json?q=${encodeURIComponent(bk)}&limit=1`);
        const doc = d && d.docs && d.docs[0];
        if (doc && isRelevant(bk, doc.title || "")) {
          return paginateAscii(`Book: "${doc.title}" by ${(doc.author_name || ["Unknown"]).slice(0, 2).join(", ")}${doc.first_publish_year ? ` (first published ${doc.first_publish_year})` : ""}.`);
        }
      }
    }

    // 7.5) Live Sports Scores & Standings (ESPN Public API — CORS '*' verified!)
    const ESPN_TEAMS = [
      ["man utd","soccer/eng.1","manchester united"],["man united","soccer/eng.1","manchester united"],
      ["manchester united","soccer/eng.1","manchester united"],["man city","soccer/eng.1","manchester city"],
      ["manchester city","soccer/eng.1","manchester city"],["liverpool","soccer/eng.1","liverpool"],
      ["arsenal","soccer/eng.1","arsenal"],["chelsea","soccer/eng.1","chelsea"],
      ["tottenham","soccer/eng.1","tottenham"],["spurs","soccer/eng.1","tottenham"],
      ["newcastle","soccer/eng.1","newcastle"],["aston villa","soccer/eng.1","aston villa"],
      ["everton","soccer/eng.1","everton"],["real madrid","soccer/esp.1","real madrid"],
      ["barcelona","soccer/esp.1","barcelona"],["lakers","basketball/nba","lakers"],
      ["celtics","basketball/nba","celtics"],["warriors","basketball/nba","warriors"],
      ["chiefs","football/nfl","chiefs"],["eagles","football/nfl","eagles"],["cowboys","football/nfl","cowboys"],
    ];
    const isStandingsQ = /\b(?:standings|league position|league table|table|position|what place|top of|leading|f1 champion|formula 1 champion|drivers champion)\b/.test(ql) ||
      /\bwhere\s+(?:is|are)\s+.+\s+in\s+(?:the\s+)?(?:league|premier league|la liga|table|standings)\b/.test(ql);
    if (isStandingsQ) {
      if (/\b(?:f1|formula 1|formula one)\b/.test(ql)) {
        const d = await fetchJson("https://site.api.espn.com/apis/v2/sports/racing/f1/standings");
        const ch = d && d.children && d.children[0];
        const ents = ch && ch.standings && ch.standings.entries || [];
        if (ents.length) {
          const top = ents.slice(0, 3).map((e) => {
            const nm = (e.athlete && e.athlete.displayName) || (e.team && e.team.displayName) || "";
            const pts = (e.stats || []).find((s) => s.name === "points");
            return pts ? `${nm} (${pts.displayValue || pts.value} pts)` : nm;
          }).filter(Boolean);
          if (top.length) return paginateAscii(`F1 Drivers' Championship standings: 1st ${top[0]}${top[1] ? `, 2nd ${top[1]}` : ""}${top[2] ? `, 3rd ${top[2]}` : ""}.`);
        }
      } else {
        const lg = /\bla liga|real madrid|barcelona\b/.test(ql) ? "soccer/esp.1" : "soccer/eng.1";
        const d = await fetchJson(`https://site.api.espn.com/apis/v2/sports/${lg}/standings`);
        const ents = [];
        for (const ch of (d && d.children) || [d]) {
          if (ch && ch.standings && ch.standings.entries) ents.push(...ch.standings.entries);
        }
        const aliasMap = [["man utd","manchester united"],["man united","manchester united"],["man city","manchester city"],["spurs","tottenham"]];
        let needle = ql;
        for (const [a, c] of aliasMap) needle = needle.replace(a, c);
        const sv = (e, names) => { const f = (e.stats || []).find((s) => names.includes(s.name)); return f ? (f.displayValue || String(f.value || "")) : ""; };
        const ord = (n) => `${n}${(n % 100 >= 11 && n % 100 <= 13) ? "th" : (["th","st","nd","rd"][n % 10] || "th")}`;
        for (let idx = 0; idx < ents.length; idx++) {
          const tn = (ents[idx].team && ents[idx].team.displayName) || "";
          const tnl = tn.toLowerCase();
          if (tnl && (needle.includes(tnl) || tnl.split(" ").some((w) => w.length >= 5 && needle.includes(w)))) {
            const rk = parseInt(sv(ents[idx], ["rank"]) || String(idx + 1), 10);
            return paginateAscii(`Live standings: ${tn} are ${ord(rk)} with ${sv(ents[idx], ["points"])} pts from ${sv(ents[idx], ["gamesPlayed"])} played (${sv(ents[idx], ["wins"])}W-${sv(ents[idx], ["ties","draws"])}D-${sv(ents[idx], ["losses"])}L).`);
          }
        }
        if (ents.length) {
          const top5 = ents.slice(0, 5).map((e, i) => `${i + 1}. ${(e.team && e.team.displayName) || ""} (${sv(e, ["points"])} pts)`);
          return paginateAscii(`Live league table top 5: ${top5.join(", ")}.`);
        }
      }
    }
    if (/\b(?:score|scores|match|game|play|played|beat|won|win|lose|lost|draw|drew|fixture|fixtures|result|results|next)\b/.test(ql) || /\bhow\s+did\s+.+\s+do\b/.test(ql)) {
      let lg = null, needle = null;
      for (const [alias, l, canon] of ESPN_TEAMS) {
        if (new RegExp(`\\b${alias.replace(/\s+/g, "\\s+")}\\b`).test(ql)) { lg = l; needle = canon; break; }
      }
      if (!lg) {
        if (/\b(?:premier league|epl)\b/.test(ql)) lg = "soccer/eng.1";
        else if (/\bla liga\b/.test(ql)) lg = "soccer/esp.1";
        else if (/\bchampions league\b/.test(ql)) lg = "soccer/uefa.champions";
        else if (/\bnba\b/.test(ql)) lg = "basketball/nba";
        else if (/\bnfl\b/.test(ql)) lg = "football/nfl";
      }
      if (lg) {
        const fmtEv = (ev) => {
          const c0 = ev && ev.competitions && ev.competitions[0];
          const ts = c0 && c0.competitors || [];
          if (ts.length !== 2) return null;
          const st = (c0.status && c0.status.type) || {};
          const state = st.shortDetail || st.description || "";
          const dt = (ev.date || "").slice(0, 10);
          const hn = (ts[0].team && (ts[0].team.shortDisplayName || ts[0].team.displayName)) || "";
          const an = (ts[1].team && (ts[1].team.shortDisplayName || ts[1].team.displayName)) || "";
          const sc = (x) => (x && x.score && typeof x.score === "object") ? (x.score.displayValue || "") : String(x.score || "");
          const done = !!(st.completed || st.state === "in");
          return { done, date: ev.date || "", text: done ? `${hn} ${sc(ts[0])}-${sc(ts[1])} ${an} (${state}, ${dt}).` : `Upcoming: ${hn} vs ${an} (${state}, ${dt}).` };
        };
        if (needle) {
          // Use /apis/v2/sports/{lg}/standings (verified CORS '*'!) to resolve team.id -> /teams/{id}/schedule (CORS '*'!)
          const td = await fetchJson(`https://site.api.espn.com/apis/v2/sports/${lg}/standings`);
          const ents = [];
          for (const ch of (td && td.children) || [td]) {
            if (ch && ch.standings && ch.standings.entries) ents.push(...ch.standings.entries);
          }
          const hit = ents.find((e) => ((e.team && e.team.displayName) || "").toLowerCase().includes(needle));
          if (hit && hit.team && hit.team.id) {
            const sd = await fetchJson(`https://site.api.espn.com/apis/site/v2/sports/${lg}/teams/${hit.team.id}/schedule`);
            const evs = ((sd && sd.events) || []).map(fmtEv).filter(Boolean);
            const done = evs.filter((e) => e.done).sort((a, b) => a.date.localeCompare(b.date));
            const up = evs.filter((e) => !e.done).sort((a, b) => a.date.localeCompare(b.date));
            const picks = [...done.slice(-2), ...up.slice(0, 1)].map((e) => e.text);
            if (picks.length) return paginateAscii(`ESPN Scores: ${picks.join(" ")}`);
          }
        }
        const sb = await fetchJson(`https://site.api.espn.com/apis/site/v2/sports/${lg}/scoreboard`);
        const evs = ((sb && sb.events) || []).map(fmtEv).filter(Boolean).map((e) => e.text);
        if (evs.length) return paginateAscii(`ESPN Scores: ${evs.slice(0, 3).join(" ")}`);
      }
    }

    // 8) Wikipedia Full-Article Extractive QA + REST Summary + Live Infobox Incumbent (CORS enabled!)
    const wantPerson = /^who\s+(?:is|was)\b/i.test(q);
    const isWhy = /^(?:why\b|what\s+causes?\b)/i.test(q);
    const isNum = /^(?:how\s+(?:many|tall|high|far|fast|long|old|big|heavy|deep)|when\b)/i.test(q);
    const isHow = /^how\s+(?:do|does|did|can|to)\b/i.test(q);
    const isWhoAct = /^who\s+(?:won|has\s+won|holds|invented|created|discovered|built|founded|made)\b/i.test(q);
    const isSpecificQA = isWhy || isNum || isHow || isWhoAct;
    const wantNonMedia = isSpecificQA && !/\b(?:book|novel|movie|film|album|song|band|show)\b/i.test(q);
    const MEDIA_RE = /\b(?:book|autobiography|novel|short story|film|movie|album|song|single by|band|sitcom|tv series|television series|comic|poem|ep by)\b/i;

    let wq = isWhy ? ql : q
      .replace(/^(?:who\s+(?:is|was|has\s+won|won|holds|invented|painted|wrote|composed|created|discovered|built|founded|made)|what\s+(?:is|are|was|were)|how\s+(?:many|tall|high|far|fast|long|old|big|heavy|deep)\s+(?:is|are|was|were|does|do)|how\s+(?:do|does|did|can|to)|when\s+(?:did|was|were)|where\s+is|tell\s+me\s+about|explain|define|is\s+)/i, "")
      .replace(/\b(?:still alive|alive|dead|died|current|currently|right now)\b/gi, "")
      .replace(/^(?:the|a|an)\s+/i, "")
      .replace(/[?!.'"]+$/g, "")
      .trim();
    const om = wq.match(/^([A-Za-z][A-Za-z .'-]{1,28}?)\s+(president|prime minister|chancellor|monarch|king|queen|emperor|premier)$/i);
    if (om) {
      let ctry = om[1].trim();
      if (/^(?:us|usa|u\.s\.|american)$/i.test(ctry)) ctry = "the United States";
      else if (/^(?:uk|u\.k\.|british|britain)$/i.test(ctry)) ctry = "the United Kingdom";
      wq = `${om[2].trim()} of ${ctry}`;
    }
    const personParts = wantPerson ? (wq.toLowerCase().match(/[a-z]{2,}/g) || []) : [];
    const strictTwoName = wantPerson && personParts.length === 2 && !/\b(?:president|minister|king|queen|pope|ceo|champion)\b/i.test(wq);
    if (wq.length >= 3) {
      const sr = await fetchJson(`https://en.wikipedia.org/w/api.php?action=query&list=search&srsearch=${encodeURIComponent(wq)}&srlimit=5&format=json&origin=*`);
      let hits = (sr && sr.query && sr.query.search) || [];
      const qWords = (ql.match(/[a-z0-9]{3,}/g) || []).filter((w) => !STOPWORDS.has(w) && !/^(?:make|makes|most|much|many|really|can)$/.test(w));
      if (isSpecificQA) {
        hits = [...hits].sort((a, b) => {
          const al = (a.title || "").toLowerCase(), bl = (b.title || "").toLowerCase();
          const ae = qWords.some((w) => w === al || w.replace(/s$/, "") === al) ? 0 : 1;
          const be = qWords.some((w) => w === bl || w.replace(/s$/, "") === bl) ? 0 : 1;
          return ae !== be ? ae - be : al.split(/\s+/).length - bl.split(/\s+/).length;
        });
      }
      for (const h of hits.slice(0, 4)) {
        if (/\bin \d{4}\b/.test(h.title) && !/\b\d{4}\b/.test(ql)) continue;
        if (isSpecificQA && !wantPerson) {
          const ex = await fetchJson(`https://en.wikipedia.org/w/api.php?action=query&titles=${encodeURIComponent(h.title)}&prop=extracts&explaintext=1&format=json&formatversion=2&origin=*`);
          const fullText = ((ex && ex.query && ex.query.pages && ex.query.pages[0] && ex.query.pages[0].extract) || "").trim();
          if (!fullText || fullText.slice(0, 160).includes("may refer to:")) continue;
          const lead = fullText.split("\n")[0];
          if (wantNonMedia && MEDIA_RE.test(lead.slice(0, 220))) continue;
          if (!isWhy && !isRelevant(wq, h.title, fullText.slice(0, 800))) continue;
          const cues = new Set(qWords);
          if (/\b(?:smell|stink|odor|odour)\b/.test(ql)) ["odor","odour","smell","sulfide","sulphide","sulfur","mercaptan"].forEach((x) => cues.add(x));
          if (/\b(?:tall|height|high)\b/.test(ql)) ["elevation","height","meters","metres","feet","above sea level"].forEach((x) => cues.add(x));
          if (/\b(?:cry|tears)\b/.test(ql)) ["tear","tears","eye","irritat","lachrym"].forEach((x) => cues.add(x));
          if (/\b(?:warm|cold|freez)\b/.test(ql)) ["insulat","blubber","feather","heat","thermoregulat","warm"].forEach((x) => cues.add(x));
          if (/\b(?:fast|speed|fastest)\b/.test(ql)) ["speed","km/h","mph","m/s","metres per second","meters per second","fastest"].forEach((x) => cues.add(x));
          if (/\b(?:far|distance)\b/.test(ql)) ["distance","km","kilometre","kilometer","mile","average"].forEach((x) => cues.add(x));
          if (/\b(?:invented|inventor|created|creator|founded|discovered)\b/.test(ql)) ["invented","inventor","patent","created","developed","founded","discovered"].forEach((x) => cues.add(x));
          const wantSpeed = /\bhow\s+fast\b/.test(ql);
          const wantDist = /\bhow\s+(?:far|tall|high|deep|long)\b/.test(ql);
          const wantWhen = /^when\b/.test(ql);
          const wantCount = /\bhow\s+many\b/.test(ql);
          const tl = h.title.toLowerCase();
          const aspect = [...cues].filter((w) => !tl.includes(w) && (w.length < 4 || !tl.includes(w.slice(0, 4))));
          const scoreCues = aspect.length ? aspect : [...cues];
          let curSec = "intro", bestScore = -1, bestSnip = "";
          for (const rawLine of fullText.split("\n")) {
            const line = rawLine.trim();
            if (!line) continue;
            if (line.startsWith("==") && line.endsWith("==")) {
              curSec = line.replace(/^=+\s*|\s*=+$/g, "").toLowerCase();
              if (/^(?:references|external links|see also|further reading|notes|bibliography)$/.test(curSec)) break;
              continue;
            }
            if (line.length < 40) continue;
            let secBonus = aspect.reduce((acc, w) => acc + (curSec.includes(w) ? 8.0 : 0), 0);
            if (curSec === "intro") secBonus += 6.5;
            else if (secBonus === 0) continue;
            const sents = line.split(/(?<=[.!?])\s+/).map((s) => s.trim()).filter((s) => s.length >= 25);
            for (let i = 0; i < sents.length; i++) {
              const s = sents[i], sl = s.toLowerCase();
              let score = secBonus, matched = 0;
              for (const w of scoreCues) {
                if (sl.includes(w) || (w.length >= 5 && sl.includes(w.slice(0, -1)))) {
                  matched++;
                  score += qWords.includes(w) ? 3.0 : 2.2;
                }
              }
              if (matched === 0 && curSec !== "intro") continue;
              const hasAspect = matched > 0 || aspect.length === 0;
              if (isWhy && hasAspect && /\b(?:because|caused by|due to|result of|produced by|released?|comes? from|attributed to|contains?|trigger|irritat|scatter|oxide|iron|gives? it)\b/.test(sl)) score += 3.5;
              if (isNum) {
                if (wantSpeed && /\b\d[\d,.]*\s*(?:km\/h|mph|m\/s|metres per second|meters per second|kilomet)/.test(sl)) score += 7.0;
                else if (wantDist && /\b\d[\d,.]*\s*(?:km|kilomet|mile|metre|meter|feet|ft|m\b|au\b)/.test(sl)) score += 7.0;
                else if (wantWhen && /\b(?:1[0-9]{3}|20[0-2][0-9])\b/.test(sl)) score += 6.0;
                else if (wantCount && /\b\d[\d,]*\s+[a-z]{3,}/.test(sl) && !/\b\d+\s*%/.test(sl)) score += 6.0;
                else if (!(wantSpeed || wantDist || wantWhen || wantCount) && /\b\d[\d,.]*\b/.test(sl)) score += 4.0;
              }
              if (isHow && hasAspect && /\b(?:by |through |using |traps?|layer|insulat|mechanism|allows?|helps?)\b/.test(sl)) score += 2.5;
              if (isWhoAct && /\b(?:record|most|won|wins|invented|inventor|patent|created|developed|designed|led by|founded|by [A-Z])\b/.test(s)) score += 5.5;
              if (curSec === "intro" && i === 0) score += 1.2;
              if (score > bestScore) {
                bestScore = score;
                bestSnip = (s + (i + 1 < sents.length && s.length < 220 ? " " + sents[i + 1] : "")).trim();
              }
            }
          }
          if (bestSnip) return paginateAscii(bestSnip);
          continue;
        }
        const summ = await fetchJson(`https://en.wikipedia.org/api/rest_v1/page/summary/${encodeURIComponent(h.title.replace(/ /g, "_"))}`);
        if (!summ || summ.type === "disambiguation" || !summ.extract) continue;
        if (wantNonMedia && MEDIA_RE.test(summ.extract.slice(0, 200))) continue;
        if (strictTwoName) {
          const hay = (h.title + " " + summ.extract.slice(0, 220)).toLowerCase();
          if (!personParts.every((p) => hay.includes(p))) continue;
        }
        if (isRelevant(wq, h.title, summ.extract)) {
          if (wantPerson && /\b(?:president|prime minister|chancellor|monarch|governor|mayor|pope|secretary)\b/i.test(h.title)) {
            const rv = await fetchJson(`https://en.wikipedia.org/w/api.php?action=query&titles=${encodeURIComponent(h.title)}&prop=revisions&rvprop=content&rvsection=0&rvslots=main&format=json&formatversion=2&origin=*`);
            const wt = rv && rv.query && rv.query.pages && rv.query.pages[0] && rv.query.pages[0].revisions && rv.query.pages[0].revisions[0] && rv.query.pages[0].revisions[0].slots && rv.query.pages[0].revisions[0].slots.main && rv.query.pages[0].revisions[0].slots.main.content || "";
            const im = wt.match(/^\|\s*(?:incumbent|current_holder|officeholder)\s*=\s*(.+)$/im);
            if (im) {
              const lm = im[1].match(/\[\[(?:[^|\]]+\|)?([^\]]+)\]\]/);
              const inc = (lm ? lm[1] : im[1].replace(/\{\{[^}]+\}\}|<[^>]+>/g, "")).replace(/^[\s\[\]|'*]+|[\s\[\]|'*]+$/g, "");
              if (inc.length >= 3 && inc.length <= 48 && !summ.extract.toLowerCase().includes(inc.toLowerCase())) {
                return paginateAscii(`The current ${h.title} is ${inc}. ${summ.extract}`);
              }
            }
          }
          return paginateAscii(summ.extract);
        }
      }
    }
    return [];
  }

  async function resolvePagesSmart(query) {
    // 1) If hosted by local preview server (/api/search), get full 11-provider Python bridge (incl. ESPN + News RSS!)
    if (location.hostname === "127.0.0.1" || location.hostname === "localhost") {
      const local = await fetchJson(`/api/search?q=${encodeURIComponent(query)}`, 5000);
      if (local && Array.isArray(local.pages)) return local.pages;
    }
    // 2) Static GitHub Pages / standalone fallback: pure browser-native CORS providers!
    return await browserResolvePages(query);
  }

  // ---------- Live WASM RAM Mailbox Helpers ----------

  function readAsciiZ(heap, off, maxLen) {
    let s = "";
    for (let i = 0; i < maxLen; i++) {
      const b = heap[off + i];
      if (!b) break;
      if (b >= 32 && b <= 126) s += String.fromCharCode(b);
    }
    return s.trim();
  }

  function writeReply(heap, dv, text, ok) {
    const clean = (text || "").slice(0, 511);
    const repOff = OFF_NET_MAILBOX + 112;
    for (let i = 0; i < clean.length; i++) {
      heap[dv.byteOffset + repOff + i] = clean.charCodeAt(i) & 0x7F;
    }
    heap[dv.byteOffset + repOff + clean.length] = 0;
    dv.setUint32(OFF_NET_MAILBOX + 8, ok ? CMD_RESP_OK : CMD_RESP_ERR, true);
  }

  async function pollMailbox() {
    if (inFlight) return;
    const spu = window.PSXGPT_SPU_AUDIO;
    if (!spu) return;
    const base = spu.getRamBase();
    const heap = spu.getHeapU8();
    if (base < 0 || !heap || base + 0x200000 > heap.length) return;

    const dv = new DataView(heap.buffer, heap.byteOffset + base, 0x200000);
    if (dv.getUint32(OFF_NET_MAILBOX, true) !== NET_MAGIC) return;
    syncStatusPill(dv.getInt32(OFF_NET_STATUS, true));

    const cmd = dv.getUint32(OFF_NET_MAILBOX + 8, true);
    const seq = dv.getUint32(OFF_NET_MAILBOX + 12, true);
    if (cmd === CMD_IDLE || cmd === CMD_RESP_OK || cmd === CMD_RESP_ERR) return;
    if (seq === lastSeq) return;
    lastSeq = seq;

    if (cmd === CMD_PING) {
      writeReply(heap, dv, "PONG", true);
      console.log("[PSXGPT-WEB-RAG] PING -> PONG (PS1 connected!)");
      return;
    }

    if (cmd === CMD_NEXT) {
      if (pendingPages.length > 0) {
        const next = pendingPages.shift();
        writeReply(heap, dv, next, true);
      } else {
        writeReply(heap, dv, "ERR:END", false);
      }
      return;
    }

    if (cmd === CMD_REQ) {
      const q = readAsciiZ(heap, base + OFF_NET_MAILBOX + 16, 96);
      console.log("[PSXGPT-WEB-RAG] Q:", q);
      inFlight = true;
      try {
        const pages = await resolvePagesSmart(q);
        // Re-acquire fresh HEAPU8 view in case WASM memory grew
        const h2 = spu.getHeapU8();
        const b2 = spu.getRamBase();
        if (b2 >= 0 && h2 && b2 + 0x200000 <= h2.length) {
          const dv2 = new DataView(h2.buffer, h2.byteOffset + b2, 0x200000);
          if (pages.length > 0) {
            pendingPages = pages.slice(1);
            writeReply(h2, dv2, pages[0], true);
            console.log("[PSXGPT-WEB-RAG] A:", pages[0].slice(0, 95));
          } else {
            pendingPages = [];
            writeReply(h2, dv2, "ERR:SKIP", false);
            console.log("[PSXGPT-WEB-RAG] MISS -> ERR:SKIP");
          }
        }
      } finally {
        inFlight = false;
      }
    }
  }

  setInterval(pollMailbox, 30);
})();
