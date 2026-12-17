#!/bin/bash
# Load the mTLS client cert + key into the board's NVS over serial (never printed).
# usage: tools/setpem.sh <client.crt> <client.key>    (run with the IDF env exported, board awake)
set -euo pipefail
cd "$(dirname "$0")"
T=./dashser.py
load() {  # <cert|key> <file>
    python3 $T cmd "pem $1 begin" 0.5 >/dev/null
    { base64 -w0 "$2"; echo; } | fold -w 180 | while read -r chunk || [ -n "$chunk" ]; do
        [ -n "$chunk" ] || continue
        python3 $T cmd "pem $1 add $chunk" 0.3 >/dev/null
    done
    python3 $T cmd "pem $1 save" 1 | grep -aE "saved|ERR" | tail -1
}
python3 $T boot 3 >/dev/null || true   # wake it if asleep
load cert "$1"
load key "$2"
python3 $T cmd "pem cert show" 0.5 | grep -a "cert:" | tail -1
python3 $T cmd "pem key show" 0.5 | grep -a "key:" | tail -1
