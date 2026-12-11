#!/usr/bin/env python3
"""ppmstat.py — sample a PPM screenshot and report the dominant
non-background colors, so we can tell which sample window is visible."""
import sys

def load(path):
    with open(path, "rb") as f:
        data = f.read()
    # P6 header: magic, width height, maxval, then binary
    parts = data.split(b"\n", 3)
    magic = parts[0]
    wh = parts[1].split()
    w, h = int(wh[0]), int(wh[1])
    maxval = int(parts[2])
    pix = parts[3]
    return w, h, pix

def main():
    path = sys.argv[1]
    w, h, pix = load(path)
    # sample a grid of points
    colors = {}
    for yy in range(h // 6, h, h // 5):
        for xx in range(w // 6, w, w // 5):
            off = (yy * w + xx) * 3
            r, g, b = pix[off], pix[off + 1], pix[off + 2]
            key = (r, g, b)
            colors[key] = colors.get(key, 0) + 1
    for (r, g, b), n in sorted(colors.items(), key=lambda kv: -kv[1])[:8]:
        print(f"#{r:02x}{g:02x}{b:02x} x{n}")

main()
