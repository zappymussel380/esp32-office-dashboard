#!/bin/bash
# Prompt for a Wi-Fi network and store it in the dashboard's NVS (slot 0..2). Password is not echoed or logged.
set -e
slot=${1:-0}
read -rp "SSID for slot $slot: " ssid
read -rsp "Password: " pass; echo
. /root/esp/esp-idf/export.sh >/dev/null 2>&1
T=$(dirname "$0")
python3 "$T/dashser.py" boot 3 >/dev/null   # wake it if asleep (emulated BOOT press)
python3 "$T/dashser.py" cmd "set ssid$slot $ssid" 1 | grep -E "OK|ERR" || true
python3 "$T/dashser.py" cmd "set pass$slot $pass" 1 | grep -E "OK|ERR" | sed 's/pass.*/pass <hidden>/' || true
echo "Saved. Reboot the board (dashser.py reset) to connect."
