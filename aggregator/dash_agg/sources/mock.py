"""Phase 2 mock source: serves the firmware's mock document so the ESP can switch to the real endpoint."""
import json
import os

from . import Poller

FIXTURE = os.path.join(os.path.dirname(__file__), "..", "fixtures", "mock_dash.json")


class MockSource(Poller):
    name = "mock"
    interval = 30.0

    async def poll(self, state):
        with open(FIXTURE) as f:
            doc = json.load(f)
        for sec in ("ambient", "homelab", "printer"):
            state.set_section(sec, {k: v for k, v in doc[sec].items() if k not in ("ok", "ts")})
        p = doc["power"]
        state.set_power("p110", {**p["p110"], "ok": True, "ts": _now()})
        state.set_power("apdcl", [{**m, "ok": True, "ts": _now()} for m in p["apdcl"]])


def _now():
    import time
    return int(time.time())
