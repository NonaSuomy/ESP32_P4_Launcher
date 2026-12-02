# NetSurf for the ESP32-P4 Launcher

[NetSurf](https://www.netsurf-browser.org/) 3.11, a small web browser (HTML 4 / CSS 2 with
parts of CSS 3, no JavaScript), built from upstream source as a PAPP app.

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
| Touch | tap = click (on release), drag = scroll, long press = right click (menu) |
| USB mouse | pointer, buttons, wheel; side buttons = back / forward |
| USB keyboard | typing in the address bar and forms; NetSurf's keys (F5 reload, ...) |
| Pad d-pad / left stick | move the pointer; right stick scrolls |
| Pad A / B / X | click / back / reload |
| Pad Y | on-screen keyboard (again = hide) |
| Pad L1 / R1 | page up / page down |
| Pad START | address bar + on-screen keyboard (typed text that is not an address searches the web) |
| Pad SELECT | quit |

Button names are the launcher's `PAPP_BTN_*` (DevLink's `input pad` names map to them by position:
an injected `Y` arrives as `PAPP_BTN_X`).

## What it uses

- `src/` = upstream sources from `netsurf-all-3.11.tar.gz` (download.netsurf-browser.org): netsurf,
  libwapcaplet, libparserutils, libhubbub, libdom, libcss, libnsutils, libnsbmp, libnsgif, libnspsl,
  libutf8proc, libnsfb, libsvgtiny; trimmed to what this build compiles (no tests, docs, other
  frontends, translations, the CA bundle or the duktape JavaScript engine).
- `src/stb/stb_image.h` v2.34 (public domain, nothings/stb @ 6b5799b): PNG and JPEG instead of
  libpng / libjpeg.
- `src/expat/` libexpat 2.6.4 (MIT): the XML parser libdom needs for SVG.
- `gen/` = files NetSurf makes with host tools at build time (gperf tables, CSS property parsers,
  the internal font, toolbar images, English messages, the built-in resources): committed, so a
  normal build needs only Python and the RISC-V gcc. `sh tools/regen.sh` remakes them after
  updating `src/` (needs gcc, gperf and perl, e.g. MSYS2).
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
  - `main_papp.c`: app entry; `compat/`: headers newlib lacks.
- Heap: `-DPAPP_HEAP_ARENA_MB=22` (SDK `runtime/libc_glue.c`): a TLSF heap in up to 22 MB of PSRAM.
  A page is tens of thousands of small blocks; newlib's nano malloc (one first-fit list) made
  Wikipedia's layout quadratic (never finished), TLSF is constant time.

## Patches to upstream (all marked `#ifdef NETSURF_PAPP`)

| File | Change |
|---|---|
| `netsurf/content/fetch.c` | register the PAPP fetcher; `curl.h` only with `WITH_CURL` |
| `netsurf/content/handlers/image/image.c` | register the stb_image handler |
| `netsurf/frontends/framebuffer/fetch.c` | `resource:` files from memory (gen/netsurf/resources.c) |
| `netsurf/frontends/framebuffer/gui.c` | defaults (cookies in /sd/netsurf, toolbar 36 px, JS off, 3 MB memory cache, 2 fetchers per host), messages built in, wheel scroll amounts from the surface, address bar = `search_web_omni`, pad actions hook |
| `netsurf/frontends/framebuffer/framebuffer.c` | path plotter -> `frontend/fb_path.c` |
| `netsurf/frontends/framebuffer/fbtk/osk.c`, `fbtk.h` | `unmap_osk()` / `osk_mapped()`: the keyboard hides after an address is entered (a mapped but painted-over keyboard took clicks) and toggles |
| `netsurf/utils/config.h` | no sockets / mmap / uname / regex etc. on newlib |
| `netsurf/utils/utils.c` | `uname` fallback says ESP32-P4 / riscv32 (user agent) |

## Known limits

- No JavaScript: sites that build their page with scripts show little or nothing.
- CSS `mask-image` icons (e.g. Wikipedia's menu and search buttons) are empty boxes; some complex
  SVGs (gradients, text) fail and show NetSurf's broken-image box.
- A big page is slow: Wikipedia's ESP32 article takes about 35 s (358 KB of HTML and 200 KB of CSS
  over TLS, then style and layout on the P4).
- Fonts are NetSurf's built-in bitmap font (no FreeType).
