"""Filo's icon: a folder, its tab at the top left. Python's standard library only.

    python res/make_icon.py      # writes res/icon.png (256 x 256)
"""
import os
import struct
import zlib

N = 256
BACK = (214, 148, 30)      # the folder's back and tab
FRONT = (250, 196, 62)     # its front
LINE = (255, 226, 140)     # the highlight along the front's top

px = [[(0, 0, 0, 0) for _ in range(N)] for _ in range(N)]


def cover(x, y, inside):
    hits = 0
    for sy in range(4):
        for sx in range(4):
            if inside(x + (sx + 0.5) / 4, y + (sy + 0.5) / 4):
                hits += 1
    return hits / 16


def blend(x, y, rgb, a):
    if a <= 0:
        return
    r, g, b, da = px[y][x]
    oa = a + da / 255 * (1 - a)
    if oa <= 0:
        return
    mix = lambda c, d: (c * a + d * (da / 255) * (1 - a)) / oa
    px[y][x] = (round(mix(rgb[0], r)), round(mix(rgb[1], g)), round(mix(rgb[2], b)), round(oa * 255))


def rounded(x0, y0, x1, y1, rad):
    def inside(x, y):
        if x < x0 or x > x1 or y < y0 or y > y1:
            return False
        cx = min(max(x, x0 + rad), x1 - rad)
        cy = min(max(y, y0 + rad), y1 - rad)
        return (x - cx) ** 2 + (y - cy) ** 2 <= rad * rad
    return inside


def fill(x0, y0, x1, y1, rad, rgb):
    shape = rounded(x0, y0, x1, y1, rad)
    for y in range(max(0, int(y0) - 1), min(N, int(y1) + 2)):
        for x in range(max(0, int(x0) - 1), min(N, int(x1) + 2)):
            blend(x, y, rgb, cover(x, y, shape))


fill(20, 44, 124, 110, 16, BACK)      # the tab
fill(20, 68, 236, 216, 20, BACK)      # the back
fill(20, 96, 236, 216, 20, FRONT)     # the front
fill(36, 104, 220, 110, 3, LINE)

raw = b"".join(b"\x00" + b"".join(struct.pack("BBBB", *p) for p in row) for row in px)


def chunk(tag, data):
    c = struct.pack(">I", len(data)) + tag + data
    return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", N, N, 8, 6, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "icon.png")
with open(out, "wb") as f:
    f.write(png)
print("wrote", out, len(png), "bytes")
