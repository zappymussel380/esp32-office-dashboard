from dash_agg.sources.claude import to_section


def test_section_without_limits():
    doc = {"ts": 1000, "tok": 2155113, "usd": 1.834, "usd_mo": 195.88, "usd7": [0, 1.96, 15.13, 0, 0, 1.17, 1.83],
           "model": "Opus 5.5", "lim": None}
    sec, fresh = to_section(doc, 1100)
    assert fresh and sec["usd"] == 1.83 and sec["mdl"] == "Opus 5.5" and "lim" not in sec and len(sec["usd7"]) == 7


def test_section_with_limits_and_staleness():
    doc = {"ts": 1000, "lim": {"h5": 39, "h5r": 5000, "wk": 52, "wkr": 9000, "ts": 900}}
    sec, fresh = to_section(doc, 1000 + 3600)
    assert not fresh
    assert sec["lim"]["h5"] == 39 and sec["lim"]["wkr"] == 9000 and sec["lim"]["old"] is True


def test_section_rupees():
    doc = {"ts": 1000, "usd": 6.24, "fx": 92.1, "inr": 574, "inr_mo": 18446, "inr7": [0, 181, 1394, 0, 0, 108, 574]}
    sec, _ = to_section(doc, 1000)
    assert sec["inr"] == 574 and sec["inr_mo"] == 18446 and sec["inr7"][-1] == 574 and sec["fx"] == 92.1
    assert "inr" not in to_section({"ts": 1000, "usd": 1.0}, 1000)[0]
