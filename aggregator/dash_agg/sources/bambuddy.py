"""Bambu A1 via Bambuddy's REST API (read-only API key) - no second MQTT client on the printer."""
import time

import httpx

from . import Poller

STATES = {"RUNNING": "printing", "PREPARE": "printing", "SLICING": "printing", "PAUSE": "paused",
          "FINISH": "finished", "FAILED": "failed", "IDLE": "idle"}


def slot_name(tray_now) -> str:
    try:
        t = int(tray_now)
    except (TypeError, ValueError):
        return "-"
    if t in (254, 255):
        return "Ext" if t == 254 else "-"
    return f"{'ABCD'[t // 4] if t // 4 < 4 else '?'}{t % 4 + 1}"


def hexcol(c) -> str:
    c = str(c or "").lstrip("#")
    return c[:6].upper() if len(c) >= 6 else ""


def parse_fil(archive: dict, ams_mapping) -> list:
    """The job's own filaments (from the sliced file), each with the AMS slot it prints from."""
    ex = (archive or {}).get("extra_data") or {}
    slots = ex.get("filament_slots") or []
    if not slots and archive and archive.get("filament_type"):
        slots = [{"slot_id": 1, "type": archive.get("filament_type"), "color": archive.get("filament_color"),
                  "used_g": archive.get("filament_used_grams")}]
    m = ams_mapping if isinstance(ams_mapping, list) else []
    out = []
    for i, f in enumerate(slots[:8]):
        idx = (f.get("slot_id") or i + 1) - 1
        tray = m[idx] if 0 <= idx < len(m) else None
        out.append({"s": slot_name(tray) if tray is not None else "", "t": str(f.get("type") or "?")[:8],
                    "c": hexcol(f.get("color")), "g": round(f.get("used_g") or 0, 1)})
    return out


def parse_queue(items: list, pid: int, model: str) -> list:
    """Pending jobs for this printer (or unassigned ones targeting its model), in queue order."""
    out = []
    for it in sorted(items or [], key=lambda x: x.get("position") or 0):
        if it.get("status") != "pending":
            continue
        if it.get("printer_id") not in (pid, None):
            continue
        if it.get("printer_id") is None and it.get("target_model") and model and it["target_model"] != model:
            continue
        name = it.get("archive_name") or it.get("library_file_name") or f"Job {it.get('id')}"
        out.append({"id": it.get("id"), "n": str(name)[:44], "t": int(it.get("print_time_seconds") or 0),
                    "g": round(it.get("filament_used_grams") or 0), "f": str(it.get("filament_type") or "")[:8],
                    "c": hexcol(it.get("filament_color")), "p": str(it.get("bed_type") or "")[:22],
                    "m": bool(it.get("manual_start")), "w": str(it.get("waiting_reason") or "")[:60]})
    return out


def parse(j: dict) -> dict:
    if not j.get("connected"):
        return {"name": (j.get("name") or "")[:32], "st": "offline", "job": "", "pct": 0, "layer": [0, 0], "rem": 0, "noz": [0, 0], "bed": [0, 0],
                "slot": "-", "hms": []}
    t = j.get("temperatures") or {}
    st = STATES.get(str(j.get("state", "")).upper(), str(j.get("state", "?")).lower())
    hms = []
    for e in j.get("hms_errors") or []:
        if isinstance(e, dict):
            hms.append({"code": str(e.get("code") or e.get("full_code") or "?"),
                        "msg": str(e.get("description") or e.get("code") or "HMS error")[:90]})
        else:
            hms.append({"code": str(e)[:20], "msg": str(e)[:90]})
    return {
        "name": (j.get("name") or "")[:32],
        "st": st,
        "job": (j.get("subtask_name") or j.get("current_print") or "")[:60],
        "pct": round(j.get("progress") or 0),
        "layer": [j.get("layer_num") or 0, j.get("total_layers") or 0],
        "rem": int((j.get("remaining_time") or 0) * 60),  # Bambu reports minutes
        "noz": [round(t.get("nozzle") or 0), round(t.get("nozzle_target") or 0)],
        "bed": [round(t.get("bed") or 0), round(t.get("bed_target") or 0)],
        "slot": slot_name(j.get("tray_now")),
        "hms": hms,
    }


