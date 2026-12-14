# EPUB Reader

Reads an EPUB from the SD card and draws it with `papp/ui.h`. EPUB 2 and EPUB 3.

```
python apps/epub-reader/build.py        -> build/apps/epub-reader/epub-reader.papp
```

Books go in `/sd/books/`. The app opens the library, which lists every `.epub` there with its cover,
title, author, chapter count and size. The app can also be started with a path, a chapter, a page and
a text size — which is how the screenshots below were taken:

```
papp_dev.py run /sd/apps/epub-reader/epub-reader.papp /sd/books/mine.epub 2 0 1
```

![library](screenshot-library.png)
![search](screenshot-search.png)
![search with a keyboard](screenshot-search-keyboard.png)
![mouse](screenshot-mouse.png)
![library, portrait](screenshot-library-portrait.png)
![page](screenshot-chapter.png)
![portrait](screenshot-portrait.png)
![cover](screenshot-cover.png)
![styles](screenshot-styles.png)
![paper, with a plate](screenshot-paper.png)
![contents](screenshot-contents.png)

## Reading

Everything below works at the same time; the footer shows the hints for whatever is attached.

| Input | Action |
|---|---|
| tap (library) | open the row; a tap on a key types it |
| swipe sideways (reader) | page back / forward |
| swipe up / down (library) | move through the list |
| left click | the same as a tap, where the pointer is |
| wheel | page, or move through the list |
| right click | back to the library |
| left / right, up / down (keys) | page, select |
| page up / down, home / end (keys) | chapter, first / last chapter |
| enter / space | open |
| escape | back to the library |
| - / = | text size |
| r | rotate |
| f, ctrl+f | search |
| any printable key | into the search box |
| up / down (library) | select a book |
| A, or a tap on a row (library) | open it |
| left / right | page back / forward; crossing the edge moves to the next chapter |
| L1 / R1 | previous / next chapter |
| L2 / R2, or a tap on the header | text size: small, medium, large |
| L1 / R1 (library) | sort: as found, title, author |
| select (library) | search; the on-screen keyboard filters by title or author |
| Y | landscape, then portrait turned left, then portrait turned right |
| B | back to the library |
| tap left third / right third | page back / forward |
| start, X, or the x at the top right | exit |

The page is a page: a running header with the book title and the page number, a hairline under it,
the text column with equal margins, then a second hairline with the key hints below it — the hints
never sit inside the text.

Type is one hierarchy rather than three sizes picked at random: chapter title, section heading,
body, verse, small print. Leading is set per face (34 px on the small face, 46 on the medium, 66
on the large), so lines are not packed against each other. Verse keeps its own line breaks in a
narrower column. A heading that would land in the last quarter of a page starts the next one.

## What it does

| Layer | Implementation |
|---|---|
| Container | `epub.c` — miniz for the zip, a tag scanner for `container.xml` and the package document; metadata, manifest, spine, cover, nav |
| Text | `doc.c` — XHTML to typed blocks: headings, body, poem, quote, small print; entities and numeric references to UTF-8; `<br/>` kept as a forced break |
| Layout | `page.c` — a font per block kind, greedy wrap measured with `ui_utf8_w`, first-line indent for body only, poems in a narrower column |
| Text faces | the Latin-1 faces when a block contains any byte over 0x7F, so curly quotes, dashes and accents draw instead of `?` |
| Pictures | `img.c` — the hardware JPEG engine when the size is a multiple of 8 and no descale is needed; otherwise TJpgDec in software, which is what most covers need |

## Rotation

The launcher does not rotate surfaces, so the reader does it. `rdr.c` takes page coordinates and maps
them onto the 800x480 surface:

| Mode | Mapping |
|---|---|
| landscape | (u, v) |
| portrait, turned left | (799 - v, u) |
| portrait, turned right | (v, 479 - u) |

A 480x800 page maps exactly onto the 800x480 panel in both portrait cases, so the page fills the
screen and text keeps its pixel size. Layout runs at 480 px wide in portrait (408 px of text), which
gives a taller page: 26 pages for chapter I at the small setting against 31 in landscape.

`Y` cycles the three modes. Touch coordinates are mapped back through `rdr_unmap` before a tap is
interpreted, so the page-turn zones follow the page rather than the panel.

## Styles and CSS

`margin` (one value, or the four of the shorthand), `font-size` (keywords and relative units, mapped
to the three faces the kit has), `text-transform: uppercase`, `page-break-before/after: always` and
`text-align: justify` are read along with weight, style, indent and the vertical margins.


A `<style>` block is read for the declarations books use: `font-weight`, `font-style`, `text-align`,
`text-indent`, `margin-top`, `margin-bottom`. Selectors are matched by tag and class (`.cls`, `tag`,
`tag.cls`); anything else — shorthand margins, colours, sizes, `@media` — is ignored rather than
half-applied.

