"""Generate cp/res/tile.bmp: a 128x128 24-bit BMP face-scan glyph (no dependencies)."""
import math
import os
import struct
import sys

W = H = 128
BG = (0x1E, 0x2A, 0x3A)      # slate
FG = (0xF2, 0xF5, 0xF8)      # near-white
ACCENT = (0x3D, 0xD6, 0xA8)  # scan green


def render():
    px = [[BG for _ in range(W)] for _ in range(H)]

    def put(x, y, c):
        if 0 <= x < W and 0 <= y < H:
            px[y][x] = c

    def ring(cx, cy, rx, ry, t, c, start=0.0, end=2 * math.pi):
        for y in range(H):
            for x in range(W):
                dx, dy = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
                d = math.hypot(dx, dy)
                if abs(d - 1.0) * min(rx, ry) <= t / 2:
                    a = math.atan2(dy, dx) % (2 * math.pi)
                    if start <= a <= end:
                        put(x, y, c)

    def disc(cx, cy, r, c):
        for y in range(H):
            for x in range(W):
                if math.hypot(x + 0.5 - cx, y + 0.5 - cy) <= r:
                    put(x, y, c)

    # face outline, eyes, smile
    ring(64, 62, 30, 36, 4, FG)
    disc(52, 54, 4, FG)
    disc(76, 54, 4, FG)
    ring(64, 66, 15, 13, 4, FG, start=math.radians(25), end=math.radians(155))

    # corner scan brackets
    L, T, M = 14, 4, 12
    for (x0, y0, sx, sy) in ((M, M, 1, 1), (W - 1 - M, M, -1, 1), (M, H - 1 - M, 1, -1), (W - 1 - M, H - 1 - M, -1, -1)):
        for i in range(L):
            for j in range(T):
                put(x0 + sx * i, y0 + sy * j, ACCENT)
                put(x0 + sx * j, y0 + sy * i, ACCENT)

    # scan line
    for x in range(22, W - 22):
        for y in (63, 64):
            if px[y][x] == BG:
                put(x, y, ACCENT)
    return px


def write_bmp(path, px):
    row = W * 3
    pad = (4 - row % 4) % 4
    size = (row + pad) * H
    with open(path, "wb") as f:
        f.write(struct.pack("<2sIHHI", b"BM", 54 + size, 0, 0, 54))
        f.write(struct.pack("<IiiHHIIiiII", 40, W, H, 1, 24, 0, size, 2835, 2835, 0, 0))
        for y in range(H - 1, -1, -1):  # bottom-up
            for (r, g, b) in px[y]:
                f.write(bytes((b, g, r)))
            f.write(b"\0" * pad)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "res", "tile.bmp")
    write_bmp(out, render())
    print(os.path.abspath(out))
