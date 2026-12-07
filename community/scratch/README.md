# Scratch PAPP2

Scratch needs its runtime assets before the editor or project player can start.
Download [`scratch-data.zip`](https://github.com/NonaSuomy/esphomebrew/raw/refs/heads/main/apps/scratch/data/scratch-data.zip), extract the archive contents into `/sd/roms/scratch/`, and relaunch Scratch. The SD card should then contain `/sd/roms/scratch/romfs/gfx/translations/languages.json` and the `projects/` and `settings/` folders.

The app shows this same requirement in a dialog and exits before allocating its display buffers when the runtime assets are missing.

Based on [ScratchEverywhere](https://github.com/ScratchEverywhere/ScratchEverywhere/tree/0bcc42bc1f216be2f75cbdaf9a5cf344dbf33b00).
