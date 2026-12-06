# Quake II

Native PAPP2 port of Quake II with the software renderer, gamepad and keyboard input, audio, and music support. It contains the engine only; no game data is included.

Place the shareware or retail `baseq2` directory under `/sd/roms/quake2/baseq2/`. Retail data is required for the full game. Start with the shareware data if available.

Version 0.2.4 maps B to Space/jump during gameplay while keeping B as Back in menus. The Elecrow AIO test confirmed jump works. Version 0.2.3 adds game-loop, rendered-frame, and audio-task heartbeats; they showed the long “Changing map” screen is synchronous map/model precache, with audio and loading progress continuing until gameplay resumes. Version 0.2.2 added the live asset and byte-progress panel, more PSRAM game-thread stack, and renderer-allocation failure handling. The earlier blue-screen flash was not reproduced during these checks.

Source: [PAX Quake II port](https://github.com/NonaSuomy/RetroESP32-P4/tree/5c475e9df46c43463bd85c43f647d513d3b9bfa2/apps/quake2), based on [ESP32_QUAKE2](https://github.com/alexkid77/ESP32_QUAKE2) and id Software's GPL release.
