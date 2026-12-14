#!/usr/bin/env python3
"""The EPUB reader's parsing and layout, on the host, against a book made in the test itself.

    python tests/host/test_epub.py        # assert
    python tests/host/test_epub.py -v     # show the harness output

The fixture is generated here (zip, container, package document, two chapters) so the test does
not carry anyone's book and still exercises what real books do: a nav document, a cover declared in
metadata, curly quotes and entities in the text, a poem with <br/>, and a chapter that runs past
one page.
"""
import os
import re
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
APP = os.path.join(ROOT, "apps", "epub-reader")
VERBOSE = "-v" in sys.argv

SDK = os.path.join(ROOT, "papp-sdk", "src")
THIRD = os.path.join(ROOT, "third_party")
SOURCES = [
    os.path.join(ROOT, "tests/host/epub_dump.c"),
    os.path.join(APP, "epub.c"),
    os.path.join(APP, "doc.c"),
    os.path.join(APP, "page.c"),
    os.path.join(ROOT, "papp-sdk/src/ui/ui.c"),
    os.path.join(SDK, "img", "img.c"),
    os.path.join(SDK, "img", "jpeg_sw.c"),
    os.path.join(SDK, "img", "png.c"),
    os.path.join(SDK, "img", "vendor", "tjpgd.c"),
    os.path.join(ROOT, "tests/host/ui_stub.c"),
    *[os.path.join(THIRD, "miniz", f) for f in
      ("miniz.c", "miniz_tinfl.c", "miniz_tdef.c", "miniz_zip.c")],
]
INCLUDES = [APP, os.path.join(ROOT, "papp-sdk/include"),
            os.path.join(ROOT, "components/papp_abi/include"),
            os.path.join(THIRD, "miniz")]

checks = 0
failures = []


def check(name, got, want):
    global checks
    checks += 1
    if got != want:
        failures.append(f"{name}: got {got!r}, want {want!r}")


CHAPTER_1 = """<?xml version="1.0" encoding="utf-8"?>
<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Ignored Heading</title></head>
<body><div class="chapter">
<h2>Chapter One<br/>The Beginning</h2>
<p class="poem">\u201cOld longings nomadic leap,<br/>
Chafing at custom\u2019s chain;\u201d</p>
<p>Buck &amp; Co. did not read the newspapers, or he would have known that trouble was brewing,
not alone for himself, but for every tide-water dog, strong of muscle and with warm, long hair.</p>
<p>""" + ("A second paragraph that is long enough to wrap several times. " * 12) + """</p>
</div></body></html>"""

CHAPTER_2 = """<?xml version="1.0" encoding="utf-8"?>
<html xmlns="http://www.w3.org/1999/xhtml"><body>
<h2>Chapter Two</h2><p>Short.</p></body></html>"""

OPF = """<?xml version="1.0" encoding="utf-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">
 <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
  <dc:title>Fixture Book</dc:title><dc:creator>Test Author</dc:creator>
  <meta name="cover" content="cover-img"/>
 </metadata>
 <manifest>
  <item id="cover-img" href="cover.jpg" media-type="image/jpeg"/>
  <item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>
  <item id="c2" href="c2.xhtml" media-type="application/xhtml+xml"/>
  <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
 </manifest>
 <spine><itemref idref="c1"/><itemref idref="c2"/></spine>
</package>"""

CONTAINER = """<?xml version="1.0"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
 <rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>"""


def make_book(path):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        z.writestr("META-INF/container.xml", CONTAINER)
        z.writestr("OEBPS/content.opf", OPF)
        z.writestr("OEBPS/c1.xhtml", CHAPTER_1)
        z.writestr("OEBPS/c2.xhtml", CHAPTER_2)
        z.writestr("OEBPS/nav.xhtml", "<html><body><nav/></body></html>")


def main():
    tmp = tempfile.mkdtemp()
    exe = os.path.join(tmp, "epub_dump")
    cmd = ["gcc", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-o", exe, *SOURCES]
    cmd += [f"-I{i}" for i in INCLUDES] + ["-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print("BUILD FAILED\n" + r.stdout + r.stderr)
        sys.exit(1)

    book = os.path.join(tmp, "fixture.epub")
    make_book(book)
    out = subprocess.run([exe, book, "0"], capture_output=True, text=True).stdout
    if VERBOSE:
        print(out)

    rec = {}
    blocks = []
    for line in out.splitlines():
        parts = line.split("|")
        if parts[0] == "block":
            blocks.append((parts[1], parts[2] if len(parts) > 2 else ""))
        elif len(parts) >= 2:
            rec[parts[0]] = parts[1]

    check("opens", rec.get("open"), "0")
    check("title", rec.get("title"), "Fixture Book")
    check("author", rec.get("author"), "Test Author")
    check("spine count", rec.get("spine"), "2")
    check("cover from metadata", rec.get("cover"), "OEBPS/cover.jpg")
    check("nav from the manifest", rec.get("nav"), "OEBPS/nav.xhtml")

    kinds = [k for k, _ in blocks]
    check("heading is h2", kinds[0] if kinds else None, "h2")
    check("poem is a poem", "poem" in kinds, True)
    check("body paragraphs kept apart", kinds.count("body"), 2)

    head = blocks[0][1] if blocks else ""
    check("heading keeps the forced break", head, "Chapter One~The Beginning")
    poem = next((t for k, t in blocks if k == "poem"), "")
    check("curly quotes survive", "\u201c" in poem and "\u2019" in poem, True)
    body = next((t for k, t in blocks if k == "body"), "")
    check("entity decoded", "Buck & Co." in body, True)
    check("title in <head> not leaked", any("Ignored Heading" in t for _, t in blocks), False)

    check("layout produces pages", int(rec.get("pages", 0)) > 0, True)
    check("layout produces lines", int(rec.get("lines", 0)) > 0, True)
    check("no line runs past the box", rec.get("over"), "0")

    if failures:
        print(f"{len(failures)} of {checks} checks FAILED")
        for f in failures:
            print("  -", f)
        sys.exit(1)
    print(f"ok: {checks} checks passed")


if __name__ == "__main__":
    main()
