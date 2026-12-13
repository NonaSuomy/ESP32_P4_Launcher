# hello-ui

A working starting point for a PAPP that draws with `papp/ui.h`: title text, a button,
a selectable list, and wrapped labels. About 70 lines of app code.

```
python papp-sdk/templates/hello-ui/build.py     # -> build/apps/hello-ui/hello-ui.papp
```

Then copy it to the SD card under `apps/` (the launcher's home screen lists it), or use
`tools/papp_dev.py` to deploy it.

## Using the kit in your own app

1. `#include "papp/ui.h"` — it is on the SDK include path already.
2. Link the kit's source as well as your own:
   `papp_build.build("myapp", [my_main, os.path.join(SDK, "src", "ui", "ui.c")])`
3. In your loop: `ui_touch(s, act)` **before** drawing, then `ui_begin(s)`, draw, `ui_end(s)`.
   Touch acts on the targets the previous frame registered.
4. Register a target with `ui_hit(x, y, w, h, id, UI_TAP)` — or use `ui_button()`, which
   registers its own.
5. Screen size is a build flag: 800x480 by default, `-DUI_W=1024 -DUI_H=600` otherwise
   (pass through `extra_cflags`).

## What is in the kit

| Call | Does |
|---|---|
| `ui_open`, `ui_begin`, `ui_end` | surface, clear + reset targets, present |
| `ui_fill`, `ui_rrect`, `ui_disc`, `ui_line`, `ui_mix` | shapes and blending |
| `ui_text_l/c/r`, `ui_text_w`, `ui_text_wrap`, `ui_text_n` | text, measurement, wrapping |
| `ui_button`, `ui_toggle`, `ui_pressed_color` | ready-made controls |
| `ui_hit`, `ui_touch`, `ui_touch_reset` | touch targets |

Fonts: `ui_small` (23 px line), `ui_med` (33), `ui_large` (55). ASCII 32..126 only.
