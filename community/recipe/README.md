# Recipe Installer

Recipe is a native PAPP2 helper used by Launcher UI when preparing a game's
data. It needs that game's `install-recipe.json` as its launch argument; opening
the Community listing directly now shows a message explaining the intended
entry point instead of exiting silently.

In Launcher UI, download or copy the game's source archive to the `archive_dir`
listed in its recipe, open the game's information page, and choose **Get Game
Data**. Launcher UI opens `/sd/roms/pax/recipe.pax` with the selected game's
metadata so Recipe can identify the right files and destination paths.

The Internet Archive viewer can be used to find and download source files, but
it does not currently invoke Recipe or pass a game recipe to it. Extraction is
started from the game's information page, after the archive is in the recipe's
incoming folder.
