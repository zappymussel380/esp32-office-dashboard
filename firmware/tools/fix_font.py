"""Post-process lv_font_conv output for LVGL 9: drop the v8 glyph cache, set a fallback font.
Usage: fix_font.py file.c name fallback"""
import re
import sys

path, name, fb = sys.argv[1:4]
s = open(path).read()
s, n = re.subn(r"#if LV_VERSION_CHECK\(8, 0, 0\)\n/\*Store all the custom data of the font\*/\n\s*static\s+lv_font_fmt_txt_glyph_cache_t cache;\n"
                r"static const lv_font_fmt_txt_dsc_t font_dsc = \{\n#else\nstatic lv_font_fmt_txt_dsc_t font_dsc = \{\n#endif\n",
                "/*Store all the custom data of the font*/\nstatic const lv_font_fmt_txt_dsc_t font_dsc = {\n", s)
assert n == 1, "font_dsc block not found"
s = re.sub(r",?\n#if LV_VERSION_CHECK\(8, 0, 0\)\n    \.cache = &cache\n#endif\n", "\n", s)
i = s.index("/*Initialize a public general font descriptor*/")
j = s.index(f"#endif /*#if {name.upper()}*/")
line_h = re.search(r"\.line_height = (\d+)", s[i:]).group(1)
base = re.search(r"\.base_line = (-?\d+)", s[i:]).group(1)
upos = re.search(r"\.underline_position = (-?\d+)", s[i:]).group(1)
uth = re.search(r"\.underline_thickness = (\d+)", s[i:]).group(1)
s = s[:i] + f"""/*Initialize a public general font descriptor*/
extern const lv_font_t {fb};
const lv_font_t {name} = {{
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,
    .line_height = {line_h},
    .base_line = {base},
    .subpx = LV_FONT_SUBPX_NONE,
    .underline_position = {upos},
    .underline_thickness = {uth},
    .dsc = &font_dsc,
    .fallback = &{fb},  /* LV_SYMBOL_* glyphs */
    .user_data = NULL,
}};

""" + s[j:]
assert "cache" not in s.split("font_dsc = {")[1].split("};")[0], "cache field left"
open(path, "w").write(s)
