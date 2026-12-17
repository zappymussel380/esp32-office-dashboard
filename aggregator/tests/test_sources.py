import asyncio
import httpx
import datetime as dt
import json
import os

from dash_agg.config import Settings
from dash_agg.sources import wan, weather
from dash_agg.state import State

FX = os.path.join(os.path.dirname(__file__), "fixtures")


def fx(name):
    with open(os.path.join(FX, name)) as f:
        return json.load(f)


def test_weather_parse():
    out = weather.parse(fx("openmeteo_forecast.json"), fx("openmeteo_air.json"))
    assert {"temp", "hum", "code", "hi", "lo", "rain", "aqi", "pm25"} <= out.keys()
    assert isinstance(out["aqi"], int)


def test_weather_without_air():
    out = weather.parse(fx("openmeteo_forecast.json"), None)
    assert "aqi" not in out and "temp" in out


def test_homelab_summary_goes_stale_if_one_sub_fails():
    st = State()
    st.merge_sub("homelab", "wan", {"up": True, "ms": 30})
    st.merge_sub("homelab", "pihole", {"q": 1})
    assert st.snapshot()["homelab"]["ok"] is True
    st.fail_sub("homelab", "pihole")
    assert st.snapshot()["homelab"]["ok"] is False


def test_wan_unreachable_marks_down():
    st = State()
    w = wan.WanSource(Settings({}))
    w.targets = [("192.0.2.1", 9)]  # TEST-NET, never answers

    async def fast(host, port, timeout=0.2):
        return await wan.tcp_ms.__wrapped__(host, port, 0.2) if hasattr(wan.tcp_ms, "__wrapped__") else None
    orig = wan.tcp_ms
    wan.tcp_ms = lambda h, p, timeout=0.2: orig(h, p, 0.2)
    try:
        asyncio.run(w.poll(st))
    finally:
        wan.tcp_ms = orig
    assert st.snapshot()["homelab"]["wan"]["up"] is False


def test_host_source(tmp_path):
    import shutil
    import time as _t
    from dash_agg.sources import host
    p = tmp_path / "host.json"
    doc = fx("host.json")
    doc["ts"] = int(_t.time())
    p.write_text(json.dumps(doc))
    st = State()
    asyncio.run(host.HostSource(Settings({"DASH_HOST_JSON": str(p)})).poll(st))
    h = st.snapshot()["homelab"]
    assert h["ok"] is True and h["host"]["cpu"] >= 0 and len(h["drives"]) >= 5
    assert any(a["name"] == "calypso" for a in h["arrays"])
    # stale file -> homelab not ok
    doc["ts"] = int(_t.time()) - 3600
    p.write_text(json.dumps(doc))
    st2 = State()
    try:
        asyncio.run(host.HostSource(Settings({"DASH_HOST_JSON": str(p)})).poll(st2))
    except RuntimeError:
        pass
    assert st2.snapshot()["homelab"]["ok"] is False


def test_p110_parse():
    from dash_agg.sources import p110
    out = p110.parse(fx("plug_bridge.json"), 11.0)
    raw = fx("plug_bridge.json")["energy_today_kwh"]
    assert out["cost_today"] == round(raw * 11.0, 2) and out["w"] >= 0


def test_p110_bridge_error():
    import pytest
    from dash_agg.sources import p110
    with pytest.raises(RuntimeError):
        p110.parse({"error": "starting"}, 11.0)


def test_bambuddy_parse():
    from dash_agg.sources import bambuddy
    out = bambuddy.parse(fx("bambuddy_status.json"))
    assert out["st"] == "printing" and out["layer"][1] > 0 and out["rem"] % 60 == 0
    assert out["slot"] == "A3" and out["noz"][1] == 250
    assert bambuddy.parse({"connected": False})["st"] == "offline"
    assert bambuddy.slot_name(254) == "Ext" and bambuddy.slot_name(5) == "B2"


def test_jellyfin_parse():
    from dash_agg.sources import jellyfin
    s = [{"UserName": "rishabh", "NowPlayingItem": {"Name": "Ep", "SeriesName": "The Expanse",
                                                     "ParentIndexNumber": 3, "IndexNumber": 4},
          "PlayState": {"IsPaused": False}},
         {"UserName": "idle"}]
    s[0]["NowPlayingItem"]["RunTimeTicks"] = 1000
    s[0]["PlayState"]["PositionTicks"] = 250
    assert jellyfin.parse(s) == [{"user": "rishabh", "title": "The Expanse", "sub": "S03E04  Ep", "pct": 25,
                                  "paused": False}]


def test_weather_hourly():
    f = fx("openmeteo_forecast.json")
    f["current"]["time"] = "2026-12-09T10:15"
    f["hourly"] = {"time": [f"2026-12-09T{h:02d}:00" for h in range(24)],
                   "temperature_2m": [float(h) for h in range(24)], "weather_code": [1] * 24,
                   "precipitation_probability": [5] * 24}
    f["daily"]["sunrise"] = ["2026-12-09T06:01"]
    f["daily"]["sunset"] = ["2026-12-09T16:35"]
    out = weather.parse(f, None)
    assert out["hrs"][0] == [11, 11, 1, 5] and out["hrs"][1][0] == 14 and len(out["hrs"]) == 5
    assert out["sun"] == ["06:01", "16:35"]


def test_set_field_keeps_freshness():
    st = State()
    st.set_field("ambient", "jf", [{"user": "a", "title": "b"}])
    snap = st.snapshot()["ambient"]
    assert snap["ok"] is False and snap["ts"] == 0 and snap["jf"][0]["user"] == "a"


