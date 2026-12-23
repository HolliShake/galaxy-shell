#!/usr/bin/env python3
"""png-check.py — assert a GalaxyShell screenshot is a real, painted scene.

Usage: png-check.py <file> [--panel-band]
Exit 0 = good; nonzero + message on stderr = failed.

Decodes the PNG (RGB/RGBA8), then checks:
  * it decodes at all and is not empty
  * the color count is above the blank threshold (>128 distinct colors)
  * with --panel-band: the top strip paints differently from the middle
    row (the panel bar is visible over the wallpaper)
"""
import sys
import struct
import zlib


def decode(path):
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('not a PNG')
    pos, ihdr, idat = 8, None, []
    while pos < len(data):
        length, typ = struct.unpack('>I4s', data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        if typ == b'IHDR':
            ihdr = struct.unpack('>IIBBBBB', chunk)
        elif typ == b'IDAT':
            idat.append(chunk)
        pos += 12 + length
    if ihdr is None or not idat:
        raise ValueError('missing IHDR/IDAT')
    w, h, depth, ctype = ihdr[0], ihdr[1], ihdr[2], ihdr[3]
    if depth != 8 or ctype not in (2, 6):
        raise ValueError(f'not RGB/RGBA8 (depth={depth} ctype={ctype})')
    bpp = 3 if ctype == 2 else 4
    raw = zlib.decompress(b''.join(idat))
    stride = w * bpp
    px = bytearray(w * h * bpp)
    prev = bytearray(stride)
    for y in range(h):
        off = y * (stride + 1)
        ft = raw[off]
        line = bytearray(raw[off + 1:off + 1 + stride])
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if ft == 1:
                line[x] = (line[x] + a) & 0xff
            elif ft == 2:
                line[x] = (line[x] + b) & 0xff
            elif ft == 3:
                line[x] = (line[x] + (a + b) // 2) & 0xff
            elif ft == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 0xff
        px[y * stride:(y + 1) * stride] = line
        prev = line
    return px, w, h, bpp


def rowcolors(px, w, bpp, y):
    s = set()
    for x in range(0, w, max(1, w // 256)):
        s.add(bytes(px[y * w * bpp + x * bpp:y * w * bpp + x * bpp + bpp]))
    return s


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    flags = {a for a in sys.argv[1:] if a.startswith('--')}
    if not args:
        print('usage: png-check.py <file> [--panel-band]', file=sys.stderr)
        return 2
    path = args[0]
    try:
        px, w, h, bpp = decode(path)
    except Exception as exc:
        print(f'png-check: {path}: {exc}', file=sys.stderr)
        return 1
    colors = set()
    for i in range(0, len(px), bpp):
        colors.add(bytes(px[i:i + bpp]))
        if len(colors) > 4096:
            break
    if len(colors) <= 128:
        print(f'png-check: {path}: nearly blank '
              f'({len(colors)} colors)', file=sys.stderr)
        return 1
    if '--panel-band' in flags:
        top, mid = rowcolors(px, w, bpp, 8), rowcolors(px, w, bpp, h // 2)
        if not top or not mid or top == mid:
            print(f'png-check: {path}: top band (panel) does not differ '
                  'from the wallpaper', file=sys.stderr)
            return 1
    print(f'png-check: {path}: OK {w}x{h}, '
          f'{min(len(colors), 4096)}+ colors'
          + (', panel band painted' if '--panel-band' in flags else ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())
