# NetSurf for the ESP32-P4 Launcher

[NetSurf](https://www.netsurf-browser.org/) 3.11, a small web browser (HTML 4 / CSS 2 with
parts of CSS 3, JavaScript on QuickJS), built from upstream source as a PAPP app, with a full-screen
player for video and sound links (MP4 / M4A / MP3 / AAC).

```
python apps/netsurf/build.py                 # -> build/apps/netsurf/netsurf.papp (+ icon.png)
python tools/papp_dev.py --port COM6 deploy build/apps/netsurf/netsurf.papp -- https://en.wikipedia.org/wiki/ESP32
```

No arguments = the start page (`about:welcome`); `-- <url>` opens that address. Settings, cookies
and the cache live in `/sd/netsurf` (made on the first run). Without a saved network the launcher's
Wi-Fi picker comes up first.

## Controls

| Input | Action |
|---|---|
| Touch | tap = click (on release), drag = scroll, long press = right click (menu); tapping the address bar or a form field brings the on-screen keyboard |
| USB mouse | pointer, buttons, wheel; side buttons = back / forward |
| USB keyboard | typing in the address bar and forms; NetSurf's keys (F5 reload, ...) |
| Pad d-pad / left stick | move the pointer; right stick scrolls |
| Pad A / B / X | click / back / reload |
| Pad Y | on-screen keyboard (again = hide) |
| Pad L1 / R1 | page up / page down |
| Pad START | address bar (whole address selected: typing replaces it) + on-screen keyboard |
| Pad SELECT | quit |

On-screen keyboard: phone style (digits row, letters, Go, Shift: a tap = one capital, a double
tap = caps lock; `?123` = symbols; `/`, `@`, `.com`, arrows; the last key hides it). A page field it
would cover scrolls into view above it. Backspace and the arrows repeat while held.

Address bar: `example.com` opens https://example.com; words, or one word without a dot, search
DuckDuckGo Lite (Bing in English is the second provider). Google's own search needs more JavaScript
than NetSurf has.

Button names are the launcher's `PAPP_BTN_*` (DevLink's `input pad` names map to them by position:
an injected `Y` arrives as `PAPP_BTN_X`).

## Video and sound

A link to an MP4 (H.264 + AAC or MP3), M4A, MP3 or AAC file, or a page's `<video>` / `<audio>`
element, plays full screen on the launcher's decoders (CODC: MP3 and AAC built in, H.264 = the
FFmpeg codec module `/sd/launcher/codecs/h264.papp`, which the Store installs). The file streams
over http(s) with range requests (a seek or an index at the end of the file = a new request; a server
without ranges sends the file again and the player skips to the place). `<video>` and `<audio>`
show their poster, or a play button of the element's size; the first `<source>` the player can take
is used (WebM, Ogg and HLS are not). Back in the browser the page is as it was.

| Input | Action |
|---|---|
| Touch | tap = show the controls; with them shown: tap = pause / play, the bar = seek there, top left = close |
| Pad | A = pause / play, B = close, left / right = 10 s back / on, L1 / R1 = 60 s, other buttons = the controls |
| Keyboard | Space / Enter = pause / play, Escape / Backspace = close, arrows = 10 s |
| Mouse | left = like A, right or back = close, wheel = 10 s |

The sound's clock leads (video waits for it, or skips to a key frame less than 2 s ahead when it falls
0.6 s behind). Video bigger than 1280x736 plays as sound only: FFmpeg's pictures don't fit in the
memory the browser leaves. A presenter thread scales and shows a picture while the decoder makes the
next one.

## JavaScript

QuickJS (quickjs-ng 0.18, ES2023) running NetSurf's DOM bindings, on by default (`enable_javascript:0`
in `/sd/netsurf/Choices` turns it off). NetSurf's bindings are written for Duktape's C API; `qjs/duk_qjs.c`
implements the part of that API they use on QuickJS (below), so the bindings and `dukky.c` build
unchanged. What works, tested on the 7" (`<script>` blocks and files, in page order):

