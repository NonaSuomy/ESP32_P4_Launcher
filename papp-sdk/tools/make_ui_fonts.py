#!/usr/bin/env python3
"""
Renders every bitmap face the kit and the apps use, from Montserrat (SIL Open Font License 1.1,
the copy that ships with LVGL). One script, one pinned rasteriser, three opt-in headers:

    papp/fonts/ui_fonts.h          F_SMALL, F_MED, F_LARGE          ASCII 32..126
    papp/fonts/ui_fonts_latin1.h   F_SMALL_L1, F_MED_L1             ASCII + Latin-1 + marks
    papp/fonts/ui_fonts_digits.h   F_BIG, F_HUGE                    digits, ':' and ' '

Split by content, not by app: an app that only wants UI text does not link Latin-1 or digits,
and an app that only wants a clock face does not link the ASCII faces.

    python papp-sdk/tools/make_ui_fonts.py [--group kit|latin1|digits|all] [--out-dir DIR] [--check]

--check regenerates in memory and reports which headers match the files on disk, without
writing anything. Exit code is 1 when a header differs, so CI can tell whether a checked-in
file still corresponds to the pinned rasteriser.

The glyph bytes depend on Pillow's rasteriser, so each header records the Pillow and FreeType
versions it was generated with. The committed headers were produced by Pillow 13.0.0 on
FreeType 2.14.3; install that pair before regenerating:

    pip install "pillow==13.0.0"

Regenerating with another pair shifts anti-aliased edges (Pillow 12.3.0 differs from the
committed Latin-1 header in about 1,400 lines). The scripts never fail on a mismatch: they
record what they used, and --check is what tells you whether it still matches.
"""
import argparse
import os
import sys

import PIL
from PIL import Image, ImageDraw, ImageFont, features

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
FONT_DIR = os.path.join(ROOT, "papp-sdk", "fonts")
OUT_DIR = os.path.join(ROOT, "papp-sdk", "include", "papp", "fonts")

MEDIUM = "Montserrat-Medium.ttf"
SEMIBOLD = "Montserrat-SemiBold.ttf"
SERIF = "LiberationSerif-Regular.ttf"   # metric-compatible with Times New Roman

ASCII = "".join(chr(c) for c in range(32, 127))
DIGITS = "0123456789:. "

# The typographic marks an EPUB needs have no Latin-1 slot and are parked in C1.
MARKS = {0x2018: 0x80, 0x2019: 0x81, 0x201C: 0x82, 0x201D: 0x83,
         0x2013: 0x84, 0x2014: 0x85, 0x2026: 0x86, 0x2022: 0x87}

# 224 slots, 0x20..0xFF in order: ASCII, the eight marks, then Latin-1. Slots with no glyph
# (0x7F, 0x88-0x9F, unprintable controls) stay blank but keep their index.
_CHARS = {cp: chr(cp) for cp in range(0x20, 0x7F)}
_CHARS.update({slot: chr(cp) for cp, slot in MARKS.items()})
_CHARS.update({cp: chr(cp) for cp in range(0xA0, 0x100) if chr(cp).isprintable() or cp == 0xA0})
LATIN1 = [(cp, _CHARS.get(cp)) for cp in range(0x20, 0x100)]


def toolchain():
    """The rasteriser pair the glyph bytes depend on."""
    try:
        ft = features.version("freetype2") or "unknown"
    except Exception:                                    # noqa: BLE001 - informational only
        ft = "unknown"
    return f"Pillow {PIL.__version__} on FreeType {ft}"


def render(path, size, chars, slots=False):
    """One glyph per character, or one per slot when slots=True: empty slots get zero size
    and the space advance, so a byte-keyed lookup finds a blank rather than a stray glyph."""
    font = ImageFont.truetype(path, size)
    ascent, descent = font.getmetrics()
    space_adv = int(round(font.getlength(" ")))
    glyphs, data = [], bytearray()
    for item in chars:
        key, ch = item if slots else (ord(item), item)
        if ch is None:
            glyphs.append((key, 0, 0, 0, ascent, space_adv, len(data)))
            continue
        x0, y0, x1, y1 = font.getbbox(ch, anchor="ls")
        w, h = int(max(0, x1 - x0)), int(max(0, y1 - y0))
        adv = int(round(font.getlength(ch)))
        off = len(data)
        if w and h:
            img = Image.new("L", (w, h), 0)
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255, anchor="ls")
            px = img.tobytes()
            for row in range(h):
                line = px[row * w:(row + 1) * w]
                for i in range(0, w, 2):
                    a = line[i] >> 4
                    b = line[i + 1] >> 4 if i + 1 < w else 0
                    data.append(a << 4 | b)
        glyphs.append((key, w, h, x0, y0 + ascent, adv, off))
    return ascent, descent, glyphs, data


