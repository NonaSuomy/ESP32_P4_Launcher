#!/usr/bin/env python3
"""
Draws the Media Player's icon (88x88 PNG, apps/player/icon.png): a white screen with a play
triangle and a progress bar on a violet tile, in the style of the Camera and Clock icons (a
vertical gradient tile, one flat object). Drawn at 4x and scaled down for smooth edges.

    python apps/player/make_icon.py
"""
import os
from PIL import Image, ImageDraw

S = 4
N = 88 * S
HERE = os.path.dirname(os.path.abspath(__file__))


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def main():
    img = Image.new("RGBA", (N, N))
    d = ImageDraw.Draw(img)
    for y in range(N):                                                   # violet tile, light at the top
        d.line([(0, y), (N, y)], fill=lerp((112, 72, 196), (44, 24, 96), y / (N - 1)))
    white = (250, 250, 255, 255)
    shade = (214, 210, 236, 255)
    violet = (96, 58, 178, 255)
    coral = (255, 112, 96, 255)
    # screen, with a darker strip of film holes down each side
    d.rounded_rectangle([14 * S, 17 * S, 74 * S, 59 * S], radius=7 * S, fill=white)
    for x0 in (17, 66):
        for k in range(4):
            y0 = 22 + k * 9
            d.rounded_rectangle([x0 * S, y0 * S, (x0 + 5) * S, (y0 + 5) * S], radius=1 * S, fill=shade)
    # play triangle, a little right of centre so it looks centred
    cx, cy, r = 45 * S, 38 * S, 12 * S
    d.polygon([(cx - r * 0.75, cy - r), (cx - r * 0.75, cy + r), (cx + r, cy)], fill=violet)
    # progress bar with its knob
    d.rounded_rectangle([14 * S, 68 * S, 74 * S, 72 * S], radius=2 * S, fill=(255, 255, 255, 110))
    d.rounded_rectangle([14 * S, 68 * S, 44 * S, 72 * S], radius=2 * S, fill=coral)
    d.ellipse([39 * S, 64 * S, 49 * S, 76 * S - 2 * S], fill=white)
    img.resize((88, 88), Image.LANCZOS).save(os.path.join(HERE, "icon.png"))
    print("wrote icon.png")


if __name__ == "__main__":
    main()
