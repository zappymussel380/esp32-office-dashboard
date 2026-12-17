"""dash-aggregator: one compact JSON for the ESP32 office dashboard."""
import asyncio
import hmac
import json
import logging
import os
import time
from contextlib import asynccontextmanager

from fastapi import Depends, FastAPI, Header, HTTPException, Request
from fastapi.responses import FileResponse, JSONResponse, Response

from . import __version__, config, sources
from .state import STATE

log = logging.getLogger("dash")


GOOD_CTR = {"running", "healthy"}


def slim_homelab(s: dict) -> dict:
    """The device lists only what is broken, so send counts + the broken entries (keeps /dash under the
    board's 6 KB wake cache)."""
    h = s.get("homelab")
    if isinstance(h, dict):
        if isinstance(h.get("lxc"), list):
            h["lxc_n"] = len(h["lxc"])
            h["lxc"] = [x for x in h["lxc"] if x.get("st") != "running"]
        if isinstance(h.get("ctr"), list):
            h["ctr_n"] = len(h["ctr"])
            h["ctr"] = [x for x in h["ctr"] if x.get("h") not in GOOD_CTR]
    return s


def make_app(settings=None, start_pollers: bool = True) -> FastAPI:
    settings = settings or config.load()
    if not settings.device_token:
        raise SystemExit("DEVICE_TOKEN missing in /etc/dash/.env")

    @asynccontextmanager
    async def lifespan(app):
        tasks = []
        if start_pollers:
            for p in sources.build(settings):
                tasks.append(asyncio.create_task(sources.run_poller(p, STATE), name=p.name))
                if p.name == "pihole":
                    app.state.pihole = p  # backs POST /api/v1/pihole/pause
                if p.name == "printer":
                    app.state.printer = p  # backs POST /api/v1/printer/queue/start
                log.info("source %s every %ss", p.name, p.interval)
        yield
        for t in tasks:
            t.cancel()

    app = FastAPI(title="dash-aggregator", version=__version__, lifespan=lifespan, docs_url=None, redoc_url=None)
    app.state.settings = settings
    pause_log: list[float] = []
    start_log: list[float] = []
    dis_path = os.path.join(settings.data_dir, "dismissed.json")
    try:
        with open(dis_path) as f:
            STATE.dismissed |= set(json.load(f))
    except (OSError, ValueError):
        pass

    def auth(authorization: str = Header(default="")):
        want = f"Bearer {settings.device_token}"
        if not hmac.compare_digest(authorization.encode(), want.encode()):
            raise HTTPException(status_code=401, detail="unauthorized")

    def compact(obj) -> Response:
        return Response(json.dumps(obj, separators=(",", ":"), ensure_ascii=False), media_type="application/json")

    web_dir = os.path.join(os.path.dirname(__file__), "web")

    def web_auth(x_web_token: str = Header(default="")):
        """Browser view: read-only, its own token (added by the VPS nginx after the client-cert check)."""
        want = settings.get("WEB_TOKEN")
        if not want or not hmac.compare_digest(x_web_token.encode(), want.encode()):
            raise HTTPException(status_code=401, detail="unauthorized")

    @app.get("/", include_in_schema=False)
    def web_index():
        return FileResponse(os.path.join(web_dir, "index.html"), media_type="text/html",
                            headers={"Cache-Control": "no-cache", "X-Frame-Options": "DENY",
                                     "Content-Security-Policy": "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'"})

    @app.get("/web/v1/dash", dependencies=[Depends(web_auth)])
    def web_dash():
        s = slim_homelab(STATE.snapshot())
        fw = (fw_meta() or {}).get("version")
        return compact({"v": 1, "ts": int(time.time()), "fw": fw or "", "alerts": STATE.alerts_snapshot(), **s})

    @app.get("/healthz")
    def healthz():
        return {"ok": True, "v": __version__}

    @app.get("/api/v1/dash", dependencies=[Depends(auth)])
    def dash():
        s = slim_homelab(STATE.snapshot())
        fw = (fw_meta() or {}).get("version")
        return compact({"v": 1, "ts": int(time.time()), "fw": fw or "", "alerts": STATE.alerts_snapshot(), **s})

    @app.get("/api/v1/wake", dependencies=[Depends(auth)])
    def wake():
        # The ESP decides "new" by comparing ids with the acks it keeps in RTC memory.
        active = [a for a in STATE.alerts_snapshot() if a.get("wake") and not a.get("dis")]
        fw = (fw_meta() or {}).get("version")
        extra = {"fw": fw} if fw else {}
        if active:
            return {"wake": True, "page": active[0].get("page", "ambient"), "ids": [a["id"] for a in active],
                    "sleep_hint_s": 600, **extra}
        printing = STATE.snapshot().get("printer", {}).get("st") == "printing"
        return {"wake": False, "sleep_hint_s": 300 if printing else 600, **extra}

    last_info = {"v": None}

    @app.middleware("http")
    async def device_info(request: Request, call_next):
        info = request.headers.get("x-dash-info")
        if info and info != last_info["v"]:
            last_info["v"] = info
            log.info("device: %s", info[:200])
        return await call_next(request)

    @app.post("/api/v1/alerts/dismiss", dependencies=[Depends(auth)])
    async def alerts_dismiss(request: Request):
        try:
            body = await request.json()
        except ValueError:
            body = {}
        ids = None if body.get("all") else [str(i) for i in body.get("ids", [])][:50]
        new = STATE.dismiss(ids)
        if new:
            keep = sorted(STATE.dismissed)[-300:]  # ids are unique per occurrence; old ones are harmless
            try:
                tmp = dis_path + ".tmp"
                with open(tmp, "w") as f:
                    json.dump(keep, f)
                os.replace(tmp, dis_path)
            except OSError as e:
                log.warning("could not persist dismissed alerts: %s", e)
            log.info("alerts dismissed: %s", ", ".join(new))
        return {"ok": True, "dismissed": new}

    @app.post("/api/v1/printer/queue/start", dependencies=[Depends(auth)])
    async def queue_start(request: Request):
        try:
            item = int((await request.json()).get("id"))
        except (ValueError, TypeError, AttributeError):
            return JSONResponse({"ok": False, "error": "bad id"}, status_code=400)
        now = time.time()
        start_log[:] = [t for t in start_log if now - t < 3600]
        if (start_log and now - start_log[-1] < 30) or len(start_log) >= 6:
            return JSONResponse({"ok": False, "error": "Please wait a moment before starting another job"}, status_code=429)
        printer = getattr(app.state, "printer", None)
        if printer is None:
            return JSONResponse({"ok": False, "error": "printer source not running"}, status_code=503)
        start_log.append(now)
        code, msg = await printer.start(item)
        log.info("queue start %s from device: %s %s", item, code, msg)
        return JSONResponse({"ok": code == 200, "msg" if code == 200 else "error": msg}, status_code=code)

    @app.post("/api/v1/pihole/pause", dependencies=[Depends(auth)])
    async def pihole_pause(request: Request):
        now = time.time()
        pause_log[:] = [t for t in pause_log if now - t < 3600]
        if (pause_log and now - pause_log[-1] < 30) or len(pause_log) >= 10:
            return JSONResponse({"ok": False, "error": "rate limited"}, status_code=429)
        pause_log.append(now)
        pihole = getattr(app.state, "pihole", None)
        if pihole is None:
            log.info("pihole pause requested (no Pi-hole source configured yet)")
            return {"ok": True, "simulated": True, "until": int(now) + 300}
        try:
            until = await pihole.pause(300)
        except Exception as e:  # noqa: BLE001
            log.warning("pihole pause failed: %s", e)
            return JSONResponse({"ok": False, "error": "pihole unreachable"}, status_code=502)
        log.info("pihole blocking paused until %s", until)
        return {"ok": True, "until": until}

    def fw_meta():
        try:
            with open(os.path.join(settings.data_dir, "fw", "latest.json")) as f:
                return json.load(f)
        except (FileNotFoundError, ValueError):
            return None

    @app.get("/api/v1/fw/image", dependencies=[Depends(auth)])
    def fw_image():
        m = fw_meta()
        if not m or not m.get("file"):
            raise HTTPException(status_code=404, detail="no firmware published")
        path = os.path.join(settings.data_dir, "fw", os.path.basename(m["file"]))
        if not os.path.isfile(path):
            raise HTTPException(status_code=404, detail="firmware file missing")
        return FileResponse(path, media_type="application/octet-stream")

    @app.get("/api/v1/fw/latest", dependencies=[Depends(auth)])
    def fw_latest():
        p = os.path.join(settings.data_dir, "fw", "latest.json")
        try:
            with open(p) as f:
                return json.load(f)
        except FileNotFoundError:
            return {"version": None}

    return app


def main():
    import uvicorn
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    # httpx logs every request URL at INFO; some APIs (SABnzbd) carry their key in the query string
    logging.getLogger("httpx").setLevel(logging.WARNING)
    logging.getLogger("httpcore").setLevel(logging.WARNING)
    s = config.load()
    uvicorn.run(make_app(s), host=s.get("DASH_BIND", "0.0.0.0"), port=s.int("DASH_PORT", 8080),
                log_level="info", access_log=False, proxy_headers=True, forwarded_allow_ips="*")


if __name__ == "__main__":
    main()
