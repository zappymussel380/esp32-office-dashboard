"""Reads /var/lib/dash/claude.json written by dash-claude-collect on tortuga (read-only bind mount).

Section "claude": tok/usd today (inr/inr_mo/inr7 + fx rate when known), usd_mo this month, usd7 (last 7 days, oldest first), mdl (last model
used), and lim {h5, h5r, wk, wkr, ts} when the plan-limit fetch is enabled. Reset times are epochs:
the board turns them into "resets in 24m" with its own clock."""
import json
import time

from . import Poller

MAX_AGE = 10 * 60      # collector runs every 2 min
LIMITS_STALE = 30 * 60  # older limits are still shown, marked by their age on the board


def to_section(doc: dict, now: float) -> tuple[dict, bool]:
    fresh = now - doc.get("ts", 0) < MAX_AGE
    out = {
        "tok": int(doc.get("tok", 0)),
        "usd": round(float(doc.get("usd", 0.0)), 2),
        "usd_mo": round(float(doc.get("usd_mo", 0.0)), 2),
        "usd7": [round(float(x), 2) for x in (doc.get("usd7") or [])][-7:],
        "mdl": str(doc.get("model") or "")[:20],
    }
    if isinstance(doc.get("fx"), (int, float)) and doc.get("inr") is not None:  # rupees, at the day's reference rate
        out["fx"] = round(float(doc["fx"]), 2)
        out["inr"] = int(doc["inr"])
        out["inr_mo"] = int(doc.get("inr_mo") or 0)
        out["inr7"] = [int(x) for x in (doc.get("inr7") or [])][-7:]
    lim = doc.get("lim")
    if isinstance(lim, dict) and "h5" in lim:
        out["lim"] = {k: int(lim[k]) for k in ("h5", "h5r", "wk", "wkr", "ts") if isinstance(lim.get(k), (int, float))}
        out["lim"]["old"] = now - lim.get("ts", 0) > LIMITS_STALE
    return out, fresh


class ClaudeSource(Poller):
    name = "claude"
    interval = 60.0

    def __init__(self, settings):
        super().__init__(settings)
        self.path = settings.get("DASH_CLAUDE_JSON", "/var/lib/dash/claude.json")

    async def poll(self, state):
        with open(self.path) as f:
            doc = json.load(f)
        sec, fresh = to_section(doc, time.time())
        state.set_section("claude", sec, ok=fresh)
        if not fresh:
            raise RuntimeError(f"claude.json is {int(time.time() - doc.get('ts', 0))}s old")
