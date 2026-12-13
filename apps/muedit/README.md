# μedit for P4 Launcher

μedit is a native PAPP2 text editor for the P4 Launcher, built with its display, input, file picker, and filesystem APIs and the repository-pinned LVGL.

Open text files from `/sd` with the launcher file picker, edit with touch, a USB keyboard or a controller, and save to the SD card. New documents can be saved to any path under `/sd/`; parent folders are created when saving, and Save As confirms before replacing an existing file. The editor includes a scroll-synced, zero-padded line-number gutter in a monospaced font (with blank number cells for wrapped continuation rows), Find, select all, cut/copy/paste, bounded undo/redo history, insert/overwrite mode for physical-keyboard typing, and line/column status. USB mice and keyboard touchpads move the cursor; a controller's right stick moves it and A clicks. The cursor hides after a short idle period. Files are limited to 512 KiB, and undo snapshots use at most 1 MiB.

The D-pad and left stick move focus across the toolbar and move the text caret. Down from the second toolbar row enters the editor; Up from its first line returns to the toolbar. A activates the focused control. The right stick moves the mouse cursor with a deadzone and a slow, precise range near center that accelerates toward the edge; press A to click after moving the stick. Controller shortcuts are Plus/Start to save, Minus/Select to open, Y to paste, L1 Find, L2 Undo, R2 Redo, R1 selection mode, L3 Cut, R3 Select All, and Capture to copy. B exits through a save/discard prompt if the document has unsaved changes. Press X or choose Keyboard to open the on-screen keyboard; controller focus moves onto its keys, and D-pad/left-stick navigation selects keys. The footer is temporarily hidden while the keyboard is open to keep its bottom row unobstructed. A physical keyboard also supports Ctrl+N (new), Ctrl+O (open), Ctrl+S (save), Ctrl+Shift+S (save as), Ctrl+F (find), Ctrl+A/X/C/V (select all/cut/copy/paste), and Ctrl+Z/Y (undo/redo).

Build with:

```sh
python3 apps/build_all.py muedit
```

μedit is distributed under GPL-3.0-or-later. See [LICENSE](LICENSE).
