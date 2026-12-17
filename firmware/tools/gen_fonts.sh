#!/bin/bash
# Regenerate the Inter LVGL fonts (example.com uses Inter).
# Needs: lv_font_conv (npm i lv_font_conv@1.5.2) and the Inter 4.x TTFs (github.com/rsms/inter releases).
# Usage: gen_fonts.sh <dir with Inter-*.ttf> <lv_font_conv binary>
set -euo pipefail
TTF=$1; CONV=$2
OUT=$(cd "$(dirname "$0")/../main/assets" && pwd)
TEXT="-r 0x20-0x7E -r 0xB0,0xB7,0xD7,0x2013,0x2014,0x2022,0x2026,0x20B9,0x2191,0x2193"
gen() { # name ttf size fallback ranges...
  local name=$1 ttf=$2 size=$3 fb=$4; shift 4
  "$CONV" --font "$TTF/$ttf" "$@" --size "$size" --bpp 4 --no-compress --format lvgl \
    --lv-include lvgl.h -o "$OUT/$name.c" >/dev/null
  python3 "$(dirname "$0")/fix_font.py" "$OUT/$name.c" "$name" "$fb"
  echo "$name.c $(wc -c < "$OUT/$name.c")"
}
gen inter_12 Inter-SemiBold.ttf 12 lv_font_montserrat_12 $TEXT
gen inter_14 Inter-Medium.ttf 14 lv_font_montserrat_14 $TEXT
gen inter_16 Inter-Medium.ttf 16 lv_font_montserrat_16 $TEXT
gen inter_20 Inter-SemiBold.ttf 20 lv_font_montserrat_20 $TEXT
gen inter_28 Inter-SemiBold.ttf 28 lv_font_montserrat_28 $TEXT
gen inter_44 Inter-SemiBold.ttf 44 lv_font_montserrat_40 $TEXT
gen inter_96 Inter-Regular.ttf 96 lv_font_montserrat_48 -r 0x20,0x2D,0x30-0x3A,0xB0
