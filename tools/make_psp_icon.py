#!/usr/bin/env python3
"""Generate packaging/psp/ICON0.PNG (144x80), the PSP XMB icon.

Blue monitor-style design chosen 2026-12-28: cyan centred title,
yellow subtitle, and the MZ BASIC "Ready" prompt with its checker
cursor as 8x8-dot glyphs (bitmap below, white on blue).
Requires Pillow and DejaVu Sans Bold.
"""
from PIL import Image, ImageDraw, ImageFont
import os

READY = [
    ".#####........................#.........",
    ".#....#.......................#.........",
    ".#....#...####....###.....###.#..#....#.",
    ".#####...#....#......#...#...##..#....#.",
    ".#..#....######...####...#....#..#...##.",
    ".#...#...#.......#...#...#...##...###.#.",
    ".#....#...####....###.#...###.#.......#.",
    "..................................####..",
    ".#.#.#.#................................",
    "#.#.#.#.................................",
    ".#.#.#.#................................",
    "#.#.#.#.................................",
    ".#.#.#.#................................",
    "#.#.#.#.................................",
    ".#.#.#.#................................",
    "#.#.#.#.................................",
]

WHITE = (255, 255, 255)
CYAN = (0, 255, 255)
YELLOW = (255, 255, 0)
BLUE = (0, 0, 170)

def main():
    font_path = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
    im = Image.new("RGB", (144, 80), BLUE)
    d = ImageDraw.Draw(im)
    d.rectangle([4, 4, 139, 75], outline=WHITE, width=2)
    d.text((72, 15), "** Muze1500 **",
           font=ImageFont.truetype(font_path, 13), anchor="mm", fill=CYAN)
    d.text((10, 27), "MZ-1500 EMULATOR",
           font=ImageFont.truetype(font_path, 11), fill=YELLOW)
    for dy, line in enumerate(READY):
        for dx, ch in enumerate(line):
            if ch == "#":
                d.point((10 + dx, 50 + dy), fill=WHITE)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = os.path.join(root, "packaging", "psp", "ICON0.PNG")
    im.save(out)
    print("wrote", out)

if __name__ == "__main__":
    main()
