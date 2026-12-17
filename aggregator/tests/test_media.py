import time

from dash_agg.app import slim_homelab
from dash_agg.sources import media


def test_qbit_sab_merge_sorts_by_eta():
    qb = media.parse_qbit([{"name": "Show.S01", "progress": 0.5, "eta": 600}, {"name": "Big", "progress": 0.1, "eta": 8640000}],
                          {"dl_info_speed": 1000, "up_info_speed": 50})
    sab = media.parse_sab({"queue": {"kbpersec": "2.0", "noofslots": 1,
                                     "slots": [{"filename": "Film", "percentage": "80", "timeleft": "0:01:00", "status": "Downloading"}]}})
    dl = media.merge_dl(qb, sab)
    assert dl["down"] == 1000 + 2048 and dl["n"] == 3 and dl["up"] == 50
    assert [i["n"] for i in dl["items"]] == ["Film", "Show.S01", "Big"]   # unknown eta last
    assert dl["items"][2]["eta"] == -1 and dl["src"] == ["qbit", "sab"]


def test_merge_with_one_service_down():
    dl = media.merge_dl(None, None)
    assert dl["ok"] is False and dl["items"] == []


def test_sonarr_radarr_upcoming():
    now = time.time()
    iso = lambda dt_s: time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now + dt_s))
    tv = media.parse_sonarr([
        {"airDateUtc": iso(7200), "seasonNumber": 2, "episodeNumber": 5, "series": {"title": "Severance"}, "hasFile": False},
        {"airDateUtc": iso(-3 * 86400), "seasonNumber": 1, "episodeNumber": 1, "series": {"title": "Old"}},
        {"airDateUtc": iso(3600), "seasonNumber": 1, "episodeNumber": 9, "series": {"title": "Andor"}, "hasFile": True},
    ], now)
    assert [(e["s"], e["e"], e["f"]) for e in tv] == [("Andor", "S01E09", True), ("Severance", "S02E05", False)]
    mv = media.parse_radarr([{"title": "Dune", "inCinemas": iso(-90 * 86400), "digitalRelease": iso(5 * 86400)}], now)
    assert mv[0]["k"] == "digital" and mv[0]["n"] == "Dune"


def test_slim_homelab_keeps_only_broken():
    s = {"homelab": {"lxc": [{"id": 1, "st": "running"}, {"id": 2, "st": "stopped"}],
                     "ctr": [{"name": "a", "h": "healthy"}, {"name": "b", "h": "exited"}, {"name": "c", "h": "running"}]}}
    h = slim_homelab(s)["homelab"]
    assert h["lxc_n"] == 2 and h["lxc"] == [{"id": 2, "st": "stopped"}]
    assert h["ctr_n"] == 3 and [c["name"] for c in h["ctr"]] == ["b"]
