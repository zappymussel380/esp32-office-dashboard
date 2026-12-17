"""Reads /var/lib/dash/host.json written by the host collector on tortuga (read-only bind mount)."""
import json
import time

from . import Poller

KEYS = ("host", "lxc", "drives", "arrays", "ctr", "space")
MAX_AGE = 15 * 60  # collector runs every 5 min


class HostSource(Poller):
    name = "host"
    interval = 60.0

    def __init__(self, settings):
        super().__init__(settings)
        self.path = settings.get("DASH_HOST_JSON", "/var/lib/dash/host.json")

    async def poll(self, state):
        with open(self.path) as f:
            doc = json.load(f)
        fresh = time.time() - doc.get("ts", 0) < MAX_AGE
        for k in KEYS:
            if k in doc:
                state.merge_sub("homelab", k, doc[k], ok=fresh, ts=doc.get("ts"))
        if not fresh:
            raise RuntimeError(f"host.json is {int(time.time() - doc.get('ts', 0))}s old")
