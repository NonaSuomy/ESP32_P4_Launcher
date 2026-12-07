# μedit for P4 Launcher

μedit is a native PAPP2 text editor inspired by [vgmoose/vgedit](https://github.com/vgmoose/vgedit), a controller- and touch-oriented editor. It reimplements the workflow using P4 Launcher PAPP2 display, input, file picker, and filesystem APIs with the repository-pinned LVGL; it does not reuse the upstream SDL2/Chesto source because those libraries are not part of the PAPP2 runtime.

Open text files from `/sd` with the launcher file picker, edit with touch, a USB keyboard or a controller, and save to the SD card. New documents can be saved to any path under `/sd/`; parent folders are created when saving, and Save As confirms before replacing an existing file. The editor includes a scroll-synced, zero-padded line-number gutter in a monospaced font (with blank number cells for wrapped continuation rows), Find, select all, cut/copy/paste, bounded undo/redo history, insert/overwrite mode for physical-keyboard typing, and line/column status. USB mice and keyboard touchpads move the cursor; a controller's right stick moves it and A clicks. The cursor hides after a short idle period. Files are limited to 512 KiB, and undo snapshots use at most 1 MiB.

The editor toolbar shows controller button badges for its actions. The right stick moves the mouse cursor with a deadzone and a slow, precise range near center that accelerates toward the edge; press A to click after moving the stick. A physical keyboard also supports Ctrl+N (new), Ctrl+O (open), Ctrl+S (save), Ctrl+Shift+S (save as), Ctrl+F (find), Ctrl+A/X/C/V (select all/cut/copy/paste), and Ctrl+Z/Y (undo/redo).

The PAPP2 version uses LVGL and launcher services. It follows the same controller-friendly editing workflow, but does not reproduce Chesto's exact appearance, SDL platform backends, or its separate network-download UI components.

Build with:

```sh
python3 apps/build_all.py muedit
```

The P4 Launcher port and upstream application are distributed under GPL-3.0-or-later. See [LICENSE](LICENSE).