Inline `<b>`, `<strong>`, `<i>` and `<em>` set a style bit per character, so a paragraph that turns
italic mid-sentence draws in pieces. The kit has no bold or italic faces, so both are synthesised:
bold is a second pass one pixel to the right, italic shifts each row of the glyph by a fraction of
its height. That is how bitmap systems have always done it; the shapes are approximations of a real
italic, not a substitute for one.

## Input

Three kinds of device reach the same actions: the pad, the panel, and anything that presents as a
keyboard or a mouse. A touch is judged when it lifts — a still touch is a tap, a sideways drag turns
the page, a vertical drag moves the list — so a drag never fires a tap. `gesture.c` is that decision
on its own, and `tests/host/test_gesture.py` pins its thresholds.

The on-screen keyboard is drawn only when no physical keyboard is attached; with one, the query
line takes the keys directly. The footer's hints follow what is connected, so a touch user is not
told about shoulder buttons and a mouse user is not told to swipe.

## Type

The text is set in a serif — Liberation Serif, metric-compatible with Times New Roman — and the
chrome stays in the UI sans. The faces are generated, not drawn by hand: `papp-sdk/fonts/` holds the
TTF, `papp-sdk/tools/make_ui_fonts.py --group read` renders `papp-sdk/include/papp/fonts/ui_fonts_serif.h`
(three sizes, plus Latin-1 twins for the curly quotes and dashes prose is full of), and `--check`
fails CI when a header no longer matches the generator. The reader only includes the header.

Prose is justified unless the sheet says otherwise, with the slack shared between word gaps, 3 px at
most each; the last line of a paragraph stays ragged.

## Themes

The kit's palette is data (`ui_set_theme`), so the reader carries two sets and swaps all thirteen
entries at once: the dark set, and paper — off-white ground, near-black ink — which is what a book
looks like. `d`, L3, or a tap on the sun in the header switches; the choice is kept in the state
file. Justification is drawn with the same palette: the slack after the last word is shared between
the gaps, 3 px at most each.

## Pictures in the text

`<img>` becomes a block of its own, JPEG or PNG. Its height is read from the SOF marker before pagination, so a
page break never lands inside a picture, and the size reserved is exactly what the decoder will
produce. The picture is decoded when the page is drawn, and only the last one is kept, because a
page rarely holds more than one. `src` is resolved against the chapter's directory, including `..`.

Scene plates are usually grayscale JPEGs in an illustrated edition, and TJpgDec refuses anything
that is not three components; the vendored decoder now takes one component and replicates it to
RGB, which is what made Pride and Prejudice's 100 plates appear at all.

`png.c` decodes PNG at 8 bits per channel, colour types 0/2/3/4/6, palettes at depths 1 to 8, no
interlacing; anything else is refused rather than drawn wrongly. It is not optional: a third of
the illustrations in a Gutenberg illustrated edition are PNG.

## Position

`/sd/books/.reader.state` holds one line per book: path, chapter, page, page count, text size and
rotation. It is written on a page turn, a chapter change, a size or rotation change, and on leaving
a book. The page is stored with the page count it was measured in, so a later layout — another text
size or orientation — puts the reader at the same fraction of the chapter rather than the same
index. Values that this build does not understand are ignored, so a stale line cannot change the
geometry out from under the layout.

## Why the software decoder is not a fallback in name only

The P4's JPEG engine needs width and height to be multiples of 8, and it writes in 16-row blocks.
The cover of a typical Gutenberg book is 463x700 — 463 % 8 = 7, 700 % 8 = 4 — so the engine
returns `PAPP_E_UNSUPPORTED`. `img.c` decides from the SOF marker before any pixel work:

| Picture | Box | Path |
|---|---|---|
| 320x240 | 800x600 | hardware |
| 463x700 | 800x600 | software, 1/2 -> 232x350 |
| 317x241 | 800x600 | software |
| 464x704 | 800x600 | software (704 > 600 needs a descale) |

Thumbnails are smaller than 1/8 of most covers (a 1736x2992 cover would need 217x374 at 1/8), so
`img_downscale` decodes at 1/8 and box-filters the rest of the way down to 64x92.

TJpgDec decodes baseline JPEG to RGB565 and can descale while decoding. Measured against a
reference decoder on the 463x700 cover: mean channel error 3.1/255 at full size, 99.3% of pixels
within 8/255.

## Tests

```
python tests/host/test_epub.py        # parsing and layout, against a book the test generates
```

Sixteen checks over a fixture with a nav document, an EPUB 2 cover declaration, curly quotes,
entities, a poem with `<br/>`, and a paragraph that runs past a page. It also asserts that no
laid-out line is wider than the box.
