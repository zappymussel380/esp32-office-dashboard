"""Media stack for the Media page: downloads (qBittorrent + SABnzbd), upcoming episodes (Sonarr) and
movies (Radarr), and Jellyfin library counts. Each service is polled on its own, so one being down
only blanks its own part (each part carries "ok")."""
import datetime as dt
import logging
import time

import httpx

from . import Poller

log = logging.getLogger("dash.media")


def _epoch(iso: str | None) -> int | None:
    if not iso:
        return None
    try:
        return int(dt.datetime.fromisoformat(iso.replace("Z", "+00:00")).timestamp())
    except ValueError:
        return None


def _hms(s: str) -> int:
    """SABnzbd timeleft "1:02:03" (or "1:02:03:04" with days) -> seconds."""
    try:
        parts = [int(p) for p in s.split(":")]
    except (AttributeError, ValueError):
        return -1
    secs = 0
    for p, mul in zip(reversed(parts), (1, 60, 3600, 86400)):
        secs += p * mul
    return secs


def parse_qbit(torrents: list, info: dict) -> dict:
    items = [{"n": (t.get("name") or "?")[:44], "p": round(100 * (t.get("progress") or 0)),
              "eta": int(t.get("eta") or -1) if (t.get("eta") or 0) < 8640000 else -1, "src": "qbit"}
             for t in torrents]
    return {"down": int(info.get("dl_info_speed") or 0), "up": int(info.get("up_info_speed") or 0),
            "n": len(torrents), "items": items}


def parse_sab(q: dict) -> dict:
    q = q.get("queue", q)
    slots = [s for s in q.get("slots") or [] if (s.get("status") or "").lower() not in ("paused",)]
    items = [{"n": (s.get("filename") or "?")[:44], "p": int(float(s.get("percentage") or 0)),
              "eta": _hms(s.get("timeleft") or ""), "src": "sab"} for s in slots]
    return {"down": int(float(q.get("kbpersec") or 0) * 1024), "n": int(q.get("noofslots") or len(slots)),
            "items": items, "paused": bool(q.get("paused"))}


def merge_dl(qb: dict | None, sab: dict | None) -> dict:
    items, down, up, n = [], 0, 0, 0
    for part in (qb, sab):
        if part:
            items += part["items"]
            down += part.get("down", 0)
            up += part.get("up", 0)
            n += part["n"]
    items.sort(key=lambda i: (i["eta"] < 0, i["eta"]))  # soonest finish first, unknown last
    return {"down": down, "up": up, "n": n, "items": items[:3], "ok": qb is not None or sab is not None,
            "src": [s for s, p in (("qbit", qb), ("sab", sab)) if p is not None]}


def parse_sonarr(cal: list, now: float) -> list:
    out = []
    for e in cal:
        t = _epoch(e.get("airDateUtc"))
        if t is None or t < now - 86400:
            continue
        se, ep = e.get("seasonNumber"), e.get("episodeNumber")
        tag = f"S{se:02d}E{ep:02d}" if isinstance(se, int) and isinstance(ep, int) else ""
        series = (e.get("series") or {}).get("title") or e.get("seriesTitle") or "?"
        out.append({"s": series[:30], "e": tag, "t": t, "f": bool(e.get("hasFile"))})
    out.sort(key=lambda x: x["t"])
    return out[:4]


def parse_radarr(cal: list, now: float) -> list:
    out = []
    for m in cal:
        best = None
        for key, kind in (("digitalRelease", "digital"), ("physicalRelease", "disc"), ("inCinemas", "cinema")):
            t = _epoch(m.get(key))
            if t is not None and t >= now - 86400 and (best is None or t < best[0]):
                best = (t, kind)
        if best:
            out.append({"n": (m.get("title") or "?")[:32], "t": best[0], "k": best[1], "f": bool(m.get("hasFile"))})
    out.sort(key=lambda x: x["t"])
    return out[:3]


