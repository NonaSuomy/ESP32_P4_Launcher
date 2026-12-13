#!/usr/bin/env python3
"""Draw the 88x88 Internet Archive launcher tile."""

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parent
SIZE = 88
SCALE = 4
N = SIZE * SCALE


def load_font(size: int) -> ImageFont.FreeTypeFont:
    for path in (
        "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSansNarrow-Bold.ttf",
    ):
        try:
            return ImageFont.truetype(path, size * SCALE)
        except OSError:
            pass
    return ImageFont.load_default()


def main() -> None:
    image = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)

    # Blue library tile, following the launcher’s simple, high-contrast icon style.
    x0, y0, x1, y1 = 2 * SCALE, 2 * SCALE, 86 * SCALE, 86 * SCALE
    for y in range(y0, y1 + 1):
        t = (y - y0) / (y1 - y0)
        color = tuple(round(a + (b - a) * t) for a, b in zip((42, 105, 139), (11, 31, 55)))
        draw.line((x0, y, x1, y), fill=(*color, 255))
    draw.rounded_rectangle((x0, y0, x1, y1), radius=12 * SCALE,
                           outline=(114, 205, 226, 255), width=1 * SCALE)

    # The Internet Archive’s classical-library mark: pediment, entablature,
    # columns, and plinth, drawn in a clean white/cyan palette.
    white = (245, 250, 248, 255)
    cyan = (118, 220, 235, 255)
    draw.polygon([(17 * SCALE, 23 * SCALE), (44 * SCALE, 10 * SCALE),
                  (71 * SCALE, 23 * SCALE)], fill=white)
    draw.polygon([(25 * SCALE, 21 * SCALE), (44 * SCALE, 12 * SCALE),
                  (63 * SCALE, 21 * SCALE)], fill=(23, 66, 90, 255))
    draw.line((21 * SCALE, 24 * SCALE, 67 * SCALE, 24 * SCALE),
              fill=cyan, width=2 * SCALE)
    draw.rounded_rectangle((18 * SCALE, 27 * SCALE, 70 * SCALE, 31 * SCALE),
                           radius=1 * SCALE, fill=white)
    for x in (23, 33, 43, 53, 63):
        draw.rounded_rectangle((x * SCALE, 32 * SCALE, (x + 4) * SCALE, 49 * SCALE),
                               radius=1 * SCALE, fill=white)
        draw.line((x * SCALE, 34 * SCALE, x * SCALE, 48 * SCALE),
                  fill=(174, 229, 236, 255), width=1 * SCALE)
    draw.rounded_rectangle((17 * SCALE, 50 * SCALE, 71 * SCALE, 54 * SCALE),
                           radius=1 * SCALE, fill=cyan)
    draw.rounded_rectangle((21 * SCALE, 55 * SCALE, 67 * SCALE, 58 * SCALE),
                           radius=1 * SCALE, fill=white)

    font = load_font(7)
    for label, y in (("INTERNET", 63), ("ARCHIVE", 73)):
        box = draw.textbbox((0, 0), label, font=font, stroke_width=0)
        width = box[2] - box[0]
        draw.text(((SIZE - width / SCALE) * SCALE / 2, y * SCALE), label,
                  font=font, fill=white, stroke_width=0)

    image.resize((SIZE, SIZE), Image.Resampling.LANCZOS).save(ROOT / "icon.png")


if __name__ == "__main__":
    main()
