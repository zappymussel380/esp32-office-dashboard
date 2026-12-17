from fastapi.testclient import TestClient

from dash_agg import config
from dash_agg.app import make_app


def _client(tmp_path, web_token="w3b"):
    s = config.Settings(raw={"DEVICE_TOKEN": "dev", "WEB_TOKEN": web_token, "DASH_DATA_DIR": str(tmp_path)})
    return TestClient(make_app(s, start_pollers=False))


def test_page_served_without_token(tmp_path):
    r = _client(tmp_path).get("/")
    assert r.status_code == 200 and "Office Dashboard" in r.text
    assert "frame-ancestors 'none'" in r.headers["content-security-policy"]


def test_web_data_needs_web_token_not_device_token(tmp_path):
    c = _client(tmp_path)
    assert c.get("/web/v1/dash").status_code == 401
    assert c.get("/web/v1/dash", headers={"Authorization": "Bearer dev"}).status_code == 401
    r = c.get("/web/v1/dash", headers={"X-Web-Token": "w3b"})
    assert r.status_code == 200 and "homelab" in r.json()


def test_web_disabled_without_configured_token(tmp_path):
    c = _client(tmp_path, web_token="")
    assert c.get("/web/v1/dash", headers={"X-Web-Token": ""}).status_code == 401
