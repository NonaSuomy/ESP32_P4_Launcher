# Template: canvas

The whole screen is yours: no bar, no widgets, no layout — the app writes every pixel.

```
python papp-sdk/templates/canvas/build.py     -> build/apps/canvas/canvas.papp
```

![screenshot](screenshot.png)

## When to use it

Emulators, video players, drawing tools, visualisers — anything that owns the framebuffer. Kit
widgets still work on top: draw the canvas first, then call `ui_text_l()` or `ui_button()` as usual,
which is what the two caption lines in this template do.

## What it demonstrates

| Piece | Where |
|---|---|
| `ui_open()` / `ui_begin()` / `ui_end()` — lock, draw, present on vsync | `main()` |
| `ui_pixels(&stride)` — the RGB565 buffer and its stride | `main()`, `render()` |
| writing blocks instead of single pixels | `render()` |
| a per-frame animation clock and speed control | `main()` |
| kit text over a raw canvas | `main()` |

## Performance note

`render()` writes 2×2 blocks: a quarter of the stores of a per-pixel loop, on a 800×480 surface.
The arithmetic is floats per block and integers inside the palette, which keeps the frame cost
predictable. If your renderer is heavier than a palette lookup, measure with the launcher's frame
counter (`papp_dev.py status`) before optimising.

## Making it yours

1. Copy the folder into `apps/`, rename it, change `APP_ID` and `APP_NAME`.
2. Replace `render()` — it receives the buffer and the stride; nothing else needs to know.
3. Set a real version in `version.txt`, and replace `icon.png` (128×128).

## Capturing a frame

See `tool/README.md`: build with `-DTEMPLATE_SHOT`, deploy, then `papp_dev.py get /sd/shot.bin`.
