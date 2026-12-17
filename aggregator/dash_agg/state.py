"""In-memory dashboard state. Each section carries ok + ts; the ESP decides staleness from ts."""
import copy
import threading
import time

# Stale thresholds (seconds) per section, also enforced server-side when building /dash.
STALE = {
    "ambient": 3 * 3600,
    "homelab": 600,
    "printer": 300,
    "p110": 300,
    "apdcl": 2 * 86400,
}


class State:
    def __init__(self):
        self._lock = threading.Lock()
        self._s: dict = {
            "ambient": {"ok": False, "ts": 0},
            "homelab": {"ok": False, "ts": 0},
            "printer": {"ok": False, "ts": 0},
            "power": {"p110": {"ok": False, "ts": 0},
                      "apdcl": [{"label": "Home", "ok": False, "ts": 0}, {"label": "Office", "ok": False, "ts": 0}]},
        }
        self.alerts: list[dict] = []
        self.dismissed: set[str] = set()

    def set_section(self, name: str, data: dict, ok: bool = True):
        """Replace a top-level section (ambient/homelab/printer)."""
        with self._lock:
            self._s[name] = {**data, "ok": ok, "ts": int(time.time())}

    def merge_section(self, name: str, data: dict, ok: bool = True):
        """Update some keys of a section (several pollers share homelab)."""
        with self._lock:
            cur = self._s.setdefault(name, {})
            cur.update(data)
            cur["ok"], cur["ts"] = ok, int(time.time())

    def set_field(self, name: str, key: str, value):
        """Set one key in a section without touching its ok/ts (e.g. ambient.jf next to the weather)."""
        with self._lock:
            self._s.setdefault(name, {})[key] = value

    def merge_sub(self, name: str, key: str, data, ok: bool = True, ts: int | None = None):
        """Set one subsection of a shared section (homelab.wan, homelab.pihole, ...) with its own ok/ts."""
        ts = int(ts or time.time())
        with self._lock:
            sec = self._s.setdefault(name, {})
            if isinstance(data, dict):
                sec[key] = {**data, "ok": ok, "ts": ts}
            else:
                sec[key] = data
                sec.setdefault("_sub_ts", {})[key] = (ok, ts)

    def fail_sub(self, name: str, key: str):
        with self._lock:
            sub = self._s.get(name, {}).get(key)
            if isinstance(sub, dict):
                sub["ok"] = False
            elif key in self._s.get(name, {}).get("_sub_ts", {}):
                self._s[name]["_sub_ts"][key] = (False, self._s[name]["_sub_ts"][key][1])

    def raise_alert(self, aid: str, sev: str, page: str, msg: str, wake: bool = False):
        with self._lock:
            if not any(a["id"] == aid for a in self.alerts):
                self.alerts.append({"id": aid, "sev": sev, "page": page, "msg": msg, "wake": wake,
                                    "t": int(time.time())})

    def upsert_alert(self, alert: dict):
        """Insert or refresh (message may change, e.g. balance) an alert by id."""
        with self._lock:
            for i, a in enumerate(self.alerts):
                if a["id"] == alert["id"]:
                    self.alerts[i] = alert
                    return
            self.alerts.append(alert)

    def expire_alerts(self, pred):
        with self._lock:
            self.alerts[:] = [a for a in self.alerts if not pred(a)]

    def dismiss(self, ids=None) -> list:
        """Mark current alerts (all, or the given ids) as seen. Returns the ids newly dismissed."""
        with self._lock:
            cur = {a["id"] for a in self.alerts}
            add = cur if ids is None else (set(ids) & cur)
            new = sorted(add - self.dismissed)
            self.dismissed |= add
            return new

    def alerts_snapshot(self) -> list:
        """Most severe first; 't' is internal."""
        rank = {"crit": 0, "warn": 1, "info": 2}
        with self._lock:
            al = sorted(self.alerts, key=lambda a: (rank.get(a.get("sev"), 3), -a.get("t", 0)))
            return [{**{k: v for k, v in a.items() if k != "t"}, **({"dis": True} if a["id"] in self.dismissed else {})}
                    for a in al]

    def clear_alert(self, aid: str):
        with self._lock:
            self.alerts[:] = [a for a in self.alerts if a["id"] != aid]

    def mark_failed(self, name: str):
        """Keep the last data and its ts, flip ok so the ESP shows 'stale since'."""
        with self._lock:
            if name in self._s:
                self._s[name]["ok"] = False

    def set_power(self, key: str, value):
        with self._lock:
            self._s["power"][key] = value

    def snapshot(self) -> dict:
        with self._lock:
            s = copy.deepcopy(self._s)
        # homelab: top-level ok/ts summarise the subsections, so one dead poller shows as stale
        h = s.get("homelab", {})
        subs = []
        for k, v in list(h.items()):
            if isinstance(v, dict) and "ts" in v:
                subs.append((v.get("ok", False), v.get("ts", 0)))
        for k, (ok, ts) in h.pop("_sub_ts", {}).items():
            subs.append((ok, ts))
        if subs:
            h["ok"] = all(ok for ok, _ in subs)
            h["ts"] = min(ts for _, ts in subs)
        return s


STATE = State()
