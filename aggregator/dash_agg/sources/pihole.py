"""Pi-hole v6 (tiadallma): stats + 24 h sparkline, and the 'pause blocking 5 min' action.

One reused session (X-FTL-SID), re-auth on 401. A rejected password backs off 15 min so we never
trip Pi-hole's login rate limit. Only writes: POST /api/dns/blocking with a timer (pause).
"""
import time

import httpx

from . import Poller


class AuthRejected(Exception):
    pass


def spark(history: list, hours: int = 24) -> list:
    """10-minute buckets -> hourly query totals for the last `hours` hours (oldest first)."""
    if not history:
        return []
    end = max(h["timestamp"] for h in history)
    out = [0] * hours
    for h in history:
        idx = hours - 1 - int((end - h["timestamp"]) // 3600)
        if 0 <= idx < hours:
            out[idx] += int(h.get("total") or 0)
    return out


def parse(summary: dict, blocking: dict, history: list) -> dict:
    q = summary.get("queries") or {}
    return {
        "q": int(q.get("total") or 0),
        "b": int(q.get("blocked") or 0),
        "pct": round(float(q.get("percent_blocked") or 0), 1),
        "cl": int((summary.get("clients") or {}).get("active") or 0),
        "on": blocking.get("blocking") == "enabled",
        "until": int(time.time() + blocking["timer"]) if blocking.get("timer") else None,
        "spark": spark(history),
    }


class PiholeSource(Poller):
    name = "pihole"
    interval = 30.0

    def __init__(self, settings):
        super().__init__(settings)
        self.base = settings.get("PIHOLE_URL", "http://pihole.lan").rstrip("/")
        self.pw = settings.get("PIHOLE_PASSWORD")
        self.sid = None
        self.no_auth_until = 0.0
        self.client = httpx.AsyncClient(timeout=8)

    async def login(self):
        if time.time() < self.no_auth_until:
            raise AuthRejected("login backing off after a rejected password")
        r = await self.client.post(f"{self.base}/api/auth", json={"password": self.pw})
        sess = (r.json() or {}).get("session") or {}
        if r.status_code in (401, 403) or not sess.get("valid") or not sess.get("sid"):
            self.no_auth_until = time.time() + 900
            raise AuthRejected(f"Pi-hole rejected the app password (HTTP {r.status_code})")
        self.sid = sess["sid"]

    async def req(self, method, path, **kw):
        for attempt in (0, 1):
            if not self.sid:
                await self.login()
            r = await self.client.request(method, f"{self.base}{path}", headers={"X-FTL-SID": self.sid}, **kw)
            if r.status_code == 401 and attempt == 0:
                self.sid = None
                continue
            r.raise_for_status()
            return r.json()

    async def poll(self, state):
        try:
            summary = await self.req("GET", "/api/stats/summary")
            blocking = await self.req("GET", "/api/dns/blocking")
            history = (await self.req("GET", "/api/history")).get("history") or []
        except AuthRejected as e:
            state.fail_sub("homelab", "pihole")
            state.raise_alert("pihole-auth", "warn", "homelab", "Pi-hole app password rejected")
            raise RuntimeError(str(e)) from e
        except Exception:
            state.fail_sub("homelab", "pihole")
            raise
        state.clear_alert("pihole-auth")
        state.merge_sub("homelab", "pihole", parse(summary, blocking, history))

    async def pause(self, seconds: int = 300) -> int:
        await self.req("POST", "/api/dns/blocking", json={"blocking": False, "timer": seconds})
        return int(time.time()) + seconds

    async def close(self):
        await self.client.aclose()
