# Template: tool

One screen, tabs across the top, controls down the left, a result panel on the right.

```
python papp-sdk/templates/tool/build.py     -> build/apps/tool/tool.papp
```

![screenshot](screenshot.png)

## When to use it

An app that computes or converts something and shows the answer: a calculator, a converter, a
settings editor, a bench tool. If your app is mostly *controls plus a result*, start here. If it is
mostly *a list of things*, start from `list-detail`. If it draws every pixel itself, start from
`canvas`. For a general "here is the kit" starter, `hello-ui` already covers that.

## What it demonstrates

| Piece | Where |
|---|---|
| `ui_bar()` — title, tabs, status line, close button | `draw()` |
| `ui_slider()` + `ui_slider_value()` — a drag target turned into a value | `act()`, `draw()` |
| `ui_toggle()` — a tap target holding a bool | `draw()` |
| `ui_button()` — a labelled tap target | `draw()` |
| `ui_progress()` — a value drawn as a bar | `draw()` |
| three text sizes, positioned from the palette | `draw()` |
| pad input on the same state as touch | `main()` |

## Making it yours

1. Copy the folder into `apps/` (or keep it in the SDK if you are contributing it).
2. Change `APP_ID`, `APP_NAME` and the conversion in `draw()`.
3. Change the touch ids in `act()` if you add controls; keep them in 1..199.
4. Set a real version in `version.txt`, and replace `icon.png` (128×128).

## Capturing a frame

Build with `-DTEMPLATE_SHOT` and the first frame is written to `/sd/shot.bin`:

```
python -c "import sys;sys.path.insert(0,'papp-sdk/tools');import papp_build; \
  papp_build.build('tool',['papp-sdk/templates/tool/main.c','papp-sdk/src/ui/ui.c'], \
  libc=True,extra_cflags=['-DTEMPLATE_SHOT'],out_dir='/tmp/tool-shot')"
```

Then `papp_dev.py deploy /tmp/tool-shot/tool.papp` and `papp_dev.py get /sd/shot.bin shot.bin`.
Without the define the hook compiles to nothing.
