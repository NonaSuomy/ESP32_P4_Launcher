# ScummVM SCI PAPP2

Native PAPP2 community build for ScummVM's SCI engine. It contains no game data; users must supply their own compatible game files.

The P4 Launcher adapter and build recipe are pinned in the `source` link in `app.json`. The ScummVM engine is GPL-3.0-or-later and uses upstream commit `10a220e2ec50f066c07d9be211a0f85934acce86`.

Tested on the Elecrow ESP32-P4 AIO with Quest for Glory IV: the SCI32 game screen opened and the prior “SCI32 support not compiled in” error was gone.
