# Performous

Native PAPP2 rhythm and karaoke game for ESP32-P4. It provides a five-lane fretboard, gamepad and touch controls, threaded OGG backing audio, and UltraStar karaoke with full phrases and an active-syllable highlight. Lyrics honor UltraStar quarter-beat timing, relative timestamps and phrase breaks, preserve word spacing, and follow audio frames consumed by the P4 mixer. Live vocal pitch scoring, desktop 3D rendering, and drum gameplay are not included.

Add songs under `/sd/roms/performous/<song-folder>/`. Each UltraStar chart should include its `.txt` file and the referenced audio file (usually OGG). No commercial songs are included.

For test songs, use the openly licensed [UltraStar-Deluxe songs collection](https://github.com/UltraStar-Deluxe/songs/tree/master/Creative%20Commons). Two examples are [Code Monkey](https://github.com/UltraStar-Deluxe/songs/tree/master/Creative%20Commons/Jonathan%20Coulton%20-%20Code%20Monkey) and [The Future Soon](https://github.com/UltraStar-Deluxe/songs/tree/master/Creative%20Commons/Jonathan%20Coulton%20-%20The%20Future%20Soon). Copy each song folder to `/sd/roms/performous/`; check its `license.txt` for the song’s specific terms.

Source: [PAX Performous port](https://github.com/NonaSuomy/RetroESP32-P4/tree/d0a449f9e2252881ab1ac297d05353f5bc58c046); based on [Performous](https://github.com/performous/performous) 1.3.1.
