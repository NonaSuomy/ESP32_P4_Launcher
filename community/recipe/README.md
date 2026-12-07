# Game Data Recipes

Recipe is a standalone native PAPP2 tool for preparing game data on P4 Launcher.
It includes recipes for the supported game and emulator apps, explains which
files are required, and handles the formats described by each recipe: ZIP,
ISO9660, CUE/BIN, DOS floppy images, and direct downloads where a recipe has a
public source. It creates the destination folders and extracts or copies only
the files named by the selected recipe.

Open **Game Data Recipes** from Tools and select a game. If the original files
are already on the SD card, copy them to the incoming folder shown by the app.
Otherwise follow the recipe's instructions to prepare the files on a computer.
Recipes that support a public download can fetch those files directly. The tool
does not run host-only conversion utilities such as `wartool`; it explains when
those steps must be done on a computer.

Game apps can open a specific recipe through the P4 Launcher PAPP2 handoff API:

```c
int result = papp_ui_open_app("tool.recipe", "recipe:redalert");
if (result == PAPP_E_NOT_FOUND)
    papp_ui_open_store("tool.recipe");
```

Replace `redalert` with the recipe's app ID. Recipe also has its own paged
selector for users who launch it directly from Tools. For compatibility with
existing callers, a full `/sd/roms/.../*.json` recipe path can still be passed
as the app argument.

When a built-in recipe is selected, it is saved to
`/sd/roms/pax/<app-id>.json`; extracted game files go to the recipe's declared
targets under `/sd/roms/`. The recipe catalog and app source are in this folder.
Build with `python3 community/recipe/build.py`; it uses the P4 Launcher's pinned
PAPP2 SDK and LVGL.
