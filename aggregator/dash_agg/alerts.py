"""Phase 4: condition alerts evaluated from the merged state.

A condition (container red, WAN down, low balance, ...) gets an id `<key>@<since>` that stays the same
while the condition holds - the ESP acks ids in RTC memory, so it wakes once per new occurrence.
`since` is persisted so an aggregator restart doesn't mint new ids (and re-wake the board).
Event alerts (print done/failed, auth problems) are raised by the sources themselves.
"""
import json
import logging
import os
import time

from .sources import Poller

log = logging.getLogger("dash.alerts")
BAD_CTR = {"unhealthy", "exited", "dead", "restarting"}
INFO_TTL = 6 * 3600
STARTUP_GRACE = 180


def conditions(s: dict, wan_down_polls: int) -> dict:
    """key -> (sev, page, msg, wake)"""
    out = {}
    h = s.get("homelab", {})
    for c in h.get("ctr") or []:
        if c.get("h") in BAD_CTR:
            out[f"ctr-{c.get('name')}"] = ("crit", "services", f"{c.get('name')} ({c.get('lxc')}) {c.get('h')}", True)
    for d in h.get("drives") or []:
        if d.get("state") == "active" and d.get("smart") not in ("ok", None):
            out[f"smart-{d['name']}"] = ("crit", "storage", f"Drive {d['name']} SMART {d.get('smart')}", True)
    for a in h.get("arrays") or []:
        if a.get("ok") is False:
            out[f"array-{a['name']}"] = ("crit", "storage", f"Array {a['name']}: {a.get('note', 'problem')}", True)
    host = h.get("host")
    if isinstance(host, dict) and host.get("ok") is False:
        out["host-stale"] = ("warn", "storage", "Host collector data is stale", False)
    if wan_down_polls >= 4:  # engine ticks every 30 s -> ~2 min of WAN down
        out["wan-down"] = ("crit", "services", "WAN down", True)
    for m in (s.get("power") or {}).get("apdcl") or []:
        bal = m.get("bal")
        if bal is None:
            continue
        if bal <= 0:
            out[f"bal0-{m['label']}"] = ("crit", "power", f"{m['label']} meter balance Rs {bal:.0f}", True)
        elif bal < 100:
            out[f"bal100-{m['label']}"] = ("warn", "power", f"{m['label']} meter balance low: Rs {bal:.0f}", True)
    return out


class AlertEngine(Poller):
    name = "alerts"
    interval = 30.0

    def __init__(self, settings):
        super().__init__(settings)
        self.path = os.path.join(settings.data_dir, "alerts.json")
        try:
            with open(self.path) as f:
                self.since = json.load(f)
        except (OSError, ValueError):
            self.since = {}
        self.wan_down = 0
        self.started = time.time()

    def save(self):
        tmp = self.path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(self.since, f)
        os.replace(tmp, self.path)

    def evaluate(self, state, now=None):
        now = int(now or time.time())
        s = state.snapshot()
        wan = (s.get("homelab") or {}).get("wan") or {}
        self.wan_down = self.wan_down + 1 if wan.get("ok") and wan.get("up") is False else 0
        conds = conditions(s, self.wan_down)
        changed = False
        for key, (sev, page, msg, wake) in conds.items():
            if key not in self.since:
                self.since[key] = now
                changed = True
                log.warning("alert raised: %s", msg)
            aid = f"{key}@{self.since[key]}"
            state.upsert_alert({"id": aid, "sev": sev, "page": page, "msg": msg, "wake": wake, "t": self.since[key]})
        # Right after a restart the sources haven't filled the state yet: an absent condition then means
        # "unknown", not "cleared". Clearing it would mint a new id and re-wake the board for an old problem.
        if now - self.started < STARTUP_GRACE:
            if changed:
                self.save()
            return
        for key in [k for k in self.since if k not in conds]:
            state.clear_alert(f"{key}@{self.since.pop(key)}")
            changed = True
            log.info("alert cleared: %s", key)
        state.expire_alerts(lambda a: a.get("sev") == "info" and now - a.get("t", now) > INFO_TTL)
        if changed:
            self.save()

    async def poll(self, state):
        self.evaluate(state)
