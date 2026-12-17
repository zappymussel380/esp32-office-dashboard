"""Pollers. Each source is a class with `name`, `interval` (s) and `async poll(state)`.
Exceptions are caught by the runner: the section is marked failed and retried with backoff."""
import asyncio
import logging
import random

log = logging.getLogger("dash.sources")


class Poller:
    name = "base"
    interval = 60.0

    def __init__(self, settings):
        self.settings = settings

    async def poll(self, state):  # pragma: no cover - overridden
        raise NotImplementedError

    async def close(self):
        pass


async def run_poller(p: Poller, state):
    backoff = 0.0
    await asyncio.sleep(random.uniform(0, 2))  # spread startup
    while True:
        try:
            await p.poll(state)
            backoff = 0.0
            await asyncio.sleep(p.interval)
        except asyncio.CancelledError:
            raise
        except Exception as e:  # noqa: BLE001 - keep the loop alive whatever a source does
            backoff = min(max(backoff * 2, 5.0), max(p.interval, 300.0))
            log.warning("%s poll failed: %s (retry in %.0fs)", p.name, e, backoff)
            await asyncio.sleep(backoff)


def build(settings) -> list[Poller]:
    import importlib
    from . import bambuddy, claude, host, jellyfin, media, mock, p110, pihole, wan, weather
    registry = {"mock": mock.MockSource, "weather": weather.WeatherSource, "wan": wan.WanSource,
                "host": host.HostSource, "p110": p110.P110Source,
                "printer": bambuddy.BambuddySource, "jellyfin": jellyfin.JellyfinSource,
                "pihole": pihole.PiholeSource, "media": media.MediaSource,
                "claude": claude.ClaudeSource}
    try:  # private: not in the public repo
        registry["apdcl"] = importlib.import_module(__name__ + ".apdcl").ApdclSource
    except ImportError:
        pass
    out = []
    for name in settings.sources:
        cls = registry.get(name)
        if cls is None:
            log.error("unknown source %r (known: %s)", name, ", ".join(registry))
            continue
        out.append(cls(settings))
    from ..alerts import AlertEngine
    out.append(AlertEngine(settings))  # always on: turns state into /wake events
    return out
