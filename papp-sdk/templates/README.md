# Templates

Starting points for a PAPP. Each one builds, runs, and is small enough to read end to end; pick the
one whose *structure* matches your app, copy it, and replace the data.

| Template | Structure | Start here when |
|---|---|---|
| [`hello-ui`](hello-ui/) | one screen with a bit of everything: button, list, wrapped text, progress, toast | you want to see the kit in action, or your app is a small dashboard |
| [`tool`](tool/) | tabs across the top, controls on the left, a result panel on the right | the app computes or converts something (calculator, converter, settings editor) |
| [`list-detail`](list-detail/) | scrolling list, detail pane for the selection | the app is a collection the user browses (files, library, chapter list) |
| [`canvas`](canvas/) | no chrome: the app writes every pixel, kit widgets drawn on top | the app owns the framebuffer (emulator, player, visualiser) |

## Building one

```
python papp-sdk/templates/<name>/build.py
```

The script finds the SDK relative to itself, so a copy works from `apps/` too:

```
cp -r papp-sdk/templates/list-detail apps/my-browser
python apps/my-browser/build.py
```

Then change `APP_ID`, `APP_NAME`, the data, `version.txt` and `icon.png` (128×128).

## What every app needs

- `PAPP_MANIFEST` with a unique id, a name, and `PAPP_APP_VERSION` (from `version.txt`)
- a `version.txt` holding `X.Y.Z`
- a `main()` that polls `papp_exit_requested()` and destroys its surface on the way out
- `libc=True` in the build if the app uses `snprintf`/`memcpy` and friends, which these do
- `papp-sdk/src/ui/ui.c` in the source list — the kit is compiled into the app, not loaded

## Capturing a frame for a README or a PR

Build with `-DTEMPLATE_SHOT`; the first frame goes to `/sd/shot.bin`, which `papp_dev.py get` pulls
to the PC. Without the define the hook compiles away. Details in [`tool/README.md`](tool/README.md).
