#!/usr/bin/env python3
"""PSXGPT 4.0 — Universal SIO1 TCP Raw Factual Search Bridge.

Works with PCSX-Redux SIO1 Server (Raw mode, 127.0.0.1:6699 — auto-connect default)
and --listen mode for custom TCP clients, mirroring the exact UART protocol used by the
Fat PS1 + 3.3V ESP32 Serial Link adapter.

STRICT ZERO CLOUD LLM RULE:
  Only queries free, keyless public factual data endpoints:
    1. Open-Meteo API         — Live weather today & tomorrow worldwide
    2. ESPN Public Scoreboard — Exact recent/live scores & fixtures (EPL, UCL, NBA, NFL)
    3. Open Exchange Rate API — Live currency conversion (USD, GBP, EUR, JPY, CAD, AUD...)
    4. Coinbase Spot API      — Live crypto spot prices (BTC, ETH, SOL, DOGE)
    5. Free Dictionary API    — Crisp English word definitions
    6. TheMealDB API          — Recipes, ingredients & cooking steps (+ "more" pagination!)
    7. TVMaze API             — TV show facts, years, ratings & summaries
    8. OpenLibrary API        — Books, authors & publication years
    9. Wikipedia REST + Query — Up-to-date encyclopedia, biographies & world facts
   10. DuckDuckGo Instant     — Quick structured infobox facts
   11. Google News RSS        — STRICTLY news/sports/recency queries only (never non-news fallback!)

Safeguards:
  - URL & domain stripping (zero http://, www., or .com/.org/.net noise in PS1 output)
  - Strict keyword-overlap relevance gate on Wikipedia / TheMealDB / TVMaze / OpenLibrary
    (rejects unrelated matches -> ERR:SKIP so PS1 falls back cleanly to FACTBK.BIN or IDK!)
  - Multi-chunk pagination (NEXT\n returns next <=460B sentence-complete chunk for long recipes/articles)

Wire protocol (115,200 bps 8-N-1):
  PS1 -> Bridge: PING\n       => Bridge -> PS1: PONG\x04
  PS1 -> Bridge: Q:<query>\n  => Bridge -> PS1: <7-bit ASCII <=460B>\x04 (or ERR:SKIP\x04)
  PS1 -> Bridge: NEXT\n       => Bridge -> PS1: <next <=460B chunk>\x04  (or ERR:END\x04)
"""

from __future__ import annotations

import argparse
import datetime
import html
import json
import re
import socket
import ssl
import threading
import time
import unicodedata
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET

UA = "PSXGPT/4.0 (https://github.com/RetroF1M/PSXGPT; PlayStation 1 SIO1 factual retriever)"
MAX_BYTES = 460
MORE_SUFFIX = ' (say "more")'

try:
    import certifi
    SSL_CTX = ssl.create_default_context(cafile=certifi.where())
except Exception:
    SSL_CTX = ssl.create_default_context()

STOPWORDS = {
    "a", "an", "the", "is", "are", "was", "were", "be", "been", "to", "of", "in", "on",
    "at", "for", "by", "with", "about", "from", "into", "what", "who", "where", "when",
    "why", "how", "tell", "me", "give", "show", "explain", "define", "recipe", "make",
    "cook", "bake", "do", "does", "did", "can", "you", "i", "my", "tv", "series",
    "book", "novel", "wrote", "called", "titled", "still", "alive", "dead", "died",
    "current", "latest", "today", "tomorrow", "please", "good", "best", "works", "work",
    "things", "stuff", "places", "ways", "anymore", "really",
}

URL_RE = re.compile(r"(?:https?://\S+|www\.\S+|\b[a-z0-9-]+\.(?:com|org|net|co\.uk|gov|io|tv)\b(?:/\S*)?)", re.I)


def clean_text_full(text: str) -> str:
    """Strip HTML, URLs, domain noise, and non-ASCII to crisp 7-bit printable ASCII."""
    s = html.unescape(text or "")
    s = re.sub(r"<[^>]+>", " ", s)
    s = URL_RE.sub("", s)
    # Strip trailing news publisher tags like " - BBC" or " - www.foo" if left empty
    s = re.sub(r"\s+-\s*([.,;!?]|$)", r"\1", s)
    s = unicodedata.normalize("NFKD", s).encode("ascii", "ignore").decode("ascii")
    s = re.sub(r"\s+", " ", s).strip()
    s = re.sub(r"\s+([.,!?;:])", r"\1", s)
    return s


def paginate_ascii(text: str, max_bytes: int = MAX_BYTES) -> list[str]:
    """Split clean ASCII text into <= max_bytes sentence-complete pages (0 mid-word cutoffs!)."""
    full = clean_text_full(text)
    if not full:
        return []
    if len(full) <= max_bytes:
        return [full]

    pages: list[str] = []
    rem = full
    lim_more = max_bytes - len(MORE_SUFFIX)
    while rem:
        if len(rem) <= max_bytes:
            pages.append(rem.strip())
            break
        cut = rem[:lim_more]
        last_end = max(cut.rfind(". "), cut.rfind("! "), cut.rfind("? "))
        if last_end >= int(lim_more * 0.40):
            chunk = cut[: last_end + 1].strip()
            rem = rem[last_end + 1 :].strip()
        elif cut.endswith((".", "!", "?")):
            chunk = cut.strip()
            rem = rem[len(cut) :].strip()
        else:
            sp = cut.rfind(" ")
            if sp > 30:
                chunk = cut[:sp].rstrip(",;:- ") + "."
                rem = rem[sp:].strip()
            else:
                chunk = cut.strip()
                rem = rem[len(cut) :].strip()
        if rem:
            pages.append(chunk + MORE_SUFFIX)
        else:
            pages.append(chunk)
        if len(pages) >= 5:  # cap at 5 pages (~2.2 KB)
            break
    return pages


def sanitize_ascii(text: str, max_bytes: int = MAX_BYTES) -> str:
    pages = paginate_ascii(text, max_bytes=max_bytes)
    return pages[0] if pages else ""


def content_words(text: str) -> set[str]:
    toks = re.findall(r"[a-z0-9]{2,}", (text or "").lower())
    return {t for t in toks if t not in STOPWORDS}


def is_relevant(query: str, title: str, body: str = "") -> bool:
    """Strict keyword-overlap relevance gate: prevents unrelated articles/recipes on nonsense queries."""
    qw = content_words(query)
    if not qw:
        return False
    tw = content_words(title)
    bw = content_words(body[:240])
    # Exact or prefix match (e.g. "pancake" in "pancakes")
    hits = 0
    for w in qw:
        if any(w == x or (len(w) >= 4 and (w in x or x in w)) for x in tw):
            hits += 2
        elif any(w == x or (len(w) >= 5 and w in x) for x in bw):
            hits += 1
    # Require strong title/body grounding: at least 1 title match (score>=2) OR >=50% query words matched
    return hits >= 2 and (hits >= len(qw))


