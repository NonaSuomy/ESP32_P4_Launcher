# Template: list-detail

A scrolling list on the left, the selected item on the right.

```
python papp-sdk/templates/list-detail/build.py     -> build/apps/list-detail/list-detail.papp
```

![screenshot](screenshot.png)

## When to use it

An app built around a collection: a file browser, a settings catalogue, a library, a chapter
list — anything where the user picks from many and reads one. If the screen is mostly controls and
one computed result, start from `tool`.

## What it demonstrates

| Piece | Where |
|---|---|
| `ui_list_t` — draws only visible rows, one touch id per row | `draw()` |
| `ui_list_index()` — a finger's y turned into a row | touch path via ids |
| `ui_list_clamp_scroll()` — viewport follows the selection | `draw()` |
| `ui_text_wrap()` — long text broken on word boundaries | detail pane |
| one selection integer shared by touch and pad | `select_row()` |
| a status line that reports the last action | `ui_bar()` |

## Making it yours

1. Copy the folder into `apps/`, rename it, change `APP_ID` and `APP_NAME`.
2. Replace `k_items` with your data. Rows are fixed height by design (`ROW_H`); variable heights
   need a custom draw.
3. Keep `LIST_ID_BASE` + row inside 1..199 so the ids stay yours.
4. Set a real version in `version.txt`, and replace `icon.png` (128×128).

## Capturing a frame

See `tool/README.md`: build with `-DTEMPLATE_SHOT`, deploy, then `papp_dev.py get /sd/shot.bin`.
