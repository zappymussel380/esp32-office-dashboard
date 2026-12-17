from dash_agg.alerts import AlertEngine
from dash_agg.config import Settings
from dash_agg.state import State


def mk(tmp_path):
    e = AlertEngine(Settings({"DASH_DATA_DIR": str(tmp_path)}))
    e.started = 0  # past the startup grace period
    return e, State()


def ids(st):
    return [a["id"] for a in st.alerts_snapshot()]


def test_container_alert_stable_id_and_clear(tmp_path):
    eng, st = mk(tmp_path)
    st.merge_sub("homelab", "ctr", [{"lxc": "rishberryTV", "name": "sonarr", "h": "unhealthy"}])
    eng.evaluate(st, now=1000)
    eng.evaluate(st, now=1030)
    assert ids(st) == ["ctr-sonarr@1000"]
    assert st.alerts_snapshot()[0]["wake"] is True
    # restart keeps the same id (no re-wake)
    eng2 = AlertEngine(Settings({"DASH_DATA_DIR": str(tmp_path)}))
    eng2.started = 0
    st2 = State()
    st2.merge_sub("homelab", "ctr", [{"lxc": "x", "name": "sonarr", "h": "unhealthy"}])
    eng2.evaluate(st2, now=5000)
    assert ids(st2) == ["ctr-sonarr@1000"]
    # clears, then a new occurrence gets a new id
    st.merge_sub("homelab", "ctr", [{"lxc": "x", "name": "sonarr", "h": "healthy"}])
    eng.evaluate(st, now=2000)
    assert ids(st) == []
    st.merge_sub("homelab", "ctr", [{"lxc": "x", "name": "sonarr", "h": "exited"}])
    eng.evaluate(st, now=3000)
    assert ids(st) == ["ctr-sonarr@3000"]


def test_wan_down_needs_sustained_failure(tmp_path):
    eng, st = mk(tmp_path)
    st.merge_sub("homelab", "wan", {"up": False, "ms": None})
    for t in range(3):
        eng.evaluate(st, now=100 + t * 30)
    assert ids(st) == []
    eng.evaluate(st, now=200)
    assert ids(st) == ["wan-down@200"]


def test_balance_thresholds_and_order(tmp_path):
    eng, st = mk(tmp_path)
    st.set_power("apdcl", [{"label": "Home", "bal": 80.0}, {"label": "Office", "bal": -5.0}])
    st.raise_alert("print-done-x", "info", "printer", "done", wake=True)
    eng.evaluate(st, now=100)
    got = ids(st)
    assert got[0] == "bal0-Office@100" and "bal100-Home@100" in got and got[-1] == "print-done-x"


def test_info_alert_expires(tmp_path):
    eng, st = mk(tmp_path)
    st.raise_alert("print-done-x", "info", "printer", "done", wake=True)
    st.alerts[0]["t"] = 0
    eng.evaluate(st, now=7 * 3600)
    assert ids(st) == []


def test_degraded_array_alerts(tmp_path):
    eng, st = mk(tmp_path)
    st.merge_sub("homelab", "arrays", [{"name": "calypso", "ok": False, "note": "DEGRADED _U, sdd faulty"}])
    eng.evaluate(st, now=10)
    a = st.alerts_snapshot()[0]
    assert a["id"] == "array-calypso@10" and "DEGRADED" in a["msg"] and "t" not in a


def test_restart_grace_keeps_ids(tmp_path):
    eng, st = mk(tmp_path)
    st.merge_sub("homelab", "arrays", [{"name": "calypso", "ok": False, "note": "DEGRADED"}])
    eng.evaluate(st, now=100)
    # restart: fresh engine + empty state (host source not loaded yet)
    eng2 = AlertEngine(Settings({"DASH_DATA_DIR": str(tmp_path)}))
    eng2.started = 1000
    st2 = State()
    eng2.evaluate(st2, now=1010)          # within grace: nothing cleared
    st2.merge_sub("homelab", "arrays", [{"name": "calypso", "ok": False, "note": "DEGRADED"}])
    eng2.evaluate(st2, now=1040)
    assert ids(st2) == ["array-calypso@100"]