def test_pihole_parse_and_spark():
    from dash_agg.sources import pihole
    hist = [{"timestamp": 1000 + i * 600, "total": 10, "blocked": 1} for i in range(144)]
    sp = pihole.spark(hist)
    assert len(sp) == 24 and sum(sp) == 1440 and sp[-1] == 60
    out = pihole.parse({"queries": {"total": 5000, "blocked": 600, "percent_blocked": 12.0},
                        "clients": {"active": 9}}, {"blocking": "disabled", "timer": 120.5}, hist)
    assert out["q"] == 5000 and out["on"] is False and out["until"] and out["cl"] == 9


def test_pihole_rejected_login_backs_off():
    from dash_agg.sources import pihole

    def handler(req):
        return httpx.Response(401, json={"session": {"valid": False, "sid": None}})
    p = pihole.PiholeSource(Settings({"PIHOLE_PASSWORD": "x"}))
    p.client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
    st = State()
    import pytest
    with pytest.raises(RuntimeError):
        asyncio.run(p.poll(st))
    assert p.no_auth_until > 0 and any(a["id"] == "pihole-auth" for a in st.alerts)


def test_bambuddy_hms_alert_ids():
    import time as _t
    from dash_agg.sources import bambuddy
    j = fx("bambuddy_status.json")
    j["state"] = "PAUSE"
    j["hms_errors"] = [{"code": "0x20001", "description": "AMS A Slot3 filament has run out; please insert a new filament."}]
    out = bambuddy.parse(j)
    assert out["st"] == "paused" and out["hms"][0]["code"] == "0x20001"

    class Fake:
        status_code = 200

        def __init__(self, data): self.data = data
        def raise_for_status(self): pass
        def json(self): return self.data
    src = bambuddy.BambuddySource(Settings({"BAMBUDDY_KEY": "k"}))
    st = State()
    import httpx as _h
    orig = _h.AsyncClient.get
    async def fake_get(self, url, headers=None, params=None): return Fake([] if "/queue/" in url else j)
    _h.AsyncClient.get = fake_get
    try:
        asyncio.run(src.poll(st))
        assert [a["id"] for a in st.alerts] == ["printer-hms-0x20001"]
        assert "filament has run out" in st.alerts[0]["msg"]
        j["hms_errors"] = []
        asyncio.run(src.poll(st))
        assert st.alerts == []
    finally:
        _h.AsyncClient.get = orig


def test_bambuddy_fil_and_queue():
    from dash_agg.sources import bambuddy
    arch = {"extra_data": {"filament_slots": [{"slot_id": 1, "used_g": 51.8, "type": "PETG", "color": "#000000"},
                                              {"slot_id": 2, "used_g": 3.04, "type": "PLA", "color": "#ff0000ff"}]}}
    assert bambuddy.parse_fil(arch, [2, 254]) == [{"s": "A3", "t": "PETG", "c": "000000", "g": 51.8},
                                                  {"s": "Ext", "t": "PLA", "c": "FF0000", "g": 3.0}]
    assert bambuddy.parse_fil({"filament_type": "PLA", "filament_color": "#FFFFFF", "filament_used_grams": 9}, None)[0]["s"] == ""
    items = [{"id": 7, "status": "pending", "printer_id": 1, "position": 2, "archive_name": "B", "manual_start": True},
             {"id": 5, "status": "pending", "printer_id": None, "target_model": "A1", "position": 1,
              "library_file_name": "A", "print_time_seconds": 3600, "filament_used_grams": 20.4,
              "filament_type": "PLA", "filament_color": "#00ff00", "bed_type": "Textured PEI Plate"},
             {"id": 6, "status": "pending", "printer_id": 2, "position": 0, "archive_name": "other printer"},
             {"id": 8, "status": "pending", "printer_id": None, "target_model": "X1C", "position": 0, "archive_name": "x"},
             {"id": 9, "status": "completed", "printer_id": 1, "position": 0, "archive_name": "done"}]
    q = bambuddy.parse_queue(items, 1, "A1")
    assert [x["id"] for x in q] == [5, 7]
    assert q[0] == {"id": 5, "n": "A", "t": 3600, "g": 20, "f": "PLA", "c": "00FF00", "p": "Textured PEI Plate",
                    "m": False, "w": ""}
    assert q[1]["m"] is True


def test_queue_start_without_any_key():
    from dash_agg.sources import bambuddy
    p = bambuddy.BambuddySource(Settings({}))
    assert asyncio.run(p.start(5))[0] == 501


def test_queue_start_key_falls_back_to_main_key():
    from dash_agg.sources import bambuddy
    assert bambuddy.BambuddySource(Settings({"BAMBUDDY_KEY": "r"})).control_key == "r"
    assert bambuddy.BambuddySource(Settings({"BAMBUDDY_KEY": "r", "BAMBUDDY_CONTROL_KEY": "c"})).control_key == "c"


def test_started_job_is_hidden_right_away(monkeypatch):
    import httpx
    from dash_agg.sources import bambuddy
    p = bambuddy.BambuddySource(Settings({"BAMBUDDY_KEY": "k"}))
    p.queue, p.qn = [{"id": 28, "n": "Rack"}, {"id": 30, "n": "Other"}], 2

    class FakeClient:
        def __init__(self, *a, **k): pass
        async def __aenter__(self): return self
        async def __aexit__(self, *a): return False
        async def post(self, url, headers=None): return httpx.Response(200, json={"ok": True}, request=httpx.Request("POST", url))

    monkeypatch.setattr(bambuddy.httpx, "AsyncClient", FakeClient)
    assert asyncio.run(p.start(28)) == (200, "Print starting")
    assert [q["id"] for q in p.queue] == [30] and p.qn == 1 and 28 in p.started
