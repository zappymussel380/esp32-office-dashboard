#!/bin/bash
# Publish a firmware build for OTA. Run on tortuga (pulls from compass CT106, pushes to spyglass CT109).
#   deploy/publish-fw.sh [build-dir]          default: /root/dash/firmware/build
# The version comes from the image itself; sha256 = the image's appended SHA-256 digest, which is what
# the board compares (esp_partition_get_sha256) after writing it.
set -euo pipefail
BUILD="${1:-/root/dash/firmware/build}"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
pct pull 106 "$BUILD/dash.bin" "$TMP/dash.bin"
read -r VER SHA SIZE < <(python3 - "$TMP/dash.bin" <<'PY'
import hashlib, struct, sys
d = open(sys.argv[1], "rb").read()
assert d[0] == 0xE9, "not an ESP app image"
off = 24 + 8  # image header + first segment header -> esp_app_desc_t
magic, = struct.unpack_from("<I", d, off)
assert magic == 0xABCD5432, "no app descriptor"
ver = d[off + 16: off + 48].split(b"\0")[0].decode()
digest = d[-32:]
assert hashlib.sha256(d[:-32]).digest() == digest, "image has no appended SHA-256"
print(ver, digest.hex(), len(d))
PY
)
FILE="dash-$VER.bin"
pct exec 109 -- install -d -o dash -g dash -m 750 /var/lib/dash-agg/fw
pct push 109 "$TMP/dash.bin" "/var/lib/dash-agg/fw/$FILE"
printf '{"version":"%s","file":"%s","sha256":"%s","size":%s}\n' "$VER" "$FILE" "$SHA" "$SIZE" > "$TMP/latest.json"
pct push 109 "$TMP/latest.json" /var/lib/dash-agg/fw/latest.json.tmp
pct exec 109 -- bash -c "chown dash:dash /var/lib/dash-agg/fw/$FILE /var/lib/dash-agg/fw/latest.json.tmp && chmod 640 /var/lib/dash-agg/fw/$FILE /var/lib/dash-agg/fw/latest.json.tmp && mv /var/lib/dash-agg/fw/latest.json.tmp /var/lib/dash-agg/fw/latest.json"
echo "published $VER ($SIZE bytes, sha256 ${SHA:0:12}...)"
