#!/usr/bin/env python3
"""Generate PS Vita LiveArea assets (8-bit indexed PNGs + template.xml) from the
user's GOG Resident Evil 3 icon (goggame-*.ico).
"""
import glob
import io
import os
import struct
import sys
from PIL import Image, ImageDraw

TEMPLATE_XML = """<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="1">
  <livearea-background>
    <image>bg.png</image>
  </livearea-background>
  <gate>
    <startup-image>startup.png</startup-image>
  </gate>
</livearea>
"""


def extract_ico_png(game_dir):
    icons = sorted(glob.glob(os.path.join(game_dir, "goggame-*.ico")))
    if not icons:
        return None
    d = open(icons[0], "rb").read()
    _, _, n = struct.unpack_from("<HHH", d, 0)
    best = None
    for i in range(n):
        w, h, _, _, _, _, size, off = struct.unpack_from("<BBBBHHII", d, 6 + 16 * i)
        w = w or 256
        if d[off : off + 8] == b"\x89PNG\r\n\x1a\n" and (best is None or w > best[0]):
            best = (w, d[off : off + size])
    return Image.open(io.BytesIO(best[1])).convert("RGBA") if best else None


def save_vita_png8(img, path):
    """PS Vita LiveArea requires 8-bit palettized (indexed) PNGs."""
    # Convert RGBA onto opaque dark canvas first if no alpha needed, or quantize RGBA
    if img.mode == "RGBA":
        q = img.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.FLOYDSTEINBERG)
    else:
        q = img.convert("RGB").quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG)
    q.save(path, format="PNG", optimize=True)


def main():
    game_dir = sys.argv[1]
    sys_dir = sys.argv[2]
    contents_dir = os.path.join(sys_dir, "livearea", "contents")
    os.makedirs(contents_dir, exist_ok=True)

    badge = extract_ico_png(game_dir)

    # 1. icon0.png (128x128, 8-bit indexed)
    icon = Image.new("RGBA", (128, 128), (14, 10, 12, 255))
    if badge:
        b = badge.resize((112, 112), Image.Resampling.LANCZOS)
        icon.alpha_composite(b, (8, 8))
    else:
        dr = ImageDraw.Draw(icon)
        dr.ellipse((14, 14, 114, 114), fill=(150, 18, 24, 255), outline=(220, 220, 220, 255), width=4)
    save_vita_png8(icon.convert("RGB"), os.path.join(sys_dir, "icon0.png"))

    # 2. bg.png (840x500, 8-bit indexed)
    bg = Image.new("RGB", (840, 500), (14, 10, 12))
    dr = ImageDraw.Draw(bg)
    for y in range(500):
        t = y / 499.0
        r = int(28 * (1.0 - t) + 8 * t)
        g = int(10 * (1.0 - t) + 6 * t)
        b_col = int(14 * (1.0 - t) + 10 * t)
        dr.line([(0, y), (840, y)], fill=(r, g, b_col))
    if badge:
        bg_rgba = bg.convert("RGBA")
        big = badge.resize((260, 260), Image.Resampling.LANCZOS)
        # Place emblem cleanly on left-center of LiveArea background
        bg_rgba.alpha_composite(big, (110, 120))
        bg = bg_rgba.convert("RGB")
    save_vita_png8(bg, os.path.join(contents_dir, "bg.png"))

    # 3. startup.png (280x158, 8-bit indexed)
    startup = Image.new("RGBA", (280, 158), (0, 0, 0, 0))
    dr = ImageDraw.Draw(startup)
    dr.rounded_rectangle((6, 6, 274, 152), radius=18, fill=(24, 14, 16, 235), outline=(185, 32, 36, 255), width=4)
    if badge:
        sm = badge.resize((96, 96), Image.Resampling.LANCZOS)
        startup.alpha_composite(sm, (92, 31))
    save_vita_png8(startup, os.path.join(contents_dir, "startup.png"))

    # 4. template.xml
    with open(os.path.join(contents_dir, "template.xml"), "w", encoding="utf-8", newline="\n") as f:
        f.write(TEMPLATE_XML)

    print("LiveArea assets written to", sys_dir)


if __name__ == "__main__":
    main()