def http_get_bytes(url: str, timeout: float = 3.5) -> bytes | None:
    req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": "*/*"})
    try:
        with urllib.request.urlopen(req, timeout=timeout, context=SSL_CTX) as resp:
            return resp.read()
    except Exception:
        return None


def http_get_json(url: str, timeout: float = 3.5) -> dict | list | None:
    raw = http_get_bytes(url, timeout=timeout)
    if not raw:
        return None
    try:
        return json.loads(raw.decode("utf-8", errors="replace"))
    except Exception:
        return None


WMO_CODE = {
    0: "clear sky", 1: "mainly clear", 2: "partly cloudy", 3: "overcast",
    45: "foggy", 48: "freezing fog", 51: "light drizzle", 53: "drizzle", 55: "heavy drizzle",
    61: "light rain", 63: "rain", 65: "heavy rain", 71: "light snow", 73: "snow", 75: "heavy snow",
    80: "rain showers", 81: "showers", 82: "heavy showers", 95: "thunderstorms",
}

NON_EARTH_PLACES = {"mars", "moon", "jupiter", "saturn", "venus", "mercury", "pluto", "neptune", "uranus", "sun", "space"}


# Common ISO-3166 alpha-2 aliases where everyday English differs from ISO code
ISO_ALIASES = {"uk": "GB", "usa": "US", "uae": "AE"}

TZ_OFFSETS = {
    "utc": (0, "UTC"), "gmt": (0, "GMT"), "bst": (1, "BST"),
    "cet": (1, "CET"), "cest": (2, "CEST"), "eet": (2, "EET"),
    "est": (-5, "EST"), "edt": (-4, "EDT"), "cst": (-6, "CST"),
    "mst": (-7, "MST"), "pst": (-8, "PST"), "pdt": (-7, "PDT"),
    "jst": (9, "JST"), "kst": (9, "KST"), "aest": (10, "AEST"),
    "ist": (5.5, "IST"), "brt": (-3, "BRT"),
}


def _geocode_place(raw_place: str) -> dict | None:
    """Universal worldwide geocoder (all 195+ countries via Open-Meteo, zero country whitelist!)."""
    place = re.sub(
        r"\b(?:today|now|right now|tomorrow|currently|like|this week|the|please)\b",
        "", raw_place, flags=re.I,
    ).strip(" ?.,")
    if not place or place.lower() in NON_EARTH_PLACES:
        return None

    def query_geo(name: str, count: int = 8) -> list[dict]:
        geo = http_get_json(
            "https://geocoding-api.open-meteo.com/v1/search?"
            + urllib.parse.urlencode({"name": name, "count": count, "language": "en", "format": "json"})
        )
        return (geo.get("results") or []) if isinstance(geo, dict) else []

    # 1) Try full place name directly (handles "New York", "Sao Paulo", "Tokyo", "Rio de Janeiro")
    results = query_geo(place, count=5)
    if results:
        loc = results[0]
        if is_relevant(place, loc.get("name", ""), loc.get("country", "")):
            return loc

    # 2) Universal fallback for "<City>, <Country/State>" anywhere on Earth (e.g. "Krakow Poland",
    #    "Northampton UK", "Bengaluru India", "Austin Texas", "Sao Paulo Brazil"):
    #    progressively split trailing 1..2 tokens as country/region filter against Open-Meteo metadata!
    parts = [p.strip(",.") for p in place.split() if p.strip(",.")]
    for split_n in (1, 2):
        if len(parts) <= split_n:
            break
        city = " ".join(parts[:-split_n])
        region = " ".join(parts[-split_n:]).lower()
        region_cc = ISO_ALIASES.get(region, region.upper() if len(region) == 2 else "")
        if not city or city.lower() in NON_EARTH_PLACES:
            continue
        cands = query_geo(city, count=10)
        if not cands:
            continue
        for cand in cands:
            cc = (cand.get("country_code") or "").upper()
            cname = (cand.get("country") or "").lower()
            adm1 = (cand.get("admin1") or "").lower()
            if (region_cc and cc == region_cc) or (region in cname) or (region in adm1):
                if is_relevant(city, cand.get("name", ""), cand.get("country", "")):
                    return cand
    return None


def fetch_live_time(query: str) -> str | None:
    ql = query.lower().strip(" ?!.")
    if re.search(r"\b(?:long|take|travel|flight|drive|cook|bake)\b", ql):
        return None
    is_time = bool(
        re.search(r"\b(?:what(?:'s| is)?\s+(?:the\s+)?(?:current\s+|local\s+)?time|what\s+time\s+is\s+it|current\s+time|local\s+time)\b", ql)
        or re.match(r"^time\s+(?:in|at)\s+[a-z0-9 .,'-]{2,36}$", ql)
        or re.match(r"^[a-z][a-z .,'-]{1,28}\s+time$", ql)
    )
    if not is_time:
        return None
    now_utc = datetime.datetime.now(datetime.timezone.utc)
    target = ""
    is_rev_time = False
    m = re.search(r"\b(?:in|at)\s+([a-zA-Z0-9 .,'-]{2,40})$", ql)
    if m:
        target = m.group(1)
    else:
        mr = re.match(r"^([a-z][a-z .,'-]{1,28})\s+time$", ql)
        if mr:
            target = mr.group(1)
            is_rev_time = True
    target = re.sub(r"\s+(?:right\s+now|now|today|currently)\b.*$", "", target, flags=re.I).strip(" ?.,")
    if target:
        if target in TZ_OFFSETS:
            hrs, label = TZ_OFFSETS[target]
            dt = now_utc + datetime.timedelta(hours=hrs)
            return f"Current time in {label}: {dt.strftime('%H:%M')} ({dt.strftime('%a %d %b %Y')})."
        loc = _geocode_place(target)
        if loc:
            w = http_get_json(
                "https://api.open-meteo.com/v1/forecast?"
                + urllib.parse.urlencode({"latitude": loc["latitude"], "longitude": loc["longitude"], "current": "temperature_2m", "timezone": "auto"})
            )
            if isinstance(w, dict) and "utc_offset_seconds" in w:
                dt = now_utc + datetime.timedelta(seconds=int(w["utc_offset_seconds"]))
                place = f"{loc.get('name', target)}, {loc.get('country', '')}".strip(", ")
                abbr = w.get("timezone_abbreviation") or ""
                return f"Current time in {place}: {dt.strftime('%H:%M')} {abbr} ({dt.strftime('%a %d %b %Y')}).".replace("  ", " ")
        if is_rev_time:
            return None
    now_local = datetime.datetime.now().astimezone()
    return f"Current time: {now_local.strftime('%H:%M %Z')} ({now_local.strftime('%a %d %b %Y')}) / {now_utc.strftime('%H:%M')} UTC."


def fetch_weather(query: str) -> str | None:
    ql = query.lower()
    want_week = bool(re.search(r"\b(?:next\s+week|this\s+week|this\s+weekend|week|5[\s-]?day|7[\s-]?day)\b", ql))
    want_tomorrow = "tomorrow" in ql
    city = ""
    m = re.search(
        r"\b(?:weather|forecast|temperature|cold|hot|warm|raining|snowing|umbrella|degrees|outside)\s+(?:is\s+it\s+|like\s+|it\s+is\s+)?(?:tomorrow\s+|today\s+|this\s+week\s+|next\s+week\s+)?(?:in|for|at|on)\s+([a-zA-Z0-9 ,.-]{2,56})",
        query, re.I,
    )
    if m:
        city = m.group(1)
    else:
        m_is = re.search(r"\bhow\s+(?:cold|hot|warm)\s+is\s+(?:it\s+in\s+)?([a-zA-Z0-9 ,.-]{2,44})", query, re.I)
        m_rev = not m_is and re.match(r"^\s*(?!weather\b|forecast\b|temperature\b)([a-zA-Z][a-zA-Z ,.-]{1,36}?)\s+(?:weather|forecast|temperature)\b", query, re.I)
        m_fc = not m_is and not m_rev and re.search(r"\b(?:weather\s+forecast|forecast|weather)\s+([a-zA-Z][a-zA-Z0-9 ,.-]{1,40})", query, re.I)
        city = (m_is and m_is.group(1)) or (m_rev and m_rev.group(1)) or (m_fc and m_fc.group(1)) or ""
    city = re.sub(r"^(?:the\s+|like\s+|in\s+|for\s+|at\s+)", "", city, flags=re.I)
    city = re.sub(r"\s+(?:for\s+(?:the\s+)?next\s+week|for\s+this\s+week|this\s+weekend|next\s+week|this\s+week|tomorrow|today|tonight|right\s+now|now)\b.*$", "", city, flags=re.I).strip(" ,.-?!")
    loc = _geocode_place(city)
    if not loc:
        return None
    cname = loc.get("name", city)
    lat, lon = loc["latitude"], loc["longitude"]
    place = f"{cname}, {loc.get('country', '')}".strip(", ")

    w = http_get_json(
        "https://api.open-meteo.com/v1/forecast?"
        + urllib.parse.urlencode({
            "latitude": lat, "longitude": lon,
            "current": "temperature_2m,relative_humidity_2m,wind_speed_10m,weather_code",
            "daily": "temperature_2m_max,temperature_2m_min,precipitation_probability_max,weather_code",
            "forecast_days": 5 if want_week else 2, "timezone": "auto",
        })
    )
    if not isinstance(w, dict):
        return None
    if want_week and "daily" in w and len(w["daily"].get("time", [])) >= 3:
        d = w["daily"]
        days = []
        for i in range(min(5, len(d["time"]))):
            cond = WMO_CODE.get(int(d.get("weather_code", [0] * 5)[i]), "mixed")
            days.append(f"{d['time'][i][5:]}: {cond} {d['temperature_2m_min'][i]}-{d['temperature_2m_max'][i]}C ({d.get('precipitation_probability_max', [0]*5)[i]}% rain)")
        return f"5-day forecast for {place}: " + "; ".join(days) + "."
    if want_tomorrow and "daily" in w and len(w["daily"].get("temperature_2m_max", [])) >= 2:
        d = w["daily"]
        cond = WMO_CODE.get(int(d.get("weather_code", [0, 0])[1]), "mixed conditions")
        return (
            f"Tomorrow in {place}: {cond}, high {d['temperature_2m_max'][1]} C / low {d['temperature_2m_min'][1]} C, "
            f"rain chance {d.get('precipitation_probability_max', [0, 0])[1]}%."
        )
    if "current" in w:
        cur = w["current"]
        tc = cur.get("temperature_2m")
        tf = round(float(tc) * 9.0 / 5.0 + 32.0, 1) if tc is not None else None
        cond = WMO_CODE.get(int(cur.get("weather_code", 0)), "current conditions")
        return (
            f"Live weather in {place}: {cond}, {tc} C ({tf} F), humidity {cur.get('relative_humidity_2m')}%, wind {cur.get('wind_speed_10m')} km/h."
        )
    return None


ESPN_TEAM_ALIASES = {
    "man utd": ("soccer/eng.1", "manchester united"),
    "man united": ("soccer/eng.1", "manchester united"),
    "manchester united": ("soccer/eng.1", "manchester united"),
    "man city": ("soccer/eng.1", "manchester city"),
    "manchester city": ("soccer/eng.1", "manchester city"),
    "liverpool": ("soccer/eng.1", "liverpool"),
    "arsenal": ("soccer/eng.1", "arsenal"),
    "chelsea": ("soccer/eng.1", "chelsea"),
    "tottenham": ("soccer/eng.1", "tottenham"),
    "spurs": ("soccer/eng.1", "tottenham"),
    "newcastle": ("soccer/eng.1", "newcastle"),
    "aston villa": ("soccer/eng.1", "aston villa"),
    "everton": ("soccer/eng.1", "everton"),
    "real madrid": ("soccer/esp.1", "real madrid"),
    "barcelona": ("soccer/esp.1", "barcelona"),
    "lakers": ("basketball/nba", "lakers"),
    "celtics": ("basketball/nba", "celtics"),
    "warriors": ("basketball/nba", "warriors"),
    "chiefs": ("football/nfl", "chiefs"),
    "eagles": ("football/nfl", "eagles"),
    "cowboys": ("football/nfl", "cowboys"),
}


def _ordinal(n: int) -> str:
    if 10 <= (n % 100) <= 20:
        return f"{n}th"
    return f"{n}{ {1:'st', 2:'nd', 3:'rd'}.get(n % 10, 'th') }"


def fetch_espn_standings(query: str) -> str | None:
    ql = query.lower()
    if re.search(r"\b(?:f1|formula 1|formula one)\b", ql):
        d = http_get_json("https://site.api.espn.com/apis/v2/sports/racing/f1/standings", timeout=3.5)
        if isinstance(d, dict):
            for ch in d.get("children") or []:
                entries = (ch.get("standings") or {}).get("entries") or []
                if entries:
                    top = []
                    for e in entries[:3]:
                        ath = (e.get("athlete") or {}).get("displayName") or (e.get("team") or {}).get("displayName") or ""
                        pts = ""
                        for st in e.get("stats") or []:
                            if st.get("name") == "points":
                                pts = str(st.get("displayValue") or st.get("value") or "")
                                break
                        if ath:
                            top.append(f"{ath} ({pts} pts)" if pts else ath)
                    if top:
                        return f"F1 Drivers' Championship standings: 1st {top[0]}" + (f", 2nd {top[1]}" if len(top) > 1 else "") + (f", 3rd {top[2]}" if len(top) > 2 else "") + "."
        return None

    league, needle = None, None
    for alias, (lg, canonical) in ESPN_TEAM_ALIASES.items():
        if re.search(rf"\b{re.escape(alias)}\b", ql):
            league, needle = lg, canonical
            break
    if not league:
        if re.search(r"\b(?:premier league|epl)\b", ql):
            league = "soccer/eng.1"
        elif re.search(r"\bla liga\b", ql):
            league = "soccer/esp.1"
        else:
            return None

    d = http_get_json(f"https://site.api.espn.com/apis/v2/sports/{league}/standings", timeout=3.5)
    if not isinstance(d, dict):
        return None
    entries = []
    for ch in d.get("children") or [d]:
        entries.extend((ch.get("standings") or {}).get("entries") or [])
    if not entries:
        return None

    def stat_val(e, names):
        for st in e.get("stats") or []:
            if st.get("name") in names:
                return st.get("displayValue") or str(st.get("value", ""))
        return ""

    if needle:
        for idx, e in enumerate(entries, 1):
            tname = (e.get("team") or {}).get("displayName", "")
            if needle in tname.lower():
                rk = stat_val(e, ("rank",)) or str(idx)
                rk_s = _ordinal(int(float(rk))) if rk.replace(".", "", 1).isdigit() else rk
                pts = stat_val(e, ("points",))
                gp = stat_val(e, ("gamesPlayed",))
                w = stat_val(e, ("wins",))
                dr = stat_val(e, ("ties", "draws"))
                ls = stat_val(e, ("losses",))
                rec = f"{w}W-{dr}D-{ls}L" if dr else f"{w}W-{ls}L"
                return f"Live standings: {tname} are {rk_s} with {pts} pts from {gp} played ({rec})."
    else:
        top = []
        for idx, e in enumerate(entries[:5], 1):
            tname = (e.get("team") or {}).get("displayName", "")
            pts = stat_val(e, ("points",))
            if tname:
                top.append(f"{idx}. {tname} ({pts} pts)")
        if top:
            return "Live league table top 5: " + ", ".join(top) + "."
    return None


_ESPN_TEAMS_CACHE: dict[str, list[tuple[str, str]]] = {}


def _espn_find_team_id(league: str, needle: str) -> str | None:
    if league not in _ESPN_TEAMS_CACHE:
        d = http_get_json(f"https://site.api.espn.com/apis/site/v2/sports/{league}/teams?limit=50", timeout=3.5)
        rows = []
        if isinstance(d, dict):
            try:
                for t in d["sports"][0]["leagues"][0]["teams"]:
                    tm = t.get("team") or {}
                    tid = str(tm.get("id") or "")
                    nm = " ".join(filter(None, [tm.get("displayName"), tm.get("shortDisplayName"), tm.get("abbreviation")])).lower()
                    if tid and nm:
                        rows.append((tid, nm))
            except Exception:
                pass
        _ESPN_TEAMS_CACHE[league] = rows
    nl = needle.lower()
    for tid, nm in _ESPN_TEAMS_CACHE[league]:
        if nl in nm:
            return tid
    return None


def _espn_fmt_event(ev: dict) -> tuple[bool, str] | None:
    comps = ev.get("competitions") or []
    if not comps:
        return None
    c0 = comps[0]
    teams = c0.get("competitors") or []
    if len(teams) != 2:
        return None
    st = c0.get("status", {}).get("type", {})
    state = st.get("shortDetail") or st.get("description") or ""
    date_s = (ev.get("date") or "")[:10]
    h, a = teams[0], teams[1]
    hn = h.get("team", {}).get("shortDisplayName") or h.get("team", {}).get("displayName", "")
    an = a.get("team", {}).get("shortDisplayName") or a.get("team", {}).get("displayName", "")
    def _sc(x):
        s = x.get("score")
        return str(s.get("displayValue", "")) if isinstance(s, dict) else str(s or "")
    hs, as_ = _sc(h), _sc(a)
    done = bool(st.get("completed") or st.get("state") == "in")
    if done:
        return (True, f"{hn} {hs}-{as_} {an} ({state}, {date_s}).")
    return (False, f"Upcoming: {hn} vs {an} ({state}, {date_s}).")


def fetch_espn_sports(query: str) -> str | None:
    ql = query.lower()
    league, needle = None, None
    for alias, (lg, canonical) in ESPN_TEAM_ALIASES.items():
        if re.search(rf"\b{re.escape(alias)}\b", ql):
            league, needle = lg, canonical
            break
    if not league:
        if re.search(r"\b(?:premier league|epl)\b", ql):
            league = "soccer/eng.1"
        elif re.search(r"\bla liga\b", ql):
            league = "soccer/esp.1"
        elif re.search(r"\bchampions league\b", ql):
            league = "soccer/uefa.champions"
        elif re.search(r"\bnba\b", ql):
            league = "basketball/nba"
        elif re.search(r"\bnfl\b", ql):
            league = "football/nfl"
        else:
            return None

    # 1) Specific team query -> use ESPN /teams/{id}/schedule (always up to date & avoids deprecated date-range 400s)
    if needle:
        tid = _espn_find_team_id(league, needle)
        if tid:
            ds = http_get_json(f"https://site.api.espn.com/apis/site/v2/sports/{league}/teams/{tid}/schedule", timeout=3.5)
            evs = (ds.get("events") or []) if isinstance(ds, dict) else []
            done_evs, up_evs = [], []
            for ev in evs:
                fm = _espn_fmt_event(ev)
                if not fm:
                    continue
                is_done, txt = fm
                (done_evs if is_done else up_evs).append((ev.get("date") or "", txt))
            done_evs.sort(key=lambda x: x[0])
            up_evs.sort(key=lambda x: x[0])
            picks = [t for _, t in done_evs[-2:]] + [t for _, t in up_evs[:1]]
            if picks:
                return "ESPN Scores: " + " ".join(picks)

    # 2) League-wide scoreboard (today's live/recent games)
    d = http_get_json(f"https://site.api.espn.com/apis/site/v2/sports/{league}/scoreboard", timeout=3.5)
    if not isinstance(d, dict):
        return None
    matches = []
    for ev in d.get("events") or []:
        fm = _espn_fmt_event(ev)
        if fm:
            matches.append(fm[1])
    if matches:
        return "ESPN Scores: " + " ".join(matches[:3])
    return None


def fetch_currency(query: str) -> str | None:
    q = re.sub(r"\u00a3\s*(\d+(?:\.\d+)?)", r"\1 GBP", query)
    q = re.sub(r"\$\s*(\d+(?:\.\d+)?)", r"\1 USD", q)
    q = re.sub(r"\u20ac\s*(\d+(?:\.\d+)?)", r"\1 EUR", q)
    q = re.sub(r"\u00a5\s*(\d+(?:\.\d+)?)", r"\1 JPY", q)
    for pat, code in [
        (r"\bcanadian\s+dollars?\b", "CAD"), (r"\baustralian\s+dollars?\b", "AUD"),
        (r"\bnew\s+zealand\s+dollars?\b", "NZD"), (r"\bhong\s+kong\s+dollars?\b", "HKD"),
        (r"\bsingapore\s+dollars?\b", "SGD"), (r"\b(?:indian\s+)?rupees?\b", "INR"),
        (r"\bswiss\s+francs?\b", "CHF"), (r"\b(?:chinese\s+)?yuan\b", "CNY"),
        (r"\b(?:mexican\s+)?pesos?\b", "MXN"), (r"\b(?:brazilian\s+)?reals?\b", "BRL"),
        (r"\b(?:korean\s+)?won\b", "KRW"), (r"\b(?:us\s+)?dollars?\b", "USD"),
        (r"\b(?:british\s+|uk\s+)?(?:pounds?|quid|sterling)\b", "GBP"),
        (r"\beuros?\b", "EUR"), (r"\byen\b", "JPY"),
    ]:
        q = re.sub(pat, code, q, flags=re.I)
    m = re.search(
        r"(?:(\d+(?:\.\d+)?)\s*)?\b(USD|GBP|EUR|JPY|CAD|AUD|NZD|HKD|SGD|CHF|CNY|INR|MXN|BRL|KRW)\b\s*(?:to|in|into|=)\s*\b(USD|GBP|EUR|JPY|CAD|AUD|NZD|HKD|SGD|CHF|CNY|INR|MXN|BRL|KRW)\b",
        q, re.I,
    )
    if not m:
        return None
    amt = float(m.group(1)) if m.group(1) else 1.0
    src, dst = m.group(2).upper(), m.group(3).upper()
    d = http_get_json(f"https://open.er-api.com/v6/latest/{src}")
    if isinstance(d, dict) and d.get("result") == "success":
        rate = d.get("rates", {}).get(dst)
        if rate:
            return f"Live exchange rate: {amt:g} {src} = {amt * float(rate):,.2f} {dst} (1 {src} = {rate:.4f} {dst})."
    return None


def fetch_crypto_price(query: str) -> str | None:
    ql = query.lower()
    coins = {
        "bitcoin": ("BTC", "Bitcoin (BTC)"), "btc": ("BTC", "Bitcoin (BTC)"),
        "ethereum": ("ETH", "Ethereum (ETH)"), "eth": ("ETH", "Ethereum (ETH)"),
        "solana": ("SOL", "Solana (SOL)"), "dogecoin": ("DOGE", "Dogecoin (DOGE)"),
    }
    for kw, (sym, label) in coins.items():
        if re.search(rf"\b{kw}\b", ql):
            du = http_get_json(f"https://api.coinbase.com/v2/prices/{sym}-USD/spot")
            dg = http_get_json(f"https://api.coinbase.com/v2/prices/{sym}-GBP/spot")
            if isinstance(du, dict) and "data" in du:
                usd = float(du["data"]["amount"])
                gbp_s = f" / GBP {float(dg['data']['amount']):,.2f}" if isinstance(dg, dict) and "data" in dg else ""
                return f"Live {label} spot price: ${usd:,.2f} USD{gbp_s}."
    return None


def fetch_dictionary(query: str) -> str | None:
    qc = re.sub(r"^(?:please\s+|can you\s+|could you\s+|what(?:'s| is)\s+the\s+)", "", query.strip(), flags=re.I)
    m = re.match(r"^(?:define|definition of|meaning of|what does)\s+(?:the word\s+)?['\"]?([a-zA-Z-]{2,28})['\"]?(?:\s+mean)?[?!.]*$", qc, re.I)
    if not m:
        return None
    word = m.group(1).lower()
    d = http_get_json(f"https://api.dictionaryapi.dev/api/v2/entries/en/{urllib.parse.quote(word)}")
    if isinstance(d, list) and d:
        e = d[0]
        parts = []
        for mn in (e.get("meanings") or [])[:2]:
            pos = mn.get("partOfSpeech", "")
            defs = mn.get("definitions") or []
            if defs:
                parts.append(f"({pos}) {defs[0].get('definition', '')}")
        if parts:
            return f"{e.get('word', word)}: " + " ".join(parts)
    return None


def fetch_recipe(query: str) -> str | None:
    q = query.strip()
    m_for = re.search(r"(?:recipe|ingredients(?:\s+do\s+i\s+need)?)\s+for\s+([a-zA-Z0-9 '-]{2,40})", q, re.I)
    m_make = not m_for and re.search(r"how\s+(?:do\s+(?:i|you)|to)\s+(?:make|cook|bake|boil)\s+([a-zA-Z0-9 '-]{2,40})", q, re.I)
    m_rev = not m_for and not m_make and re.match(r"^\s*(?:(?:easy|quick|simple|best|homemade)\s+)?([a-zA-Z0-9 '-]{2,36}?)\s+recipe\b", q, re.I)
    dish = (m_for and m_for.group(1)) or (m_make and m_make.group(1)) or (m_rev and m_rev.group(1)) or ""
    dish = re.sub(r"\b(?:properly|at home|easily|quickly|from scratch)\b", "", dish, flags=re.I).strip(" ?.,'\"")
    dish = re.sub(r"^(?:a|an|some|the)\s+", "", dish, flags=re.I).strip()
    if len(dish) < 2:
        return None
    d = http_get_json("https://www.themealdb.com/api/json/v1/1/search.php?" + urllib.parse.urlencode({"s": dish}))
    if not isinstance(d, dict) or not d.get("meals"):
        parts = dish.split()
        if len(parts) > 1 and len(parts[-1]) >= 4:
            d = http_get_json("https://www.themealdb.com/api/json/v1/1/search.php?" + urllib.parse.urlencode({"s": parts[-1]}))
    if not isinstance(d, dict) or not d.get("meals"):
        return None
    meal = d["meals"][0]
    mname = meal.get("strMeal", "")
    # Strict relevance check: e.g. reject unrelated match on "invisible quantum rocks"!
    if not is_relevant(dish, mname):
        return None
    ings = [(meal.get(f"strIngredient{i}") or "").strip() for i in range(1, 9)]
    ings = [x for x in ings if x]
    return f"{mname} (Key ingredients: {', '.join(ings[:6])}). {meal.get('strInstructions', '')}"


def fetch_tvmaze(query: str) -> str | None:
    m = re.search(r"\b(?:tv\s+show|the\s+show|series)\s+(?:called\s+)?([a-zA-Z0-9 :'-]{2,40})", query, re.I)
    if not m:
        return None
    q = re.sub(r"\s+about\s*$", "", m.group(1).strip(" ?.,"), flags=re.I).strip()
    d = http_get_json("https://api.tvmaze.com/singlesearch/shows?" + urllib.parse.urlencode({"q": q}))
    if isinstance(d, dict) and d.get("name"):
        if not is_relevant(q, d["name"]):
            return None
        yr = (d.get("premiered") or "")[:4]
        rat = d.get("rating", {}).get("average")
        genres = ", ".join((d.get("genres") or [])[:3])
        hdr = f"{d['name']} ({yr}, {genres}{f', rating {rat}/10' if rat else ''}): "
        return hdr + (d.get("summary") or "")
    return None


def fetch_openlibrary(query: str) -> str | None:
    m_pub = re.match(r"^\s*when\s+was\s+(.+?)\s+(?:first\s+)?(?:published|written)\b", query, re.I)
    m = m_pub or re.search(r"\b(?:who wrote|author of|novel|book called|book titled)\s+(?:the\s+book\s+|the\s+novel\s+)?([a-zA-Z0-9 :'-]{2,45})", query, re.I)
    if not m:
        return None
    q = m.group(1).strip(" ?.,")
    d = http_get_json("https://openlibrary.org/search.json?" + urllib.parse.urlencode({"q": q, "limit": 1}))
    if isinstance(d, dict) and d.get("docs"):
        doc = d["docs"][0]
        title = doc.get("title", "")
        if not is_relevant(q, title):
            return None
        authors = ", ".join((doc.get("author_name") or ["Unknown"])[:2])
        yr = doc.get("first_publish_year", "")
        return f'Book: "{title}" by {authors}' + (f" (first published {yr})." if yr else ".")
    return None


def fetch_news_rss(query: str) -> str | None:
    """Universal worldwide Google News RSS fetcher (handles ANY country, city, or topic cleanly)."""
    q = query.strip(" ?.!\"'")
    q_clean = re.sub(r"^(?:please\s+)?(?:give me|show me|tell me|what'?s|what is|what was|get me)\s+", "", q, flags=re.I).strip()
    is_general_news = bool(re.match(
        r"^(?:the\s+)?(?:latest|current|today'?s|top|breaking)?\s*(?:world\s+)?(?:news|headlines|going on)(?:\s+(?:today|now|world))?$",
        q_clean, re.I,
    ))
    if is_general_news:
        url = "https://news.google.com/rss?hl=en-US&gl=US&ceid=US:en"
    else:
        # Strip universal filler ("latest news in / about / from") so ANY country or topic
        # (Japan, Brazil, Britain, India, Poland, Formula 1, SpaceX...) searches cleanly!
        topic = re.sub(
            r"^(?:the\s+)?(?:latest|current|today'?s|top|breaking)?\s*(?:news|headlines)\s*(?:in|from|about|on|for)?\s*",
            "", q_clean, flags=re.I,
        ).strip()
        topic = re.sub(r"\b(?:news|headlines)\s*$", "", topic, flags=re.I).strip()
        url = "https://news.google.com/rss/search?" + urllib.parse.urlencode({"q": topic or q_clean, "hl": "en-US", "gl": "US", "ceid": "US:en"})
    raw = http_get_bytes(url, timeout=4.5)
    if not raw:
        return None
    try:
        root = ET.fromstring(raw)
        heads = []
        for it in root.findall(".//item")[:5]:
            t = (it.findtext("title") or "").strip()
            # Clean publisher domain clutter (e.g. " - www.europeantour.com")
            t = re.sub(r"\s+-\s+(?:www\.)?[a-z0-9.-]+\.[a-z]{2,}\s*$", "", t, flags=re.I)
            pub = (it.findtext("pubDate") or "").strip()
            dm = re.search(r",\s*(\d+\s+[A-Za-z]{3})", pub)
            dtag = f" [{dm.group(1)}]" if dm else ""
            if t and (is_general_news or is_relevant(q, t)):
                heads.append(f"{t}{dtag}.")
            if len(heads) >= 3:
                break
        if heads:
            return "Latest: " + " ".join(heads)
    except Exception:
        return None
    return None


def _fetch_wiki_incumbent(title: str) -> str | None:
    """Read live |incumbent= or |current= from Wikipedia's lead infobox wikitext."""
    d = http_get_json(
        "https://en.wikipedia.org/w/api.php?"
        + urllib.parse.urlencode({
            "action": "query", "titles": title, "prop": "revisions",
            "rvprop": "content", "rvsection": 0, "rvslots": "main",
            "format": "json", "formatversion": 2,
        }),
        timeout=3.0,
    )
    pages = (d.get("query") or {}).get("pages") if isinstance(d, dict) else None
    if not pages:
        return None
    revs = pages[0].get("revisions") or []
    if not revs:
        return None
    wt = ((revs[0].get("slots") or {}).get("main") or {}).get("content") or ""
    m = re.search(r"^\|\s*(?:incumbent|current_holder|officeholder)\s*=\s*(.+)$", wt, re.I | re.M)
    if not m:
        return None
    raw = m.group(1)
    # Extract first wikilink [[Target|Display]] or [[Name]]
    lm = re.search(r"\[\[(?:[^|\]]+\|)?([^\]]+)\]\]", raw)
    name = (lm.group(1) if lm else re.sub(r"\{\{[^}]+\}\}|<[^>]+>", "", raw)).strip(" []|'*")
    if 3 <= len(name) <= 48 and not re.search(r"^(?:vacant|none|file:|image:)", name, re.I):
        return name
    return None


MEDIA_LEAD_RE = re.compile(
    r"\b(?:book|autobiography|novel|short story|film|movie|album|song|single by|"
    r"band|sitcom|tv series|television series|comic|poem|ep by)\b",
    re.I,
)


def _extract_best_wiki_passage(query: str, title: str, text: str,
                               is_why: bool, is_num: bool, is_how: bool, is_who_act: bool) -> str | None:
    """Universal zero-LLM extractive QA: scores full-article sections & sentences against any question."""
    ql = query.lower().strip(" ?!.")
    q_words = [
        w for w in re.findall(r"[a-z0-9]{3,}", ql)
        if w not in STOPWORDS and w not in {"make", "makes", "most", "much", "many", "really", "can"}
    ]
    cues = set(q_words)
    if re.search(r"\b(?:smell|stink|odor|odour)\b", ql):
        cues.update(["odor", "odour", "smell", "sulfide", "sulphide", "sulfur", "mercaptan"])
    if re.search(r"\b(?:tall|height|high)\b", ql):
        cues.update(["elevation", "height", "meters", "metres", "feet", "above sea level"])
    if re.search(r"\b(?:cry|tears)\b", ql):
        cues.update(["tear", "tears", "eye", "irritat", "lachrym"])
    if re.search(r"\b(?:warm|cold|freez)\b", ql):
        cues.update(["insulat", "blubber", "feather", "heat", "thermoregulat", "warm"])
    if re.search(r"\b(?:fast|speed|fastest)\b", ql):
        cues.update(["speed", "km/h", "mph", "m/s", "metres per second", "meters per second", "fastest"])
    if re.search(r"\b(?:far|distance)\b", ql):
        cues.update(["distance", "km", "kilometre", "kilometer", "mile", "average"])
    if re.search(r"\b(?:invented|inventor|created|creator|founded|discovered)\b", ql):
        cues.update(["invented", "inventor", "patent", "created", "developed", "founded", "discovered"])
    if re.search(r"\b(?:f1)\b", ql):
        cues.update(["formula", "grand prix", "wins", "record"])

    want_speed = bool(re.search(r"\bhow\s+fast\b", ql))
    want_dist = bool(re.search(r"\bhow\s+(?:far|tall|high|deep|long)\b", ql))
    want_when = bool(re.match(r"^when\b", ql))
    want_count = bool(re.search(r"\bhow\s+many\b", ql))

    tl = title.lower()
    aspect_cues = {w for w in cues if w not in tl and (len(w) < 4 or w[:4] not in tl)}

    cur_sec = "intro"
    best_score = -1.0
    best_snip = ""
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if line.startswith("==") and line.endswith("=="):
            cur_sec = line.strip("= ").lower()
            if cur_sec in {"references", "external links", "see also", "further reading", "notes", "bibliography"}:
                break
            continue
        if len(line) < 40:
            continue
        sec_bonus = 0.0
        for w in aspect_cues:
            if w in cur_sec:
                sec_bonus += 8.0
        if cur_sec == "intro":
            sec_bonus += 6.5
        elif sec_bonus == 0.0:
            # Never jump to an unrelated deep anecdote unless a section heading directly matches!
            continue
        sents = [s.strip() for s in re.split(r"(?<=[.!?])\s+", line) if len(s.strip()) >= 25]
        for i, s in enumerate(sents):
            sl = s.lower()
            score = sec_bonus
            matched = 0
            for w in (aspect_cues or cues):
                if w in sl or (len(w) >= 5 and w[:-1] in sl):
                    matched += 1
                    score += 3.0 if w in q_words else 2.2
            if matched == 0 and cur_sec != "intro":
                continue
            # Only apply intent bonuses when sentence actually touches the question's aspect (or no aspect words exist)
            has_aspect = (matched > 0) or (not aspect_cues)
            if is_why and has_aspect and re.search(r"\b(?:because|caused by|due to|result of|produced by|released?|comes? from|attributed to|contains?|trigger|irritat|scatter|oxide|iron|gives? it)\b", sl):
                score += 3.5
            if is_num:
                if want_speed and re.search(r"\b\d[\d,.]*\s*(?:km/h|mph|m/s|metres per second|meters per second|kilomet)", sl):
                    score += 7.0
                elif want_dist and re.search(r"\b\d[\d,.]*\s*(?:km|kilomet|mile|metre|meter|feet|ft|m\b|au\b)", sl):
                    score += 7.0
                elif want_when and re.search(r"\b(?:1[0-9]{3}|20[0-2][0-9])\b", sl):
                    score += 6.0
                elif want_count and re.search(r"\b\d[\d,]*\s+[a-z]{3,}", sl) and not re.search(r"\b\d+\s*%", sl):
                    score += 6.0
                elif not (want_speed or want_dist or want_when or want_count) and re.search(r"\b\d[\d,.]*\b", sl):
                    score += 4.0
            if is_how and has_aspect and re.search(r"\b(?:by |through |using |traps?|layer|insulat|mechanism|allows?|helps?)\b", sl):
                score += 2.5
            if is_who_act and re.search(r"\b(?:record|most|won|wins|invented|inventor|patent|created|developed|designed|led by|founded|by [A-Z])\b", s):
                score += 5.5
            if cur_sec == "intro" and i == 0:
                score += 1.2
            if score > best_score:
                best_score = score
                nxt = (" " + sents[i + 1]) if (i + 1 < len(sents) and len(s) < 220) else ""
                best_snip = (s + nxt).strip()
    return best_snip or None


def fetch_wikipedia_summary(query: str) -> str | None:
    ql_orig = query.strip().lower()
    want_person = bool(re.match(r"^who\s+(?:is|was)\b", ql_orig))
    is_why = bool(re.match(r"^(?:why\b|what\s+causes?\b)", ql_orig))
    is_num = bool(re.match(r"^(?:how\s+(?:many|tall|high|far|fast|long|old|big|heavy|deep)|when\b)", ql_orig))
    is_how = bool(re.match(r"^how\s+(?:do|does|did|can|to)\b", ql_orig))
    is_who_act = bool(re.match(r"^who\s+(?:won|has\s+won|holds|invented|created|discovered|built|founded|made)\b", ql_orig))
    is_specific_qa = is_why or is_num or is_how or is_who_act
    want_non_media = is_specific_qa and not re.search(r"\b(?:book|novel|movie|film|album|song|band|show)\b", ql_orig)

    if is_why:
        q = ql_orig.strip(" ?.!\"'")
    else:
        q = re.sub(
            r"^(?:who\s+(?:is|was|has\s+won|won|holds|invented|painted|wrote|composed|created|discovered|built|founded|made)|what\s+(?:is|are|was|were)|how\s+(?:many|tall|high|far|fast|long|old|big|heavy|deep)\s+(?:is|are|was|were|does|do)|how\s+(?:do|does|did|can|to)|when\s+(?:did|was|were)|where\s+is|tell\s+me\s+about|explain|define|is\s+)",
            "", query.strip(), flags=re.I,
        )
        q = re.sub(r"\b(?:still alive|alive|dead|died|current|currently|right now)\b", "", q, flags=re.I).strip(" ?.!\"'")
        q = re.sub(r"^(?:the|a|an)\s+", "", q, flags=re.I).strip()

    # Universal shorthand normalization: "<Country> <Office>" -> "<Office> of <Country>"
    om = re.match(
        r"^([A-Za-z][A-Za-z .'-]{1,28}?)\s+(president|prime minister|chancellor|monarch|king|queen|emperor|premier)$",
        q, re.I,
    )
    if om:
        ctry, role = om.group(1).strip(), om.group(2).strip()
        if ctry.lower() in {"us", "usa", "u.s.", "american"}:
            ctry = "the United States"
        elif ctry.lower() in {"uk", "u.k.", "british", "britain"}:
            ctry = "the United Kingdom"
        q = f"{role} of {ctry}"

    if len(q) < 3 or q.lower() in {"hi", "hey", "hello", "president", "king", "queen", "prime minister", "it", "it now", "now"}:
        return None

    person_parts = [w.lower() for w in re.findall(r"[A-Za-z]{2,}", q)] if want_person else []
    strict_two_name = want_person and len(person_parts) == 2 and not re.search(r"\b(?:president|minister|king|queen|pope|ceo|champion)\b", q, re.I)

    sr = http_get_json(
        "https://en.wikipedia.org/w/api.php?"
        + urllib.parse.urlencode({"action": "query", "list": "search", "srsearch": q, "srlimit": 5, "format": "json"})
    )
    hits = sr.get("query", {}).get("search", []) if isinstance(sr, dict) else []
    if not hits:
        return None

    # For specific factual questions, prefer canonical root article when a query noun matches title directly
    if is_specific_qa:
        qw = [w for w in re.findall(r"[a-z0-9]{3,}", ql_orig) if w not in STOPWORDS]
        hits = sorted(
            hits,
            key=lambda h: (
                0 if any(w == h.get("title", "").lower() or w.rstrip("s") == h.get("title", "").lower() for w in qw) else 1,
                len(re.findall(r"[a-z0-9]{3,}", h.get("title", "").lower())),
            ),
        )

    for h in hits[:4]:
        title = h.get("title", "")
        if re.search(r"\bin \d{4}\b", title) and not re.search(r"\b\d{4}\b", ql_orig):
            continue
        if is_specific_qa and not want_person:
            ex = http_get_json(
                "https://en.wikipedia.org/w/api.php?"
                + urllib.parse.urlencode({
                    "action": "query", "titles": title, "prop": "extracts",
                    "explaintext": 1, "format": "json", "formatversion": 2,
                }),
                timeout=4.5,
            )
            pages = (ex.get("query") or {}).get("pages") if isinstance(ex, dict) else None
            full_text = (pages[0].get("extract") or "").strip() if pages else ""
            if not full_text or "may refer to:" in full_text[:160]:
                continue
            lead = full_text.split("\n")[0]
            if want_non_media and MEDIA_LEAD_RE.search(lead[:220]):
                continue
            if not is_why and not is_relevant(q, title, full_text[:800]):
                continue
            passage = _extract_best_wiki_passage(query, title, full_text, is_why, is_num, is_how, is_who_act)
            if passage:
                return passage
            continue

        summ = http_get_json(
            "https://en.wikipedia.org/api/rest_v1/page/summary/" + urllib.parse.quote(title.replace(" ", "_"))
        )
        if not isinstance(summ, dict) or summ.get("type") == "disambiguation":
            continue
        ext = (summ.get("extract") or "").strip()
        if not ext:
            continue
        if want_non_media and MEDIA_LEAD_RE.search(ext[:200]):
            continue
        if strict_two_name:
            hay = (title + " " + ext[:220]).lower()
            if not all(p in hay for p in person_parts):
                continue
        if is_relevant(q, title, ext):
            if want_person and re.search(r"\b(?:president|prime minister|chancellor|monarch|governor|mayor|pope|secretary)\b", title, re.I):
                inc = _fetch_wiki_incumbent(title)
                if inc and inc.lower() not in ext.lower():
                    return f"The current {title} is {inc}. {ext}"
            return ext
    return None


def fetch_ddg_instant(query: str) -> str | None:
    d = http_get_json(
        "https://api.duckduckgo.com/?"
        + urllib.parse.urlencode({"q": query, "format": "json", "no_html": 1, "skip_disambig": 1})
    )
    if not isinstance(d, dict):
        return None
    heading = d.get("Heading") or ""
    for key in ("AbstractText", "Answer", "Definition"):
        val = (d.get(key) or "").strip()
        if len(val) >= 12 and is_relevant(query, heading, val):
            return val
    return None


NEWS_RE = re.compile(
    r"\b(?:news|headline|latest|today|yesterday|who won|play last|played last|"
    r"last match|last game|score|champion|championship|2026|2027|going on)\b",
    re.I,
)


def resolve_pages(query: str) -> list[str]:
    """Resolve query into 1..5 clean <=460B ASCII pages, or [] on strict miss (ERR:SKIP)."""
    q = query.strip()
    if not q:
        return []
    ql = q.lower().strip(" ?!.'\"")
    if len(ql) < 3 or ql in {"hi", "hey", "hello", "yo", "more", "what", "who is it", "who is it now", "who is president"}:
        return []

    # 0. Live Clock & World Time (UTC/GMT/EST/PST or any Earth city via Open-Meteo timezone)
    ans = fetch_live_time(q)
    if ans:
        return paginate_ascii(ans)

    # 1. Weather (universal across all 195+ countries; supports any word order, today/tomorrow/5-day!)
    if re.search(r"\b(?:weather|forecast|temperature|raining|snowing|umbrella|degrees|outside|how\s+(?:cold|hot|warm))\b", ql):
        ans = fetch_weather(q)
        return paginate_ascii(ans) if ans else []

    # 2. Live currency conversion
    ans = fetch_currency(q)
    if ans:
        return paginate_ascii(ans)

    # 3. Live crypto spot price
    if re.search(r"\b(?:price|worth|bitcoin|btc|ethereum|eth|solana|dogecoin)\b", ql):
        ans = fetch_crypto_price(q)
        if ans:
            return paginate_ascii(ans)

    # 4. Crisp English dictionary
    ans = fetch_dictionary(q)
    if ans:
        return paginate_ascii(ans)

    # 5. Recipes (strict relevance check; rejects nonsense recipes -> ERR:SKIP!)
    if re.search(r"\b(?:recipe|cook|bake|ingredients|how\s+(?:do\s+(?:i|you)|to)\s+make)\b", ql):
        ans = fetch_recipe(q)
        return paginate_ascii(ans) if ans else []

    # 6. TV shows
    if re.search(r"\b(?:tv\s+show|the\s+show|series)\b", ql):
        ans = fetch_tvmaze(q)
        if ans:
            return paginate_ascii(ans)

    # 7. Books & authors
    if re.search(r"\b(?:who wrote|author of|novel|book called|book titled)\b", ql) or re.match(r"^when\s+was\s+.+\s+(?:published|written)\b", ql):
        ans = fetch_openlibrary(q)
        if ans:
            return paginate_ascii(ans)

    # 8. Sports standings & exact scoreboard -> News RSS fallback ONLY for sports/news/recency!
    if re.search(r"\b(?:standings|league position|league table|table|position|what place|top of|leading|f1 champion|formula 1 champion|drivers champion)\b", ql) or re.search(r"\bwhere\s+(?:is|are)\s+.+\s+in\s+(?:the\s+)?(?:league|premier league|la liga|table|standings)\b", ql):
        ans = fetch_espn_standings(q)
        if ans:
            return paginate_ascii(ans)

    if re.search(r"\b(?:play last|played last|last match|last game|score|fixture|win|won|lose|lost|next|premier league|epl|champions league|nba|nfl|man utd|man united|liverpool|arsenal|chelsea|man city|tottenham|spurs|newcastle|barcelona|real madrid|lakers|celtics|chiefs)\b", ql) or re.search(r"\bhow\s+did\s+.+\s+do\b", ql):
        ans = fetch_espn_sports(q)
        if ans:
            return paginate_ascii(ans)

    if NEWS_RE.search(ql):
        ans = fetch_news_rss(q)
        if ans:
            return paginate_ascii(ans)

    # 9. Up-to-date Wikipedia REST (strict keyword relevance) -> DuckDuckGo Instant
    #    NEVER falls back to News RSS on non-news queries -> clean ERR:SKIP on miss!
    ans = fetch_wikipedia_summary(q)
    if ans:
        return paginate_ascii(ans)
    ans = fetch_ddg_instant(q)
    if ans:
        return paginate_ascii(ans)
    return []


def resolve_query(query: str) -> str:
    pages = resolve_pages(query)
    return pages[0] if pages else "ERR:SKIP"


_PENDING_PAGES_LOCK = threading.Lock()
_PENDING_PAGES: list[str] = []


def handle_client(conn: socket.socket, addr: tuple[str, int]) -> None:
    print(f"[SIO1-BRIDGE] Client connected: {addr}", flush=True)
    buf = b""
    try:
        while True:
            chunk = conn.recv(256)
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode("ascii", errors="ignore").strip()
                if not text:
                    continue
                if text == "PING":
                    conn.sendall(b"PONG\x04")
                elif text == "NEXT":
                    with _PENDING_PAGES_LOCK:
                        ans = _PENDING_PAGES.pop(0) if _PENDING_PAGES else "ERR:END"
                    conn.sendall(ans.encode("ascii", errors="ignore") + b"\x04")
                elif text.startswith("Q:"):
                    q = text[2:].strip()
                    print(f"[SIO1-BRIDGE] Q: {q}", flush=True)
                    pages = resolve_pages(q)
                    with _PENDING_PAGES_LOCK:
                        if pages:
                            ans = pages[0]
                            _PENDING_PAGES[:] = pages[1:]
                        else:
                            ans = "ERR:SKIP"
                            _PENDING_PAGES.clear()
                        rem = len(_PENDING_PAGES)
                    payload = ans.encode("ascii", errors="ignore") + b"\x04"
                    conn.sendall(payload)
                    print(f"[SIO1-BRIDGE] A ({len(payload)} B, +{rem} pages): {ans[:95]}", flush=True)
    except Exception as exc:
        print(f"[SIO1-BRIDGE] Client error: {exc}", flush=True)
    finally:
        conn.close()
        print(f"[SIO1-BRIDGE] Client disconnected: {addr}", flush=True)


def run_connect(host: str, port: int) -> None:
    """Auto-reconnecting TCP client mode for PCSX-Redux SIO1 Server (Raw mode!)."""
    print(f"[SIO1-BRIDGE] Connecting to PCSX-Redux SIO1 Server at {host}:{port} (Raw mode; Ctrl+C to stop)...", flush=True)
    waiting_logged = False
    try:
        while True:
            try:
                sock = socket.create_connection((host, port), timeout=3.0)
                sock.settimeout(None)
                waiting_logged = False
                handle_client(sock, (host, port))
            except (ConnectionRefusedError, TimeoutError, OSError):
                if not waiting_logged:
                    print(f"[SIO1-BRIDGE] Waiting for PCSX-Redux SIO1 Server on {host}:{port} (enable Configuration -> Emulation -> SIO1 Server: ON, Mode: Raw, Port: {port})...", flush=True)
                    waiting_logged = True
            time.sleep(1.0)
    except KeyboardInterrupt:
        print("\n[SIO1-BRIDGE] Shutting down.", flush=True)


def run_server(host: str, port: int) -> None:
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((host, port))
    srv.listen(4)
    print(f"[SIO1-BRIDGE] Listening on {host}:{port} (zero-LLM universal SIO1 bridge; Ctrl+C to stop)", flush=True)
    try:
        while True:
            conn, addr = srv.accept()
            t = threading.Thread(target=handle_client, args=(conn, addr), daemon=True)
            t.start()
    except KeyboardInterrupt:
        print("\n[SIO1-BRIDGE] Shutting down.", flush=True)
    finally:
        srv.close()


def main() -> None:
    ap = argparse.ArgumentParser(description="PSXGPT 4.0 Universal SIO1 TCP Raw Factual Bridge (Zero Cloud LLM)")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=6699)
    ap.add_argument("--listen", action="store_true",
                    help="Run as TCP server instead of connecting to PCSX-Redux SIO1 Server (for custom TCP clients / ESP32 tests)")
    args = ap.parse_args()
    if args.listen:
        run_server(args.host, args.port)
    else:
        run_connect(args.host, args.port)


if __name__ == "__main__":
    main()
