#!/bin/bash
# Build the desktop UI simulator and render PNGs: sim/build.sh <dash.json> <outdir> <python-with-Pillow>
set -euo pipefail
SIM=$(cd "$(dirname "$0")" && pwd); FW=$SIM/..; B=$SIM/build
LV=$FW/managed_components/lvgl__lvgl
CJ=${IDF_PATH:-/root/esp/esp-idf}/components/json/cJSON
mkdir -p "$B/obj" "$2"
CF="-O1 -w -DLV_CONF_INCLUDE_SIMPLE -I$SIM -I$SIM/stubs -I$LV -I$CJ"
if [ ! -f "$B/liblvgl.a" ]; then
  find "$LV/src" -name '*.c' | xargs -P"$(nproc)" -I{} sh -c 'gcc '"$CF"' -c "$1" -o "'"$B"'/obj/$(echo "$1" | md5sum | cut -c1-12).o"' _ {}
  ar rcs "$B/liblvgl.a" "$B"/obj/*.o
fi
cp "$FW/main/ui.c" "$FW/main/ui.h" "$B/"
gcc $CF -I"$B" -o "$B/sim" "$SIM/sim_main.c" "$B/ui.c" "$FW"/main/assets/*.c "$CJ/cJSON.c" "$B/liblvgl.a" -lm
"$B/sim" "$1" "$2"
"$3" - "$2" <<'PY'
import glob, sys
from PIL import Image
for f in sorted(glob.glob(sys.argv[1] + "/*.rgb")):
    raw = open(f, "rb").read()
    Image.frombytes("RGB", (800, 480), raw, "raw", "BGR;16").save(f[:-4] + ".png")
PY
ls "$2"/*.png
