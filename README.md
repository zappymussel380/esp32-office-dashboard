# ESP32 office dashboard

A wall dashboard for a homelab on a Waveshare ESP32-S3-Touch-LCD-4.3 (800×480 touch, 8 MB PSRAM). It shows weather, services, storage, media, the 3D printer and its queue, power use, and Claude usage. A small Python service does all the talking to other systems; the board fetches one compact JSON document and sleeps most of the time.

![All eight pages, rendered by the desktop simulator](docs/pages.png)

## How it fits together

```
 Proxmox host                    aggregator (LXC)                    board
 ─────────────                   ────────────────                    ─────
 host-collector/  ──writes──▶    /var/lib/dash/*.json  (read-only)
   dash-host-collect   (5 min)         │
   dash-claude-collect (2 min)         ▼
                                 FastAPI app  ──/api/v1/dash──▶  ESP32-S3 (LVGL 9)
 Bambuddy, Jellyfin, Pi-hole,  ◀──polls──  sources/*.py          wakes on touch / timer,
 *arr, qBittorrent, SABnzbd,                                     sleeps with the screen off
 Open-Meteo, Tapo plug bridge
```

- **`aggregator/`** – FastAPI + uvicorn. Each source (`dash_agg/sources/`) polls on its own interval and writes one section of the state; `/api/v1/dash` returns all of it, trimmed to stay under the board's 6 KB wake cache. Alerts (failed containers, degraded arrays, internet down, low prepaid balance, print finished/failed) are derived in `alerts.py` and can wake the board. There is also a read-only browser view at `/`.
- **`host-collector/`** – scripts plus systemd timers that run on the Proxmox host: SMART, md/btrfs arrays, disk space and container health (`dash-host-collect`), and Claude Code token use, API-equivalent cost and plan limits (`dash-claude-collect`).
- **`firmware/`** – ESP-IDF 5.4 + LVGL 9. Eight pages, deep sleep between checks, OTA updates with rollback, five Wi-Fi slots with roaming, and a serial console for configuration. `firmware/sim/` builds the same UI code for the desktop and renders every page to PNG.
- **`deploy/`** – the nginx site used to expose the API through a VPS with client-certificate (mTLS) authentication, and the firmware publish script.

## Building the firmware

```sh
. ~/esp/esp-idf/export.sh          # ESP-IDF v5.4
cd firmware
idf.py build flash monitor
```

Configuration lives in NVS and is set over the serial console:

```sh
tools/setwifi.sh 0                   # prompts for SSID + password, slot 0..4
python3 tools/dashser.py cmd "set url https://dash.example.com"
python3 tools/dashser.py cmd "set token <DEVICE_TOKEN>"
tools/setpem.sh client.crt client.key   # optional mTLS client certificate
```

With `url` left at `mock` the board shows built-in sample data.

## Running the aggregator

```sh
cd aggregator
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
cp ../.env.example /etc/dash/.env    # fill in, chmod 600
.venv/bin/python -m dash_agg.app
.venv/bin/pip install -r requirements-dev.txt && .venv/bin/python -m pytest
```

`aggregator/deploy/dash-aggregator.service` is the systemd unit used in production (runs as an unprivileged user with a read-only view of `/etc/dash` and the collector output).

## Simulator

```sh
firmware/sim/build.sh firmware/main/mock_dash.json /tmp/pages /path/to/python-with-Pillow
```

## Not in this repository

Secrets (`.env`, API keys, Wi-Fi credentials, client certificates) are never committed; the board keeps its own in NVS. The prepaid electricity meter source is private and not included; without it the two balance cards on the Power page stay empty.

## License

MIT. See [LICENSE](LICENSE). The Bambu Lab A1 product photo on the Printer page belongs to Bambu Lab.