def faces(group):
    if group == "kit":
        return [("F_SMALL", MEDIUM, 18, ASCII, False),
                ("F_MED", SEMIBOLD, 26, ASCII, False),
                ("F_LARGE", SEMIBOLD, 44, ASCII, False)]
    if group == "latin1":
        return [("F_SMALL_L1", MEDIUM, 18, LATIN1, True),
                ("F_MED_L1", SEMIBOLD, 26, LATIN1, True)]
    if group == "digits":
        return [("F_BIG", SEMIBOLD, 100, DIGITS, False),
                ("F_HUGE", SEMIBOLD, 160, DIGITS, False)]
    if group == "read":
        return [("F_READ_S", SERIF, 20, ASCII, False),
                ("F_READ",   SERIF, 26, ASCII, False),
                ("F_READ_L", SERIF, 34, ASCII, False),
                ("F_READ_S_L1", SERIF, 20, LATIN1, True),
                ("F_READ_L1",   SERIF, 26, LATIN1, True),
                ("F_READ_L_L1", SERIF, 34, LATIN1, True)]
    raise SystemExit(f"unknown group {group}")


PREAMBLE = {
    "kit": """/*
 * papp/fonts/ui_fonts.h — bitmap text for papp/ui.h.
 *
 * Derived from Montserrat (SIL Open Font License 1.1), rasterised to 4-bit alpha by
 * papp-sdk/tools/make_ui_fonts.py from the TTFs in papp-sdk/fonts. Not the Montserrat font
 * itself: a derived bitmap, so the name is used descriptively.
 * License: see NOTICE-montserrat.txt in this directory.
 *
 * Generated with {toolchain}; the glyph bytes below depend on that pair.
 *
 * Fonts: {source} (papp-sdk/fonts/).
 *
 *   F_SMALL  18 px glyphs / 23 px line   95 glyphs (ASCII 32..126)
 *   F_MED    26 / 33                     95
 *   F_LARGE  44 / 55                     95
 *
 * Opt in by including this header. The extended Latin-1 faces live in ui_fonts_latin1.h and
 * the clock's digit faces in ui_fonts_digits.h, so an app links only what it draws.
 */
#pragma once
#include "papp/fonts/font_types.h"
""",
    "latin1": """/*
 * papp/fonts/ui_fonts_latin1.h — Latin-1 text faces for papp/ui.h.
 *
 * Derived from Montserrat (SIL Open Font License 1.1), rasterised to 4-bit alpha by
 * papp-sdk/tools/make_ui_fonts.py from the TTFs in papp-sdk/fonts.
 * License: see NOTICE-montserrat.txt in this directory.
 *
 * Generated with {toolchain}; the glyph bytes below depend on that pair.
 *
 * Fonts: {source} (papp-sdk/fonts/).
 *
 * Latin-1 text faces for papp/ui.h: ASCII 32..126, Latin-1 160..255, and six typographic
 * marks parked at 0x80..0x87 (see ui_utf8_map()).
 *
 *   F_SMALL_L1  18 px glyphs / 23 px line, same metrics as ui_small
 *   F_MED_L1    26 / 33,                     same metrics as ui_med
 *
 * Opt in by including this header; apps that do not include it pay nothing.
 */
#pragma once
#include "papp/fonts/font_types.h"
#include "papp/ui.h"
""",
    "digits": """/*
 * papp/fonts/ui_fonts_digits.h — the clock's large digit faces.
 *
 * Derived from Montserrat (SIL Open Font License 1.1), rasterised to 4-bit alpha by
 * papp-sdk/tools/make_ui_fonts.py from the TTFs in papp-sdk/fonts.
 * License: see NOTICE-montserrat.txt in this directory.
 *
 * Generated with {toolchain}; the glyph bytes below depend on that pair.
 *
 * Fonts: {source} (papp-sdk/fonts/).
 *
 *   F_BIG   100 px glyphs / 123 px line   13 glyphs (0-9, ':', ' ')
 *   F_HUGE  160 / 196                     13
 *
 * Opt in by including this header; it is the only part of the font set that carries faces
 * this large, so apps that draw normal text should not link it.
 */
#pragma once
#include "papp/fonts/font_types.h"
""",
    "read": """/*
 * papp/fonts/ui_fonts_serif.h — serif faces for reading.
 *
 * Derived from Liberation Serif (SIL Open Font License 1.1; metric-compatible with Times New
 * Roman), rasterised to 4-bit alpha by papp-sdk/tools/make_ui_fonts.py from the TTF in
 * papp-sdk/fonts. License: see NOTICE-liberation.txt in this directory.
 *
 * Generated with {toolchain}; the glyph bytes below depend on that pair.
 *
 * Fonts: {source} (papp-sdk/fonts/).
 *
 *   F_READ_S  20 px glyphs / 26 px line   95 glyphs (ASCII 32..126)
 *   F_READ    26 / 33                     95
 *   F_READ_L  34 / 43                     95
 *   F_READ_S_L1, F_READ_L1, F_READ_L_L1: the same three sizes with Latin-1 and the typographic
 *   marks, at the ASCII faces' metrics.
 *
 * A book is set in a serif; chrome is not. This header is for text meant to be read.
 */
#pragma once
#include "papp/fonts/font_types.h"
""",}

