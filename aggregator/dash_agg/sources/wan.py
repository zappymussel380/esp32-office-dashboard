"""WAN check: TCP connect time to 1.1.1.1:443 (no raw sockets needed in an unprivileged LXC)."""
import asyncio
import statistics
import time

from . import Poller


async def tcp_ms(host: str, port: int, timeout: float = 3.0):
    t0 = time.perf_counter()
    try:
        _, w = await asyncio.wait_for(asyncio.open_connection(host, port), timeout)
        w.close()
        return (time.perf_counter() - t0) * 1000
    except (OSError, asyncio.TimeoutError):
        return None


class WanSource(Poller):
    name = "wan"
    interval = 60.0

    def __init__(self, settings):
        super().__init__(settings)
        self.targets = [("1.1.1.1", 443), ("8.8.8.8", 443)]

    async def poll(self, state):
        samples = []
        for host, port in self.targets:
            for _ in range(2):
                ms = await tcp_ms(host, port)
                if ms is not None:
                    samples.append(ms)
        up = bool(samples)
        state.merge_sub("homelab", "wan", {"up": up, "ms": round(statistics.median(samples)) if up else None})