class MediaSource(Poller):
    name = "media"
    interval = 60.0

    def __init__(self, settings):
        super().__init__(settings)
        g = settings.get
        self.qbit = (g("QBIT_URL") or "").rstrip("/")
        self.qbit_user, self.qbit_pass = g("QBIT_USER"), g("QBIT_PASS")
        self.sab, self.sab_key = (g("SAB_URL") or "").rstrip("/"), g("SAB_KEY")
        self.sonarr, self.sonarr_key = (g("SONARR_URL") or "").rstrip("/"), g("SONARR_KEY")
        self.radarr, self.radarr_key = (g("RADARR_URL") or "").rstrip("/"), g("RADARR_KEY")
        self.jf = (g("JELLYFIN_URL") or "http://jellyfin.lan:8096").rstrip("/")
        self.jf_key = g("JELLYFIN_KEY")
        self.client = httpx.AsyncClient(timeout=8)
        self.slow_at = 0.0
        self.slow: dict = {}

    async def close(self):
        await self.client.aclose()

    async def _try(self, what, coro):
        try:
            return await coro
        except Exception as e:  # noqa: BLE001 - one service down must not blank the others
            log.warning("media %s failed: %s", what, e)
            return None

    async def _qbit(self):
        if not self.qbit:
            return None
        hdr = {"Referer": self.qbit}
        r = await self.client.get(f"{self.qbit}/api/v2/transfer/info", headers=hdr)
        if r.status_code == 403 and self.qbit_user:
            lr = await self.client.post(f"{self.qbit}/api/v2/auth/login", headers=hdr,
                                        data={"username": self.qbit_user, "password": self.qbit_pass or ""})
            lr.raise_for_status()
            r = await self.client.get(f"{self.qbit}/api/v2/transfer/info", headers=hdr)
        r.raise_for_status()
        t = await self.client.get(f"{self.qbit}/api/v2/torrents/info", headers=hdr,
                                  params={"filter": "downloading", "sort": "dlspeed", "reverse": "true"})
        t.raise_for_status()
        return parse_qbit(t.json(), r.json())

    async def _sab(self):
        if not self.sab:
            return None
        r = await self.client.get(f"{self.sab}/api", params={"mode": "queue", "output": "json", "apikey": self.sab_key})
        r.raise_for_status()
        return parse_sab(r.json())

    async def _arr(self, base, key, start, end):
        h = {"X-Api-Key": key}
        cal = await self.client.get(f"{base}/api/v3/calendar", headers=h,
                                    params={"start": start, "end": end, "includeSeries": "true"})
        cal.raise_for_status()
        q = await self.client.get(f"{base}/api/v3/queue/status", headers=h)
        q.raise_for_status()
        return cal.json(), int(q.json().get("totalCount") or 0)

    async def _jf_counts(self):
        r = await self.client.get(f"{self.jf}/Items/Counts", headers={"Authorization": f'MediaBrowser Token="{self.jf_key}"'})
        r.raise_for_status()
        c = r.json()
        return {"mv": c.get("MovieCount", 0), "sr": c.get("SeriesCount", 0), "ep": c.get("EpisodeCount", 0)}

    async def poll(self, state):
        now = time.time()
        qb, sab = await self._try("qbit", self._qbit()), await self._try("sab", self._sab())
        out = {"dl": merge_dl(qb, sab)}
        if now - self.slow_at >= 900 or not self.slow:  # calendars and counts change slowly
            day = dt.datetime.now(dt.timezone.utc)
            s = (day - dt.timedelta(days=1)).date().isoformat()
            tv = await self._try("sonarr", self._arr(self.sonarr, self.sonarr_key, s,
                                                      (day + dt.timedelta(days=45)).date().isoformat())) if self.sonarr else None
            mv = await self._try("radarr", self._arr(self.radarr, self.radarr_key, s,
                                                      (day + dt.timedelta(days=60)).date().isoformat())) if self.radarr else None
            lib = await self._try("jellyfin", self._jf_counts()) if self.jf_key else None
            self.slow = {
                "tv": {"next": parse_sonarr(tv[0], now), "q": tv[1], "ok": True} if tv else {"next": [], "q": 0, "ok": False},
                "mv": {"next": parse_radarr(mv[0], now), "q": mv[1], "ok": True} if mv else {"next": [], "q": 0, "ok": False},
                "lib": {**lib, "ok": True} if lib else {"ok": False},
            }
            self.slow_at = now
        out.update(self.slow)
        ok = out["dl"]["ok"] or any(v.get("ok") for v in self.slow.values())
        state.set_section("media", out, ok=ok)
        if not ok:
            raise RuntimeError("all media services unreachable")
