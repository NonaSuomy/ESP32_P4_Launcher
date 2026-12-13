#!/usr/bin/env python3
"""papp/ui.h on the host: geometry, wrapping, blending, hit-testing and clipping.

Renders into a private framebuffer through ui_target(), with the six papp_* calls stubbed
(tests/host/ui_stub.c). No display, no board, no simulator.

    python tests/host/test_ui.py            # assert
    python tests/host/test_ui.py -v         # show every command and answer

The widths are golden values captured from this implementation on 2026-12-10. A change in
one of them is a visual change and should be reviewed, not silently accepted.
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
VERBOSE = "-v" in sys.argv

SOURCES = [
    os.path.join(ROOT, "tests/host/ui_test_main.c"),
    os.path.join(ROOT, "tests/host/ui_stub.c"),
    os.path.join(ROOT, "papp-sdk/src/ui/ui.c"),
]
INCLUDES = [
    os.path.join(ROOT, "papp-sdk/include"),
    os.path.join(ROOT, "components/papp_abi/include"),
]

failures = []
checks = 0


def build():
    out = os.path.join(tempfile.mkdtemp(), "ui_drv")
    cmd = ["gcc", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-o", out, *SOURCES]
    cmd += [f"-I{i}" for i in INCLUDES] + ["-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print("BUILD FAILED\n" + r.stdout + r.stderr)
        sys.exit(1)
    if r.stderr.strip():
        print("build warnings:\n" + r.stderr.strip())
    return out


def run(drv, script):
    r = subprocess.run([drv], input=script, capture_output=True, text=True)
    if r.returncode:
        print("DRIVER FAILED\n" + r.stdout + r.stderr)
        sys.exit(1)
    vals = {}
    for line in r.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            vals.setdefault(k, []).append(v)
    if VERBOSE:
        print("--- script ---\n" + script.strip() + "\n--- output ---\n" + r.stdout.strip())
    return vals


def run_raw(drv, script):
    r = subprocess.run([drv], input=script, capture_output=True, text=True)
    if r.returncode:
        print("DRIVER FAILED\n" + r.stdout + r.stderr)
        sys.exit(1)
    if VERBOSE:
        print("--- script ---\n" + script.strip() + "\n--- output ---\n" + r.stdout.strip())
    return r.stdout


def pages_of(out):
    """'pg 0 p0 o0 ep0 eo73 l3' -> [(para, off, end_para, end_off, lines), ...]"""
    rows = re.findall(r"^pg (\d+) p(\d+) o(\d+) ep(\d+) eo(\d+) l(\d+)$", out, re.M)
    return [tuple(int(x) for x in r[1:]) for r in rows]


def check(name, got, want):
    global checks
    checks += 1
    if got != want:
        failures.append(f"{name}: got {got!r}, want {want!r}")


def main():
    drv = build()

    # ---- 1. line heights are what ui.h documents ----
    v = run(drv, "font small\nlineh\nfont med\nlineh\nfont large\nlineh\n")
    check("lineh small", v["lineh"][0], "23")
    check("lineh med", v["lineh"][1], "33")
    check("lineh large", v["lineh"][2], "55")

    # ---- 2. width: empty, additive, golden ----
    v = run(drv, "font small\nwidth \nwidth a\nwidth b\nwidth ab\n"
                 "font med\nwidth Hello, world\n"
                 "font large\nwidth Hello, world\n")
    check("width empty", v["width"][0], "0")
    check("width additive", int(v["width"][1]) + int(v["width"][2]), int(v["width"][3]))
    # Golden widths are the metrics of the pinned rasterisation: papp-sdk/tools/make_ui_fonts.py
    # on Pillow 13.0.0 / FreeType 2.14.3. `--check` guards the bytes, these guard the API.
    check("width med 'Hello, world'", v["width"][4], "161")
    check("width large 'Hello, world'", v["width"][5], "269")

    # ---- 2b. sparse faces resolve by key, not by ch-32 ----
    # The digit header is 13 glyphs (0-9, ':', ' '), not a dense 0x20.. run. Before the sparse
    # path existed, '1' fell outside the table and came back as slot 0, so "1111" measured
    # exactly like "0000" and drew four zeroes.
    v = run(drv, "font digits\nwidth 0000\nwidth 1111\nwidth 0\nwidth 1\n")
    check("sparse face: '1' differs from '0'", v["width"][0] != v["width"][1], True)
    check("sparse face: '1111' is 4 x '1'", int(v["width"][3]) * 4, int(v["width"][1]))
    check("sparse face: '0000' is 4 x '0'", int(v["width"][2]) * 4, int(v["width"][0]))

    # ---- 2c. UTF-8 on a sparse face: keys resolve, they do not vanish ----
    # u8_glyph() clamped every key to '?' on a table it did not recognise, and the digit face
    # has no '?', so the whole string came back as spaces: "12:34" measured 5 x space.
    v = run(drv, "u8w 4 1111\nu8w 4 0000\nu8w 4 1\nu8w 4 0\n"
                 "u8w 0 a\nu8w 0 ?\nu8w 0 \u00e9\n")
    check("u8 sparse: '1111' is 4 x '1'", int(v["u8w"][2]) * 4, int(v["u8w"][0]))
    check("u8 sparse: '0000' is 4 x '0'", int(v["u8w"][3]) * 4, int(v["u8w"][1]))
    check("u8 sparse: '1' is not '0'", int(v["u8w"][2]) != int(v["u8w"][3]), True)
    check("u8 dense: a Latin-1 letter still shows '?'", int(v["u8w"][6]), int(v["u8w"][5]))

    # ---- 3. bytes outside ASCII are drawn as blank, never crash ----
    # a trailing space is trimmed by the driver, so measure one between letters
    v = run(drv, "font med\nwidth a b\nwidth ab\nwidth \u2019\n")   # utf-8 quote mark, 3 bytes
    space_w = int(v["width"][0]) - int(v["width"][1])
    check("space has width", space_w > 0, True)
    check("non-ascii falls back to blanks", v["width"][2], str(space_w * 3))

    # ---- 4. blending ----
    v = run(drv, "mix 0 65535 0\nmix 0 65535 256\nmix 0 65535 128\nmix 65535 0 128\n")
    check("mix t=0 returns a", v["mix"][0], "0")
    check("mix t=256 returns b", v["mix"][1], "65535")
    check("mix midpoint", v["mix"][2], "31727")
    check("mix is symmetric", v["mix"][3], "31727")

    # ---- 5. fill covers exactly w*h pixels, no bleed ----
    v = run(drv, "reset\nfill 10 20 30 40 65535\ncount 65535\nrightmost 65535\nnonzero\n")
    check("fill pixel count", v["count"][0], "1200")
    check("fill right edge", v["rightmost"][0], "39")
    check("fill writes nothing else", v["nonzero"][0], "1200")

    # ---- 6. text respects x_max ----
    v = run(drv, "reset\nfont med\ntextn 10 40 60 The quick brown fox jumps\nnonzero\nrightmost_nz\n")
    check("clipped text draws something", int(v["nonzero"][0]) > 0, True)
    check("clipped text stays inside x_max", int(v["rightmost_nz"][0]) < 60, True)

    # ---- 7. hit-testing: inside, outside, and last-registered wins ----
    v = run(drv, "begin\nhit 100 100 120 40 7\ntap 110 110\ntap 300 300\n")
    check("tap inside target", v["act"][0], "7")
    check("tap outside any target", v["act"][1], "-2")

    v = run(drv, "begin\nhit 0 0 100 100 1\nhit 50 50 100 100 2\ntap 60 60\n"
                 "tap 10 10\n")
    check("overlap: last registered wins", v["act"][0], "2")
    check("overlap: earlier target still live", v["act"][1], "1")

    # ---- 8. wrapping: one line when wide, several when narrow, capped by max_lines ----
    text = "The quick brown fox jumps over the lazy dog and keeps running far away"
    v = run(drv, f"font med\nwrap 4000 5 {text}\nwrap 200 10 {text}\n"
                 f"wrap 200 3 {text}\nwrap 200 10 {text}\n")
    check("wrap wide -> 1 line", v["lines"][0], "1")
    check("wrap 200px -> 7 lines", v["lines"][1], "7")
    check("wrap honours max_lines", v["lines"][2], "3")
    check("wrap is deterministic", v["lines"][3], v["lines"][1])

    # ---- 9. clipping gates both write paths, and nests as an intersection ----
    v = run(drv, "reset\nclip 100 100 50 50\nfill 0 0 800 480 65535\ncount 65535\nrightmost 65535\n")
    check("fill is clipped to the rect", v["count"][0], "2500")
    check("clip right edge", v["rightmost"][0], "149")

    v = run(drv, "reset\nclip 0 0 100 100\nclip 50 50 100 100\nfill 0 0 800 480 65535\ncount 65535\n")
    check("nested clip is the intersection", v["count"][0], "2500")

    v = run(drv, "reset\nclip 0 0 10 10\nunclip\nfill 0 0 20 20 65535\ncount 65535\n"
                 "unclip\nunclip\nfill 100 100 10 10 65535\ncount 65535\n")
    check("pop restores the whole frame", v["count"][0], "400")
    check("extra pops are harmless", v["count"][1], "500")   # 400 + the new 10x10

    # past 8 levels a push keeps the 8th clip, and its pop must not remove the 8th level
    v = run(drv, "reset\n" + "clip 0 0 200 200\n" * 7 + "clip 0 0 100 100\nclip 0 0 10 10\n"
                 "fill 0 0 800 480 65535\ncount 65535\nunclip\nfill 0 0 800 480 1234\ncount 1234\n")
    check("9th clip keeps the 8th in force", v["count"][0], "10000")
    check("its pop leaves the 8th level", v["count"][1], "10000")

    v = run(drv, "reset\nclip 0 0 10 10\nbegin\nfill 0 0 20 20 65535\ncount 65535\n")
    check("ui_begin resets the clip", v["count"][0], "400")

    # text inside a clip stops at its edge (the toast uses exactly this)
    v = run(drv, "reset\nfont med\nclip 0 0 50 400\ntextn 10 40 A long line of text that runs past the clip\n"
                 "rightmost_nz\n")
    check("clipped text stops at the edge", int(v["rightmost_nz"][0]) < 50, True)

    # ---- 10. progress bar: the fill ends where the value says ----
    v = run(drv, "reset\nprogress 0 100 200 20 0 100 65535 0\nrightmost 65535\n"
                 "progress 0 100 200 20 50 100 65535 0\nrightmost 65535\n"
                 "progress 0 100 200 20 100 100 65535 0\nrightmost 65535\n")
    check("progress 0% has no fill", v["rightmost"][0], "-1")
    check("progress 50% ends mid-bar", v["rightmost"][1], "98")   # rounded cap
    check("progress 100% reaches the end", v["rightmost"][2], "198")

    # ---- 11. slider value mapping is pure and clamps ----
    v = run(drv, "sliderval 100 200 100 100\nsliderval 100 200 100 200\nsliderval 100 200 100 300\n"
                 "sliderval 100 200 100 0\nsliderval 100 200 100 500\n")
    check("slider left edge", v["sliderval"][0], "0")
    check("slider midpoint", v["sliderval"][1], "50")
    check("slider right edge", v["sliderval"][2], "100")
    check("slider clamps below", v["sliderval"][3], "0")
    check("slider clamps above", v["sliderval"][4], "100")

    # ---- 12. toast: time is injected, so expiry is arithmetic ----
    v = run(drv, "now 1000000\ntoast 1000 hello\ntoastdraw\nnow 1500000\ntoastdraw\n"
                 "now 2500000\ntoastdraw\n")
    check("toast visible during hold", v["drew"][0], "1")
    check("toast visible mid-hold", v["drew"][1], "1")
    check("toast gone after hold", v["drew"][2], "0")

    # ---- 13. list: index mapping, scroll clamping, and tappable rows ----
    # viewport y=100, rows 40 px: ty 110 -> row 0, ty 145 -> row 1, ty 95 -> -1
    v = run(drv, "listindex 0 100 40 10 0 110\nlistindex 0 100 40 10 0 145\n"
                 "listindex 0 100 40 10 0 95\n"
                 "listindex 0 100 40 10 20 110\nlistindex 0 100 40 10 20 130\n")
    check("list row 0", v["listindex"][0], "0")
    check("list row 1", v["listindex"][1], "1")
    check("list above the viewport", v["listindex"][2], "-1")
    check("list honours scroll", v["listindex"][3], "0")
    check("list honours scroll (2)", v["listindex"][4], "1")

    # 10 rows of 40 in a 200 px viewport: max scroll 200
    v = run(drv, "listclamp 10 40 200 -5\nlistclamp 10 40 200 0\n"
                 "listclamp 10 40 200 120\nlistclamp 10 40 200 500\nlistclamp 3 40 400 100\n")
    check("scroll clamps below zero", v["listclamp"][0], "0")
    check("scroll at zero", v["listclamp"][1], "0")
    check("scroll mid", v["listclamp"][2], "120")
    check("scroll clamps to max", v["listclamp"][3], "200")
    check("short list cannot scroll", v["listclamp"][4], "0")

    # visible rows are tappable and carry base_id + row
    v = run(drv, "begin\nlist 0 100 400 200 40 10 0 2 10\ntap 20 110\ntap 20 200\n")
    check("tap row 0 -> base_id", v["act"][0], "10")
    check("tap row 2 -> base_id + 2", v["act"][1], "12")

    # rows scrolled out of the viewport are not registered
    v = run(drv, "begin\nlist 0 100 400 80 40 10 0 0 10\ntap 20 210\n")
    check("row outside the viewport is not tappable", v["act"][0], "-2")

    # ---- 14. sprite blit: opaque, half, transparent ----
    v = run(drv, "reset\nfill 0 0 8 8 65535\nblit 0 0 4 4 0 255\npx 1 1\npx 6 6\n"
                 "reset\nfill 0 0 8 8 65535\nblit 0 0 4 4 0 128\npx 1 1\n"
                 "reset\nfill 0 0 8 8 65535\nblit 0 0 4 4 0 0\npx 1 1\n")
    check("opaque blit replaces", v["px"][0], "0")
    check("blit leaves the rest alone", v["px"][1], "65535")
    check("half-alpha blit blends", v["px"][2], "31727")
    check("zero-alpha blit is a no-op", v["px"][3], "65535")

    # ---- 15. icons draw inside their box ----
    for idx, name in enumerate(["play", "pause", "back", "volume", "battery", "wifi"]):
        v = run(drv, f"reset\nicon 100 100 40 {idx}\nnonzero\npx 400 400\n")
        n = int(v["nonzero"][0])
        check(f"icon {name} draws", 0 < n <= 40 * 40, True)
        check(f"icon {name} stays in its box", v["px"][0], "0")

    # ---- 16. pad focus: nearest in the direction asked ----
    grid = ("focusreset\nfocusadd 1 0 0 50 50\nfocusadd 2 100 0 50 50\n"
            "focusadd 3 0 100 50 50\nfocusadd 4 100 100 50 50\n")
    v = run(drv, grid + "focusmove 0 0\nfocusmove 1 0\nfocusmove 0 1\n"
                       "focusmove 1 0\nfocusmove 0 -1\nfocusmove 0 1\n")
    check("focus starts on the first item", v["focusid"][0], "1")
    check("focus right", v["focusid"][1], "2")
    check("focus down goes to the item below", v["focusid"][2], "4")
    check("focus right at the edge stays", v["focusid"][3], "4")
    check("focus up", v["focusid"][4], "2")
    check("focus down again", v["focusid"][5], "4")

    # ---- 17. theme: the palette is data ----
    v = run(drv, "theme 4660 65535\nfillbg\ncount 4660\npx 0 0\n")
    check("theme swaps the background", v["px"][0], "4660")
    check("the whole frame uses it", v["count"][0], "384000")

    # ---- 18. UTF-8 decoding, including malformed and truncated input ----
    v = run(drv, "u8next c3a9\nu8next e28094\nu8next f09f9880\nu8next 80\nu8next c3\n")
    check("decode: 2-byte (e acute)", v["cp"][0], "233")
    check("decode: 3-byte (em dash)", v["cp"][1], "8212")
    check("decode: 4-byte (emoji)", v["cp"][2], "128512")
    check("decode: stray continuation byte", v["cp"][3], "65533")
    check("decode: sequence cut at the buffer end", v["cp"][4], "65533")
    check("decode: bytes consumed", v["n"][0], "2")

    # ---- 19. codepoint to glyph key ----
    v = run(drv, "u8map 233\nu8map 8217\nu8map 8212\nu8map 1046\n")
    check("map: Latin-1 is identity", v["map"][0], "233")
    check("map: right single quote -> 0x81", v["map"][1], "129")
    check("map: em dash -> 0x85", v["map"][2], "133")
    check("map: uncovered -> '?'", v["map"][3], "63")

    # ---- 20. UTF-8 widths agree with the byte path where they overlap ----
    v = run(drv, "font med\nwidth abc\nu8w 1 abc\nu8w 2 caf\nu8w 2 \u00e9\nu8w 2 caf\u00e9\n"
                 "u8w 3 \u201c\u2026\u2014\n")
    check("utf-8 ascii width == byte width", v["u8w"][0], v["width"][0])
    check("advance is additive across scripts",
          int(v["u8w"][1]) + int(v["u8w"][2]), int(v["u8w"][3]))
    check("marks from another block have real width", int(v["u8w"][4]) > 0, True)

    # ---- 21. flow: the pages tile the text, and no line draws past the column ----
    text = ("Alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron "
            "pi rho sigma tau upsilon phi chi psi omega. A second sentence runs on to make the "
            "paragraph long enough to need more than one page at a narrow width, which is the "
            "whole point of laying this out rather than wrapping it once.")
    for w, h in ((300, 70), (200, 120), (420, 48)):
        out = run_raw(drv, f"flow {w} {h} {text}\n")
        again = run_raw(drv, f"flow {w} {h} {text}\n")
        check(f"flow {w}x{h}: deterministic", again, out)
        pgs = pages_of(out)
        check(f"flow {w}x{h}: produced pages", len(pgs) >= 1, True)
        check(f"flow {w}x{h}: starts at the beginning", (pgs[0][0], pgs[0][1]), (0, 0))
        check(f"flow {w}x{h}: no empty page", all(p[4] > 0 for p in pgs), True)
        contiguous = all((pgs[i][2], pgs[i][3]) == (pgs[i + 1][0], pgs[i + 1][1])
                         for i in range(len(pgs) - 1))
        check(f"flow {w}x{h}: pages meet end to end", contiguous, True)
        check(f"flow {w}x{h}: reaches the end of the text",
              (pgs[-1][2], pgs[-1][3]), (1, 0))

    # drawing each page keeps every pixel inside the column
    for page in range(3):
        v = run(drv, f"reset\nflowdraw 300 70 {page} {text}\nrightmost_nz\n")
        check(f"flow page {page}: nothing past x=300", int(v["rightmost_nz"][0]) <= 300, True)

    # the last page ends at paragraph n: drawing it must not touch src[n] (the driver's
    # unused entries are a tripwire that crashes on a read)
    v = run(drv, "reset\nflowdraw 300 400 0 Short|text\nnonzero\n")
    check("flow: last page draws without reading past the paragraphs", int(v["nonzero"][0]) > 0, True)

    # an empty paragraph at the top of a page adds no gap, in layout and in drawing alike
    a = run(drv, "reset\nflowdraw 300 200 0 |Hello\ntopmost_nz\n")
    b = run(drv, "reset\nflowdraw 300 200 0 Hello\ntopmost_nz\n")
    check("flow: empty first paragraph adds no gap", a["topmost_nz"][0], b["topmost_nz"][0])

    # an ASCII face draws '?' for a Latin-1 letter, not the space in slot 0
    v = run(drv, "reset\nu8draw 0 \u00e9\nnonzero\n")
    check("ascii face shows '?' for e acute", int(v["nonzero"][0]) > 0, True)

    # ---- report ----
    if failures:
        print(f"{len(failures)} of {checks} checks FAILED")
        for f in failures:
            print("  - " + f)
        return 1
    print(f"ok: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
