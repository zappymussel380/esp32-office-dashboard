"""Jellyfin now-playing (shown on the ambient page only while something plays)."""
import httpx

from . import Poller


def parse(sessions: list) -> list:
    out = []
    for s in sessions:
        item = s.get("NowPlayingItem")
        if not item:
            continue
        name = item.get("Name") or "?"
        if item.get("SeriesName"):
            se, ep = item.get("ParentIndexNumber"), item.get("IndexNumber")
            tag = f"S{se:02d}E{ep:02d}  " if isinstance(se, int) and isinstance(ep, int) else ""
            title, sub = item["SeriesName"], f"{tag}{name}"
        else:
            title, sub = name, str(item.get("ProductionYear") or item.get("Type") or "")
        ps = s.get("PlayState") or {}
        run, pos = item.get("RunTimeTicks") or 0, ps.get("PositionTicks") or 0
        out.append({"user": s.get("UserName") or "?", "title": title[:40], "sub": sub[:48],
                    "pct": round(100 * pos / run) if run else 0, "paused": bool(ps.get("IsPaused"))})
    return out[:4]


class JellyfinSource(Poller):
    name = "jellyfin"
    interval = 30.0

    def __init__(self, settings):
        super().__init__(settings)
        self.base = settings.get("JELLYFIN_URL", "http://jellyfin.lan:8096").rstrip("/")
        self.key = settings.get("JELLYFIN_KEY")

    async def poll(self, state):
        try:
            async with httpx.AsyncClient(timeout=8) as c:
                # Jellyfin 12 only accepts the MediaBrowser auth header (X-Emby-Token / api_key -> 401)
                r = await c.get(f"{self.base}/Sessions", params={"activeWithinSeconds": 600},
                                headers={"Authorization": f'MediaBrowser Token="{self.key}"'})
                r.raise_for_status()
            state.set_field("ambient", "jf", parse(r.json()))
        except Exception:
            state.set_field("ambient", "jf", [])  # hide rather than show a stale "now playing"
            raise