- the language: classes, `let` / `const`, arrow functions, destructuring and spread, template strings,
  `Map` / `Set`, `Symbol`, generators, `for..of`, `?.` / `??`, `async` / `await`, Promises (their jobs
  run when a script or event handler returns), `BigInt`, named regexp groups, the ES2015+ library
  (`Array.from`, `Object.entries`, `padStart`, `replaceAll` ...);

- the DOM: `getElementById`, `createElement` / `appendChild`, `textContent`, `innerHTML`, `className`,
  attributes, `classList`; `document.write` while the page loads;
- selectors: `querySelector` / `querySelectorAll` (on the document, elements and fragments), `matches`,
  `closest`, `getElementsByClassName` / `getElementsByName`: CSS 3 selectors plus `:is` / `:where` /
  `:not` with lists and `:has` (no pseudo-elements; `:hover`, `:focus`, `:visited` ... never match);
  `tagName`, `localName`, `children`, `append` / `prepend` / `before` / `after` / `replaceWith` /
  `remove`, `insertAdjacentHTML` / `Element` / `Text`, and `document.readyState` (`loading`, then
  `interactive` for `DOMContentLoaded`, `complete`), `title`, `URL`, `forms`, `links` ... These are
  empty in NetSurf's bindings; `polyfill.js` implements them in JavaScript on the Node calls that
  work (the selector engine walks the tree: fine for a page's few queries, slow in a loop over
  thousands of elements);
- events: `onclick` and other `on...` attributes, `addEventListener` on elements; `window.onload` /
  `<body onload>`, and `load` / `DOMContentLoaded` listeners on `window` and `document` (a shim in
  `polyfill.js`: NetSurf itself fires only `window.onload`);
- `setTimeout` / `setInterval`, `console.log` (to the app log: `js: ...`, errors `js error: ...`),
  `JSON`, `navigator.userAgent`.

A change a script makes to the page after it was shown (a click handler, a timer) is drawn: NetSurf
3.11 lays a page out once, so the port rebuilds the page's boxes from the DOM 30 ms after the last
change (styles chosen again, form fields and their text kept, the focused field keeps its caret).
Pages with frames are not rebuilt.

