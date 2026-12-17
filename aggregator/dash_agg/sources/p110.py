"""Tapo P110 (printer plug) via the existing read-only plug-bridge on CT103 (no second KLAP login)."""
import time

import httpx

from .. import db
from . import Poller


def parse(j: dict, tariff: float) -> dict:
    if j.get("error"):
        raise RuntimeError(f"plug-bridge: {j['error']}")
    today, month = j.get("energy_today_kwh") or 0.0, j.get("energy_month_kwh") or 0.0
    return {"w": round(j.get("power_w") or 0.0, 1), "on": bool(j.get("on")), "today": round(today, 2),
            "month": round(month, 1), "cost_today": round(today * tariff, 2), "cost_month": round(month * tariff, 2)}


class P110Source(Poller):
    name = "p110"
    interval = 15.0

    def __init__(self, settings):
        super().__init__(settings)
        self.url = settings.get("PLUG_BRIDGE_URL", "http://plug-bridge.lan:8765/status")
        self.tariff = settings.float("TARIFF_RS_PER_KWH", 11.0)
        self.conn = db.connect(settings.data_dir)
        db.execute(self.conn, "CREATE TABLE IF NOT EXISTS p110 (ts INTEGER, w REAL, today REAL, month REAL, total REAL)")
        self.last_hist = 0.0

    async def poll(self, state):
        try:
            async with httpx.AsyncClient(timeout=5) as c:
                r = await c.get(self.url)
                r.raise_for_status()
                j = r.json()
            data = parse(j, self.tariff)
        except Exception:
            cur = state.snapshot()["power"]["p110"]
            state.set_power("p110", {**cur, "ok": False})
            raise
        state.set_power("p110", {**data, "ok": True, "ts": int(j.get("updated") or time.time())})
        if time.time() - self.last_hist >= 900:
            self.last_hist = time.time()
            db.execute(self.conn, "INSERT INTO p110 VALUES (?,?,?,?,?)",
                       (int(time.time()), data["w"], data["today"], data["month"], j.get("energy_total_kwh")))
