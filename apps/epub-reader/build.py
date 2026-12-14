#!/usr/bin/env python3
"""EPUB reader.

    python apps/epub-reader/build.py     -> build/apps/reader/epub-reader.papp

The book is read from /sd/books/<name>.epub; the first one found is opened.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "papp-sdk", "tools"))
import papp_build  # noqa: E402

SDK = os.path.join(ROOT, "papp-sdk", "src")
THIRD = os.path.join(ROOT, "third_party")
SOURCES = [
    os.path.join(HERE, "main.c"),
    os.path.join(HERE, "epub.c"),        # the zip and the package document
    os.path.join(HERE, "doc.c"),
    os.path.join(HERE, "page.c"),
    os.path.join(HERE, "rdr.c"),
    os.path.join(HERE, "lib.c"),
    os.path.join(HERE, "state.c"),
    os.path.join(HERE, "gesture.c"),
    # the kit: drawing, and the picture decoders every app may need
    os.path.join(SDK, "ui", "ui.c"),
    os.path.join(SDK, "img", "img.c"),
    os.path.join(SDK, "img", "jpeg_sw.c"),
    os.path.join(SDK, "img", "png.c"),
    os.path.join(SDK, "img", "vendor", "tjpgd.c"),
    # a zip reader needs an inflate: the same one the PNG decoder uses
    os.path.join(THIRD, "miniz", "miniz.c"),
    os.path.join(THIRD, "miniz", "miniz_tinfl.c"),
    os.path.join(THIRD, "miniz", "miniz_tdef.c"),
    os.path.join(THIRD, "miniz", "miniz_zip.c"),
]
# newlib here has no utime(); the reader sets no file times, so miniz drops that path
papp_build.build("epub-reader", SOURCES, libc=True,
                 includes=[HERE, os.path.join(THIRD, "miniz")],
                 extra_cflags=["-DMINIZ_NO_TIME"])
