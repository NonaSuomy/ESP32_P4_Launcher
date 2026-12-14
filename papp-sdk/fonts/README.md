# Fonts

The two Montserrat faces every bitmap in `papp/fonts/` is rasterised from:

| File | Weight | Used by |
|---|---|---|
| `Montserrat-Medium.ttf` | Medium 18 px | `F_SMALL`, `F_SMALL_L1` |
| `Montserrat-SemiBold.ttf` | SemiBold 26 / 44 / 100 / 160 px | `F_MED`, `F_LARGE`, `F_MED_L1`, `F_BIG`, `F_HUGE` |

Both are the copies that ship with LVGL (`launcher/managed_components/lvgl__lvgl`), vendored here
so that regenerating the headers does not depend on a fetched directory whose contents are not in
the repo. Licence: SIL Open Font License 1.1 — see `NOTICE-montserrat.txt`.

## Regenerating

```
pip install -r papp-sdk/tools/requirements.txt     # pillow==13.0.0
python papp-sdk/tools/make_ui_fonts.py             # writes the three headers
python papp-sdk/tools/make_ui_fonts.py --check     # verifies them against the generator
```

`--check` is what CI runs. It compares the generated text with the files on disk and fails when
they differ, so a header can never drift away from the toolchain that is supposed to produce it.

The glyph bytes depend on Pillow and its bundled FreeType, and on these exact TTFs — each header
records both, by version and by the first 12 hex digits of each font's sha256. Changing the
Pillow version changes the anti-aliasing; changing a TTF changes the outlines. Either way the
diff will be large and mechanical, and it needs eyes on a board, not just a green test.