Not there: ES modules (`<script type="module">` is skipped, so a page's `<script nomodule>`
fallback runs instead; there is no module loader), `Atomics` / `SharedArrayBuffer`, `fetch` /
`XMLHttpRequest`, canvas, events other than load and the DOM ones NetSurf sends (click; no keyboard or
mouse-move events to scripts), reading `innerHTML` / `outerHTML` (setting `innerHTML` works; `Attr`
is empty in the bindings, so a serializer can't list attributes), `getComputedStyle`, `dataset`.
Other DOM calls NetSurf leaves empty still return `undefined`, so big sites' scripts parse but often
stop at one, and the page shows what its HTML has.

The compatibility layer (`qjs/duk_qjs.h`, `duk_qjs.c`): a `duk_context` is a QuickJS context plus a value
stack of its own (Duktape's indices are relative to the current C call's frame); C functions are QuickJS
functions with the C pointer and argument count as data; `duk_error` throws to the innermost C call,
`duk_safe_call` or protected call (`setjmp`, never across QuickJS frames); Duktape's hidden `\xFF` keys
are symbols; objects made by the bindings are of one class that holds their finalizer (inherited along
the prototype chain, as in Duktape) and a copy of their private pointer (QuickJS frees an object's
properties before its finalizer runs). `duk_push_thread` = a new QuickJS context on the same runtime
(NetSurf's one per page), whose global becomes the page's `Window` object. The bindings' methods and
attributes are made configurable, as WebIDL has them (NetSurf asks for non-configurable ones), so
`polyfill.js` can replace the empty ones. Scripts get a 192 KB C stack
limit (the app's main stack is 256 KB) and NetSurf's run-time limit through QuickJS's interrupt handler.
`build.py --duktape` builds the old engine instead (Duktape 2, ES5.1; the image is 0.3 MB smaller).


## What it uses

- `src/` = upstream sources from `netsurf-all-3.11.tar.gz` (download.netsurf-browser.org): netsurf,
  libwapcaplet, libparserutils, libhubbub, libdom, libcss, libnsutils, libnsbmp, libnsgif, libnspsl,
  libutf8proc, libnsfb, libsvgtiny; trimmed to what this build compiles (no tests, docs, other
  frontends, translations or the CA bundle). NetSurf's copy of Duktape 2
  (`netsurf/content/handlers/javascript/duktape/`, MIT) is built only with `--duktape`.
- `src/quickjs/` quickjs-ng 0.18.0 (MIT, `LICENSE`; github.com/quickjs-ng/quickjs): `quickjs.c`,
  `libregexp.c`, `libunicode.c`, `dtoa.c` and their headers, unchanged; built with
  `-D__STDC_NO_ATOMICS__=1` (Atomics need pthreads and 64-bit atomics). `qjs/` = the Duktape API on it
  (see JavaScript), forced into the bindings with `-include qjs/duk_qjs.h`.
- `src/stb/stb_image.h` v2.34 (public domain, nothings/stb @ 6b5799b): PNG and JPEG instead of
  libpng / libjpeg.
- `src/expat/` libexpat 2.6.4 (MIT): the XML parser libdom needs for SVG.
- `src/freetype/` FreeType 2.13.3 (FTL, `LICENSE.TXT`; freetype.org, sha256 0550350666d4..): text,
  through NetSurf's own `font_freetype.c`. Only TrueType, sfnt, the autohinter, the smooth and mono
  renderers and the cache (`include/freetype/config/ftmodule.h`); `ftoption.h` has zlib, LZW,
  PostScript names, Mac fonts, SVG, colour layers, variations and BDF off (marked NETSURF_PAPP).
- `fonts/` DejaVu Sans, Sans Bold and Sans Mono 2.37 (`LICENSE-DejaVu.txt`, free to redistribute):
  built into the app (build.py writes `fontdata.S`, `.incbin`, 1.8 MB), so it needs nothing on the
  card. `/sd/netsurf/fonts/` adds or replaces faces by their DejaVu file names (`DejaVuSerif.ttf`,
  `DejaVuSans-Oblique.ttf`, `DejaVuSansMono-Bold.ttf` ...; missing ones fall back to Sans), and
  `fallback.ttf` there = glyphs no other face has (e.g. a CJK font). Latin, Greek, Cyrillic, Hebrew
  and Arabic are in DejaVu Sans.
- `gen/` = files NetSurf makes with host tools at build time (gperf tables, CSS property parsers,
  the internal font (unused: FreeType draws text), toolbar images, English messages, the built-in resources, the JavaScript DOM bindings
  `gen/netsurf/duktape/` (nsgenbind from the WebIDL and `.bnd` files) and the start-up scripts as C
  arrays (`*.js.inc`)): committed, so a
  normal build needs only Python and the RISC-V gcc. `sh tools/regen.sh` remakes them after
  updating `src/` (needs gcc, gperf, perl, bison and flex, e.g. MSYS2, and nsgenbind's source from the
  netsurf-all tarball: `NSGENBIND=<its nsgenbind folder>`).
- `frontend/` = the launcher side:
  - `nsfb_papp.c`: a libnsfb surface ("papp") on DISP (1024x600 etc., RGB565, the dirty rectangle is
    presented on each input poll) + touch, mouse, keyboard and pad input.
  - `fetch_papp.c`: the http/https fetcher on the NET interface (replaces cURL): two worker threads,
    each keeping its connection open for the next request to the same server; certificates are
    checked with the launcher's bundle.
  - `stbimage.c`: PNG/JPEG content handler; `fb_path.c`: path plotting (SVG), which NetSurf's
    framebuffer frontend leaves unimplemented: nonzero-winding scanline fill + outlines.
  - `posix_papp.c`: `access`, `clock_gettime`, a wall-clock `time()` (the SDK's `gettimeofday`
    counts from start-up; cache freshness and cookies need real time), `arc4random_buf` for expat.
  - `main_papp.c`: app entry (256 KB main stack: QuickJS recurses on the C stack); `compat/`:
    headers newlib lacks.
  - `media_net.c` (a download thread into a 2 MB ring, range requests, redirects, chunked),
    `media_mp4.c` (MP4 index: sample tables, edit list, avcC / esds; fragmented MP4 is refused),
    `media_play.c` (the player; draws on the browser's surface: an app has one), `media.h`.
    `fetch_papp.c` stops its workers while it plays (TLS sessions: two per app).
- Heap: `-DPAPP_HEAP_ARENA_MB=18` (SDK `runtime/libc_glue.c`): a TLSF heap in up to 18 MB of PSRAM
  (with the 5.5 MB app image that leaves ~3 MB to the launcher: menus, screenshots). It starts at
  3 MB and grows 1 MB at a time (`PAPP_HEAP_ARENA_FIRST_MB=3`, `PAPP_HEAP_ARENA_STEP_MB=1`): what
  the pages don't use is left to the H.264 decoder (~10 MB at 360p).
  A page is tens of thousands of small blocks; newlib's nano malloc (one first-fit list) made
  Wikipedia's layout quadratic (never finished), TLSF is constant time.

## Patches to upstream (all marked `#ifdef NETSURF_PAPP`)

| File | Change |
|---|---|
| `netsurf/content/fetch.c` | register the PAPP fetcher; `curl.h` only with `WITH_CURL` |
| `netsurf/content/handlers/image/image.c` | register the stb_image handler |
| `netsurf/frontends/framebuffer/fetch.c` | `resource:` files from memory (gen/netsurf/resources.c) |
| `netsurf/frontends/framebuffer/gui.c` | defaults (cookies in /sd/netsurf, toolbar 36 px, JavaScript on, 3 MB memory cache, 2 fetchers per host), messages built in, wheel scroll amounts from the surface, address bar: address or search (words / no dot), bare addresses as https, web search on; JavaScript console messages to the app log; pad actions hook; a page's form field getting the caret maps the keyboard and is scrolled above it; while it is up the page draws, pans and scrolls only above it (fbtk does not clip overlapping windows) |
| `netsurf/frontends/framebuffer/fbtk/text.c`, `fbtk/widget.h` | first tap on the address bar (or START) selects the whole address, highlighted: a typed character replaces it, backspace clears it, an arrow key keeps it; a tap brings the keyboard |
| `netsurf/desktop/searchweb.c` | built-in providers: DuckDuckGo Lite, Bing (en-US): Google's results need JavaScript |
| `netsurf/utils/utf8.c` | UTF-8 and Latin-1 (+ US-ASCII, windows-1252) converted without iconv, and an encoding iconv can't open = unknown, not "no memory": newlib's iconv opens none, so every form on a UTF-8 page failed to send (`UTF-8//TRANSLIT`; Google's search button did nothing) |
| `netsurf/frontends/framebuffer/framebuffer.c` | path plotter -> `frontend/fb_path.c`; right-to-left text (Hebrew, Arabic) drawn in visual order: a reduced bidi algorithm per plotted string (base direction = most of its letters, digits and Latin words keep their order, brackets mirror) |
| `netsurf/frontends/framebuffer/font_freetype.c` | built-in fonts (memory faces) when the card has none; a character the face lacks comes from Sans, then `fallback.ttf`; cache keeps every face and 24 sizes (was 6 faces, 4 sizes: sizes were set up again glyph after glyph); a glyph that failed made `position`/`split` loop forever |
| `netsurf/frontends/framebuffer/fbtk/osk.c` -> `fbtk/osk_papp.c` (new), `fbtk.h` | the on-screen keyboard replaced: one widget drawing a phone-style keyboard (the upstream one: 58 tiny text buttons, icon keys the built-in font can't draw, `'` typed `l`, `/` and `\` swapped); `unmap_osk()` / `osk_mapped()` / `osk_top()`; it sits above the status bar |
| `netsurf/desktop/browser_window.c` | a download that is video or sound (type, or extension for octet-stream) goes to the player instead |
| `netsurf/content/handlers/html/box_special.c` | `<video>` / `<audio>`: a link to the playable source, drawn as the poster or a play button (SVG data URL of the element's size); `<audio>` without `controls` is hidden |
| `netsurf/content/handlers/css/hints.c` | `width` / `height` attributes of `<video>` |
| `libhubbub/src/treebuilder/in_body.c` | `<source>` and `<track>` are void elements (HTML 4's tree builder doesn't know them: the rest of the page became their children) |
| `netsurf/utils/config.h` | no sockets / mmap / uname / regex etc. on newlib |
| `netsurf/utils/utils.c` | `uname` fallback says ESP32-P4 / riscv32 (user agent) |
| `netsurf/content/handlers/javascript/duktape/dukky.c` | the `load` event also runs the `load` / `DOMContentLoaded` listeners `polyfill.js` keeps; uncaught script errors (message + stack) to the app log |
| `netsurf/content/handlers/html/script.c` | `<script type="module">` skipped (no module loader; it ran as a classic script and failed on `import` / `export`) |
| `netsurf/content/handlers/javascript/duktape/polyfill.js` | shim: `addEventListener("load" / "DOMContentLoaded")` on `window` / `document` kept for `__papp_fire_load` (NetSurf calls only `window.onload`), which also moves `document.readyState` on; the DOM members the bindings leave empty (a CSS selector engine for `querySelector` & co., `tagName`, `children`, ChildNode / ParentNode methods, `document.title` ...: see JavaScript); ES5, so `--duktape` reads it too (there it shadows the stubs on `HTMLElement` / `document`: Duktape's bindings are not configurable) |
| `netsurf/content/handlers/html/html.c`, `private.h` | a DOM change after the page was laid out rebuilds its boxes (`html_schedule_rebuild`, 30 ms; not while busy, with a select menu open, or on pages with frames): old tree kept on failure, caret moved to the field's new box, objects and image maps made again, then reformat; a style sheet that comes late does the same |
| `netsurf/content/handlers/html/box_construct.c`, `.h` | `dom_to_box_sync()`: the whole box tree in one go (for the rebuild) |
| `netsurf/content/handlers/html/dom_event.c` | `DOMSubtreeModified` schedules the rebuild (not for typing in `<input>` / `<textarea>`) |
| `netsurf/content/handlers/html/box_textarea.c` | a field that already has its text area keeps it (a rebuild doesn't reset what was typed) |
| `netsurf/content/handlers/html/box_special.c` | `<select>`: options built again free the old list and menu |
| `netsurf/content/handlers/css/select.c`, `.h` | `nscss_forget_node_data()`: drop libcss's per-node data (bloom filter, style sharing) under a node, so a rebuild selects styles again |
| `libdom/src/core/element.c` | setting `class` on an element that has the attribute updates its class list (it was read only when the attribute was made: `className = ...` changed nothing) |
| `libdom/src/core/node.c` | event dispatch: the capture / bubble list starts at the target's parent (with the target in it, its listeners ran at target and again bubbling: one click = two `onclick` calls) |

## Known limits

- JavaScript: the language is modern (QuickJS), the DOM is NetSurf's partial one (with the shim's
  additions): no `fetch` / `XMLHttpRequest`, so most big sites' scripts can't load their data and
  they show what their HTML has, as without scripts.
  Google answers searches with a robot check, so the address bar searches DuckDuckGo Lite. See
  JavaScript above for what works.
- Memory: GitHub's repository pages fill the 18 MB heap (with either engine) and stop loading.
- CSS `mask-image` icons (e.g. Wikipedia's menu and search buttons) are empty boxes; some complex
  SVGs (gradients, text) fail and show NetSurf's broken-image box.
- A big page is slow: Wikipedia's ESP32 article takes about 35 s (358 KB of HTML and 200 KB of CSS
  over TLS, then style and layout on the P4).
- Right-to-left text is put in visual order per text run only: a link inside a Hebrew line still
  sits in left-to-right box order, and clicking inside such text places the caret by logical order.
  No complex shaping (Arabic letters show in their isolated forms, no ligatures).
- Video: FFmpeg's H.264 decoder manages about 11-15 pictures a second at 640x360 (two decoder cores
  gain little next to the picture copies and leave under 2 MB of PSRAM free); 25/30 fps films lag and
  skip to key frames. 1080p plays sound only.
- Downloads from far servers run at ~40 KB/s: the launcher's lwIP has the IDF default TCP window
  (5760 bytes), which a long round trip caps; enough for sound, not for big video.
- The Store entry needs `"needs": ["h264"]` so that installing NetSurf brings the H.264 module.