TAIL = {
    "read": """
/* Pass these to ui_text_utf8() or draw them with rdr_text_run(). */
#define UI_READ_S    ((const ui_font_t *)&F_READ_S)
#define UI_READ      ((const ui_font_t *)&F_READ)
#define UI_READ_L    ((const ui_font_t *)&F_READ_L)
#define UI_READ_S_L1 ((const ui_font_t *)&F_READ_S_L1)
#define UI_READ_L1   ((const ui_font_t *)&F_READ_L1)
#define UI_READ_L_L1 ((const ui_font_t *)&F_READ_L_L1)""",
    "latin1": """
/* Ready to pass to ui_text_utf8() and ui_flow_layout(). */
#define UI_SMALL_L1 ((const ui_font_t *)&F_SMALL_L1)
#define UI_MED_L1   ((const ui_font_t *)&F_MED_L1)""",
}


FONTS_FOR = {
    "kit": (MEDIUM, SEMIBOLD),
    "latin1": (MEDIUM, SEMIBOLD),
    "digits": (SEMIBOLD,),
    "read": (SERIF,),
}


def source_line(group):
    """The exact TTFs, by hash: the pinned rasteriser is only half of what decides the bytes."""
    parts = []
    for rel in FONTS_FOR.get(group, (MEDIUM, SEMIBOLD)):
        path = os.path.join(FONT_DIR, rel)
        import hashlib
        with open(path, "rb") as f:
            parts.append(f"{rel} {hashlib.sha256(f.read()).hexdigest()[:12]}")
    return " and ".join(parts)


def build_text(group, font_dir):
    out = [PREAMBLE[group].format(toolchain=toolchain(), source=source_line(group)).rstrip("\n"), ""]
    for name, rel, size, chars, slots in faces(group):
        path = os.path.join(font_dir, rel)
        if not os.path.isfile(path):
            raise SystemExit(f"missing font {path}")
        ascent, descent, glyphs, data = render(path, size, chars, slots)
        low = name.lower()
        out.append(f"static const uint8_t {low}_px[{len(data)}] = {{")
        for i in range(0, len(data), 24):
            out.append("    " + ",".join(str(b) for b in data[i:i + 24]) + ",")
        out.append("};")
        out.append(f"static const cf_glyph_t {low}_g[{len(glyphs)}] = {{")
        for g in glyphs:
            out.append("    {%d,%d,%d,%d,%d,%d,%d}," % g)
        out.append("};")
        out.append(f"static const cf_font_t {name} = {{ {low}_g, {len(glyphs)}, {low}_px, {ascent}, {ascent + descent} }};")
        out.append("")
        real = sum(1 for g in glyphs if g[1])
        print(f"  {name}: {size}px, {len(glyphs)} slots ({real} drawn), {len(data)} bytes", flush=True)
    text = "\n".join(out).rstrip("\n") + "\n"
    return text + TAIL.get(group, "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", choices=["kit", "latin1", "digits", "read", "all"], default="all")
    ap.add_argument("--out-dir", default=OUT_DIR)
    ap.add_argument("--check", action="store_true", help="compare with the files on disk, write nothing")
    args = ap.parse_args()

    groups = ["kit", "latin1", "digits", "read"] if args.group == "all" else [args.group]
    status = 0
    for g in groups:
        name = "ui_fonts_serif.h" if g == "read" else f"ui_fonts{'_' + g if g != 'kit' else ''}.h"
        text = build_text(g, FONT_DIR)
        path = os.path.join(args.out_dir, name)
        if args.check:
            try:
                on_disk = open(path, encoding="utf-8").read()
            except FileNotFoundError:
                print(f"{name}: MISSING")
                status = 1
                continue
            same = on_disk == text
            print(f"{name}: {'matches' if same else 'DIFFERS (' + str(sum(1 for a, b in zip(on_disk.splitlines(), text.splitlines()) if a != b)) + ' lines)'}")
            status |= 0 if same else 1
        else:
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            print(f"wrote {path} ({len(text)} bytes)")
    return status


if __name__ == "__main__":
    sys.exit(main())
