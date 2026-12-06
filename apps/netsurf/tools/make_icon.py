#!/usr/bin/env python3
"""Draws apps/netsurf/icon.png (88x88, the home screen tile): a globe with a pointer.
Plain Python (zlib), no imaging library.   python apps/netsurf/tools/make_icon.py"""
import math
import os
import struct
import zlib

N = 88
SS = 4                                   # supersampling per axis


def sample(x, y):
    """colour (r, g, b, a) at a point in 0..N"""
    cx, cy, r = 44.0, 42.0, 34.0
    dx, dy = x - cx, y - cy
    d = math.hypot(dx, dy)
    # pointer (arrow) at the lower right, drawn over the globe
    px, py = x - 56, y - 52
    if 0 <= px and 0 <= py and py <= 30 and px <= py * 0.62 and not (py > 20 and px < 3):
        edge = px > py * 0.62 - 2.2 or px < 1.6 or py > 28.4 or (py > 18.6 and px < 4.6)
        return (20, 20, 30, 255) if edge else (250, 250, 250, 255)
    if d > r:
        return (0, 0, 0, 0)
    if d > r - 2.2:
        return (16, 60, 140, 255)                      # rim
    # sphere coordinates for meridians / parallels
    nx, ny = dx / r, dy / r
    nz = math.sqrt(max(0.0, 1 - nx * nx - ny * ny))
    lat = math.asin(ny)
    lon = math.atan2(nx, nz)
    grid = False
    for k in (-2, -1, 0, 1, 2):
        if abs(lat - k * math.pi / 6) < 0.035:
            grid = True
        if abs(lon - k * math.pi / 5) < 0.045 * (1 / max(0.25, nz)):
            grid = True
    shade = 0.55 + 0.45 * (0.6 * nz - 0.3 * nx - 0.4 * ny + 0.3)
    shade = max(0.35, min(1.0, shade))
    if grid:
        return (int(200 * shade + 40), int(230 * shade + 25), 255, 255)
    return (int(30 * shade), int(110 * shade + 20), int(230 * shade + 25), 255)


def main():
    rows = []
    for y in range(N):
        row = bytearray([0])
        for x in range(N):
            acc = [0, 0, 0, 0]
            for sy in range(SS):
                for sx in range(SS):
                    c = sample(x + (sx + 0.5) / SS, y + (sy + 0.5) / SS)
                    a = c[3]
                    acc[0] += c[0] * a
                    acc[1] += c[1] * a
                    acc[2] += c[2] * a
                    acc[3] += a
            if acc[3]:
                row += bytes([acc[0] // acc[3], acc[1] // acc[3], acc[2] // acc[3], acc[3] // (SS * SS)])
            else:
                row += bytes(4)
        rows.append(bytes(row))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", N, N, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b"")
    out = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "icon.png")
    with open(out, "wb") as f:
        f.write(png)
    print(out, len(png), "bytes")


if __name__ == "__main__":
    main()