class BambuddySource(Poller):
    name = "printer"
    interval = 15.0

    def __init__(self, settings):
        super().__init__(settings)
        self.base = settings.get("BAMBUDDY_URL", "http://bambuddy.lan:8000").rstrip("/")
        self.key = settings.get("BAMBUDDY_KEY")
        self.pid = settings.get("BAMBUDDY_PRINTER_ID", "1")
        self.last_st = None
        self.model = None
        # Starting queued jobs needs a key with printer-control permission: a dedicated one if set, otherwise the
        # main key (Rishabh's has control access, verified 2026-12-09: start on a missing id -> 404, not 403).
        self.control_key = settings.get("BAMBUDDY_CONTROL_KEY") or settings.get("BAMBUDDY_KEY")
        self.arch_id = None
        self.fil = []
        self.queue = []
        self.qn = 0
        self.q_at = 0.0
        self.started: dict[int, float] = {}   # started from the screen: hide until Bambuddy dispatches it

    async def poll(self, state):
        if not self.key:
            raise RuntimeError("BAMBUDDY_KEY not set")
        async with httpx.AsyncClient(timeout=8) as c:
            r = await c.get(f"{self.base}/api/v1/printers/{self.pid}/status", headers={"X-API-Key": self.key})
            r.raise_for_status()
            if self.model is None:  # model never changes: look it up once
                m = await c.get(f"{self.base}/api/v1/printers/{self.pid}", headers={"X-API-Key": self.key})
                self.model = (m.json().get("model") or "") if m.status_code == 200 else ""
            j = r.json()
            data = parse(j)
            data["model"] = self.model
            # the running job's own filament colours: fetched once per archive
            aid = j.get("current_archive_id")
            if aid and aid != self.arch_id:
                a = await c.get(f"{self.base}/api/v1/archives/{aid}", headers={"X-API-Key": self.key})
                if a.status_code == 200:
                    self.arch_id, self.fil = aid, parse_fil(a.json(), j.get("ams_mapping"))
            elif not aid:
                self.arch_id, self.fil = None, []
            if time.time() - self.q_at > 60:
                q = await c.get(f"{self.base}/api/v1/queue/", params={"status": "pending"},
                                headers={"X-API-Key": self.key})
                if q.status_code == 200:
                    now = time.time()
                    self.started = {i: t for i, t in self.started.items() if now - t < 600}
                    full = [x for x in parse_queue(q.json(), int(self.pid), self.model) if x["id"] not in self.started]
                    self.queue, self.qn, self.q_at = full[:5], len(full), time.time()
        data["fil"] = self.fil
        data["queue"] = self.queue
        data["qn"] = self.qn
        data["qstart"] = bool(self.control_key)
        state.set_section("printer", data)
        # Phase 4 alerts: print finished / failed / HMS; ids carry the job so each print alerts once.
        st, job = data["st"], data["job"]
        if self.last_st in ("printing", "paused") and st == "finished":
            state.raise_alert(f"print-done-{job}-{int(time.time()) // 86400}", "info", "printer",
                              f"Print finished: {job}", wake=True)
        if st == "failed" and self.last_st != "failed":
            state.raise_alert(f"print-failed-{job}", "crit", "printer", f"Print failed: {job}", wake=True)
        if st == "printing":
            for a in [a for a in state.alerts if a["id"].startswith(("print-done-", "print-failed-"))]:
                state.clear_alert(a["id"])
        # one alert per distinct set of HMS codes, so a new error wakes the board again
        hid = "printer-hms-" + "-".join(sorted(h["code"] for h in data["hms"])) if data["hms"] else None
        for a in [a for a in state.alerts if a["id"].startswith("printer-hms-") and a["id"] != hid]:
            state.clear_alert(a["id"])
        if hid:
            state.raise_alert(hid, "warn", "printer", f"Printer: {data['hms'][0]['msg']}", wake=True)
        self.last_st = st

    async def start(self, item_id: int) -> tuple[int, str]:
        """Start a staged (manual_start) queue job. Needs a key with printer-control permission."""
        if not self.control_key:
            return 501, "Starting prints is not enabled (no Bambuddy control key)"
        if not any(q["id"] == item_id for q in self.queue):
            return 404, "Job is no longer in the queue"
        async with httpx.AsyncClient(timeout=15) as c:
            r = await c.post(f"{self.base}/api/v1/queue/{item_id}/start", headers={"X-API-Key": self.control_key})
        self.q_at = 0  # refresh the queue on the next poll
        if r.status_code == 200:
            # Bambuddy keeps the job "pending" until its scheduler sends it (~30 s): hide it right away
            self.started[item_id] = time.time()
            self.queue = [x for x in self.queue if x["id"] != item_id]
            self.qn = max(0, self.qn - 1)
            return 200, "Print starting"
        try:
            det = r.json().get("detail")
        except ValueError:
            det = None
        if r.status_code == 409:
            return 409, "Not enough filament for this job (start it in Bambuddy to override)"
        msg = det if isinstance(det, str) else (det or {}).get("message") if isinstance(det, dict) else None
        return r.status_code, (msg or f"Bambuddy said {r.status_code}")[:90]
