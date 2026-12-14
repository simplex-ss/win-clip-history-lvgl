#!/usr/bin/env python3
"""Rasterize Material SVG icons (already at 96px PNG via rsvg-convert) into LVGL raw images."""
from PIL import Image
import pathlib
root = pathlib.Path(__file__).resolve().parent.parent / "src/ui/icons"
out_h = []
out_c = []
import subprocess
for name in ["delete", "close"]:
    subprocess.run(["rsvg-convert", "-w", "96", "-h", "96", str(root / f"{name}.svg"), "-o", str(root / f"{name}.png")], check=True)
    im = Image.open(root / f"{name}.png").convert("RGBA")
    assert im.size == (96, 96), im.size
    px = im.tobytes()  # RGBA per pixel; source is black on transparent
    # LVGL ARGB8888 in memory (little-endian) is B,G,R,A
    bgra = bytearray()
    for i in range(0, len(px), 4):
        r, g, b, a = px[i], px[i+1], px[i+2], px[i+3]
        bgra += bytes([b, g, r, a])
    var = f"icon_{name}_data"
    out_c.append(f"static const uint8_t {var}[] = {{")
    for i in range(0, len(bgra), 16):
        out_c.append("  " + ",".join(f"0x{x:02x}" for x in bgra[i:i+16]) + ",")
    out_c.append("};")
    out_c.append(f"const lv_image_dsc_t icon_{name} = {{ .header = {{ .cf = LV_COLOR_FORMAT_ARGB8888, .w = 96, .h = 96, .stride = 96*4, .flags = 0 }}, .data_size = sizeof({var}), .data = {var}, .reserved = NULL }};")
    out_h.append(f"extern const lv_image_dsc_t icon_{name};")
(root.parent / "icons.h").write_text("#pragma once\n#include \"lvgl.h\"\n" + "\n".join(out_h) + "\n")
(root.parent / "icons.c").write_text('#include "icons.h"\n' + "\n".join(out_c) + "\n")
print("generated icons.c/h")
