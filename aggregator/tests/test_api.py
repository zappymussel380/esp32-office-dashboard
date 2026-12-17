import asyncio

import pytest
from fastapi.testclient import TestClient

from dash_agg.app import make_app
from dash_agg.config import Settings
from dash_agg.sources.mock import MockSource
from dash_agg.state import STATE

TOKEN = "test-token"
H = {"Authorization": f"Bearer {TOKEN}"}


@pytest.fixture()
def client():
    s = Settings({"DEVICE_TOKEN": TOKEN, "DASH_DATA_DIR": "/nonexistent"})
    asyncio.run(MockSource(s).poll(STATE))
    with TestClient(make_app(s, start_pollers=False)) as c:
        yield c


def test_auth_required(client):
    for path in ("/api/v1/dash", "/api/v1/wake", "/api/v1/fw/latest"):
        assert client.get(path).status_code == 401
        assert client.get(path, headers={"Authorization": "Bearer nope"}).status_code == 401
    assert client.post("/api/v1/pihole/pause").status_code == 401


def test_healthz_open(client):
    assert client.get("/healthz").json()["ok"] is True


def test_dash_shape_and_size(client):
    r = client.get("/api/v1/dash", headers=H)
    assert r.status_code == 200
    assert len(r.content) < 8 * 1024, len(r.content)
    d = r.json()
    for sec in ("ambient", "homelab", "printer"):
        assert d[sec]["ok"] is True and d[sec]["ts"] > 0
    assert d["power"]["p110"]["ok"] and len(d["power"]["apdcl"]) == 2
    assert {"v", "ts", "alerts"} <= d.keys()


def test_wake_default(client):
    w = client.get("/api/v1/wake", headers=H).json()
    assert w["wake"] is False and 60 <= w["sleep_hint_s"] <= 3600


def test_pause_rate_limited(client):
    assert client.post("/api/v1/pihole/pause", headers=H).status_code == 200
    assert client.post("/api/v1/pihole/pause", headers=H).status_code == 429


def test_fw_latest_none(client):
    assert client.get("/api/v1/fw/latest", headers=H).json() == {"version": None}


def test_fw_publish_flow(tmp_path):
    import hashlib
    import json as _j
    from dash_agg.app import make_app
    from fastapi.testclient import TestClient
    from dash_agg.config import Settings as _S
    fw = tmp_path / "fw"
    fw.mkdir()
    body = b"\xe9" + b"x" * 1000
    img = body + hashlib.sha256(body).digest()
    (fw / "dash-0.2.1.bin").write_bytes(img)
    (fw / "latest.json").write_text(_j.dumps({"version": "0.2.1", "file": "dash-0.2.1.bin",
                                              "sha256": img[-32:].hex(), "size": len(img)}))
    c = TestClient(make_app(_S({"DEVICE_TOKEN": TOKEN, "DASH_DATA_DIR": str(tmp_path)}), start_pollers=False))
    assert c.get("/api/v1/fw/image").status_code == 401
    r = c.get("/api/v1/fw/image", headers=H)
    assert r.status_code == 200 and r.content == img
    assert c.get("/api/v1/wake", headers=H).json()["fw"] == "0.2.1"
    assert c.get("/api/v1/fw/latest", headers=H).json()["version"] == "0.2.1"


def test_fw_image_missing(client):
    assert client.get("/api/v1/fw/image", headers=H).status_code == 404


def test_dismiss_alerts(tmp_path):
    from dash_agg.app import make_app
    from dash_agg.config import Settings as _S
    from dash_agg.state import STATE as _ST
    from fastapi.testclient import TestClient
    _ST.alerts[:] = [{"id": "array-calypso@1", "sev": "crit", "page": "homelab", "msg": "x", "wake": True, "t": 1}]
    _ST.dismissed.clear()
    c = TestClient(make_app(_S({"DEVICE_TOKEN": TOKEN, "DASH_DATA_DIR": str(tmp_path)}), start_pollers=False))
    assert c.get("/api/v1/wake", headers=H).json()["wake"] is True
    r = c.post("/api/v1/alerts/dismiss", headers=H, json={"all": True}).json()
    assert r["dismissed"] == ["array-calypso@1"]
    assert c.get("/api/v1/wake", headers=H).json()["wake"] is False
    al = c.get("/api/v1/dash", headers=H).json()["alerts"]
    assert al[0]["dis"] is True
    assert (tmp_path / "dismissed.json").exists()
    _ST.alerts.clear()
    _ST.dismissed.clear()
