# Media player plan: MP4 demuxer (CODC v2), Media Player app

Goal: play the user's videos and music and show their photos from the SD card, the Camera's own recordings included, with the
launcher's hardware paths (PPA YUV -> RGB, hardware JPEG) and its decoders (H.264 module, MP3/AAC built in).
A Media Player app in the Store, built in this repository like the Camera app (PR #70, a community player,
was declined for this).

Decided (2026-11-30): the demuxer is in the launcher (CODC v2), and version 1 does video, music and photos.

## What exists

| Piece | Where | State |
|---|---|---|
| H.264 decoder | codec module `/sd/launcher/codecs/h264.papp` (FFmpeg 7.1.1), CODC v1 | 640x360 Main: 36 fps on 1 core, 43-45 on 2. 1280x720 not measured |
| MP3, AAC decoders | built into the launcher, CODC v1 | 10 s of 44.1 kHz stereo in ~0.4 s |
| YUV -> RGB565 + scale | DISP v5 `blit_yuv` (PPA SRM) | 640x360 ~12 ms, 960x540 ~23 ms (repack in strips + SRM, overlapped) |
| JPEG decode | CODC v1 `jpeg_decode` (hardware) | 1280x720 ~51 ms |
| MP4 writer | `lx_mp4.c` (camera recordings) | the reader's mirror image |
| MP4 reading | `apps/codec_test/mp4_to_packets.py`, on the PC | the logic to port |
| File picker | UI `pick_file` | lists by extension, remembers the folder |
| Audio out | AUDI streams, Bluetooth speaker tap | any rate, resampled |

The missing piece is reading containers on the board (ROADMAP "MP4 demuxer for apps").

## Design

- **Demuxer in the launcher, CODC v2** (appended, like the decoders): `demux_open(path)` -> tracks (video:
  codec, width, height, fps, avcC; audio: codec, rate, channels, AudioSpecificConfig; duration),
  `demux_read(d, &packet)` (next packet of any track in file order, with track, pts in us, keyframe; the data
  valid until the next call), `demux_seek(d, us)` (to the keyframe at or before), `demux_close`. Closed at
  teardown like the decoders. Files read with the fast aligned SD path (`lx_file_fast_io`).
  - MP4 / MOV / M4A (ISO BMFF): moov's stbl (stsd, stts, ctts, stss, stsc, stsz, stco/co64); a moov after the
    mdat (most phone and PC files) is found by skipping the mdat. Fragmented MP4 (moof) is later.
  - MP3 and raw AAC (ADTS) files: one audio track, packets cut by the decoder (it finds frames itself); ID3v2
    skipped; duration and seek from the bitrate (Xing/VBRI header when there is one).
  - Why in the launcher: every app gets it (games' cut-scenes, an education video app), it uses the same SD
    path as the writer, and a later format (MKV, AVI/MJPEG) needs no app change. Cost: a launcher release
    (0.40) and maybe 15-20 KB of image.
- **Media Player app** (`apps/player`, id `tool.player`, Store Tools, `"needs": ["h264"]`):
  - Opens with the file picker on `/sd` (last folder remembered): .mp4 .mov .m4v .m4a .mp3 .aac.
  - Threads: reader (demux -> per-track packet queues), video (H.264 on 2 cores -> frame queue of 3), audio
    (decode -> AUDI stream). The audio clock is the master: a frame is shown when its pts is due, dropped when
    late (a late keyframe-to-keyframe stretch is skipped whole), held when early. No audio track: the system
    clock.
  - Picture: the surface is the video's size, `blit_yuv` at scale 1, present() scales to the screen (fit,
    letterbox); a touch / SELECT toggles fill.
  - Controls: touch overlay (play/pause, seek bar, -10 s / +10 s, volume, close) shown on a tap, hidden after
    3 s; pad A = play/pause, LEFT/RIGHT = -10/+10 s, L1/R1 = -60/+60 s, UP/DOWN = volume, B = back to the list;
    keyboard space / arrows; the new mouse (INPT v6) for the seek bar.
  - Music: cover art (MP4 covr / ID3 APIC as JPEG, hardware decode), title, time, the same controls; the list
    plays on to the next file.
  - Resume: position per file in `/sd/config/player.txt` (last 20 files).
  - Photos (.jpg .jpeg .bmp .png): hardware JPEG decode (sizes not a multiple of 8, PNG and BMP in software),
    fit to the screen, pinch / L1-R1 zoom and drag / stick pan, LEFT/RIGHT = previous/next in the folder,
    slideshow (A); EXIF orientation; pictures bigger than the decoder's limit are decoded at 1/2, 1/4 or 1/8
    (JPEG's own scaling) to fit memory. The Camera's `/sd/DCIM` opens first.
- **Limits to state in the app**: H.264 8-bit 4:2:0 only (FFmpeg's decoder); HEVC / VP9 / AV1 files say "not
  supported". Above what the board decodes in real time (to be measured, phase 0) frames are dropped, and the
  app says so once.

## Phases

0. **Measure** (S): 1280x720 decode on 1 and 2 cores for the Camera's own recordings (hardware encoder,
   Baseline) and a phone video (Main/High), on the 7" v1.x and v3.2; decides the size advice and whether the
   Camera's 720p videos play smoothly.
   - 2026-11-30, 7" v3.2, Camera recording VID_0033.mp4 (960x540 Baseline, 13.4 fps, ~2 Mbit/s, 18.5 KB a
     frame): **6.6 fps on 1 core, 8.7 fps on 2**: the Camera's own videos don't play in real time. The
     640x360 Main test clip (5.4 KB a frame) does 36 / 45 fps; 2.25x the pixels would predict ~16 fps, so the
     high bitrate (CAVLC at ~3x the bytes per pixel) costs the rest. To look at: profile FFmpeg's CAVLC path
     on RV32, a lower Camera bitrate, and frame skipping between keyframes as the fallback.
1. **Demuxer** (M): CODC v2 MP4 + MP3/ADTS in `lx_svc_codec.c` / a new `lx_demux.c`; SDK `papp_demux_*`; a
   host test against `mp4_to_packets.py`'s output, and codec_test reading its media through it.
   - 2026-11-30, 7" v3.2: codec_test 0.3.0 passes all 42 tests. Every packet of test.mp4 (video and audio, moov at
     the end) and of the Camera's VID_0033.mp4 has the same bytes, keyframe flags and pts as `mp4_to_packets.py`'s
     output. The m4a, mp3 and adts tones decode whole through the demuxer, and their reported length is right to
     within 52 ms (ADTS is estimated). Seeking lands on the right keyframe in MP4 and within 11 ms of 5 s in audio
     files. Errors work: a missing file, a non-media file, and the 5th open (refused). A demuxer left open was
     closed at teardown.
   - Whole path, one demuxer feeding the H.264 (2 cores) and AAC decoders as a player would: test.mp4 gives all
     250 frames and the 10.01 s of audio, at 35 fps against the file's 25. The Camera clip gives all 108 frames at
     8.7 fps against the file's 13.4, the same as in phase 0. Seek + flush starts on the keyframe the seek landed on.
   - Read speed: 3.1 MB/s for one video track. Audio alone from an interleaved MP4 reads at 0.5 MB/s because it
     seeks for every packet. That is still about 30x what 128 kbit/s needs.
2. **Player core** (M): threads, A/V sync, seek, pause, end of file; the Camera's videos and a phone MP4.
   - 2026-11-30, `apps/player` 0.1.0 (`tool.player`, not in the Store yet). How it works:
     - Threads: a reader thread fills a video and an audio packet queue. An audio thread decodes into an AUDI
       stream. A video thread runs the H.264 decoder (2 cores, low priority) and draws each frame into the
       surface's back buffer as soon as it is decoded. The main thread presents it when it is due, and
       handles input (50 times a second).
     - Clock: the system time, pulled to the audio's heard position (written minus queued). It waits for the
       first frame at the start and after a seek.
     - Late frames (over 50 ms): decoded but not drawn (at least one is drawn every 250 ms). A second behind,
       it skips to the next keyframe. After the first frame the clock waits 150 ms more, so the decoder starts
       ahead.
     - Surface: the video's own size while a video plays (blit_yuv at scale 1, and the compositor scales it).
       The UI's 1024x600 surface is used for music. The control bars are drawn at 1024 px into buffers of
       their own when they change, and the PPA scales them onto each frame. Touch is mapped back to the bars.
     - Controls: touch, pad (A pause, LEFT / RIGHT 10 s, L1 / R1 60 s, UP / DOWN volume, Y the launcher's
       volume, B back), and USB keyboard (space / Enter, arrows, Esc).
     - Test args: `<file> [secs] [seek=S] [pause=S]`, which log the numbers.
   - Measured on the 7" v3.2:
     - test.mp4 (640x360, 25 fps): A/V within 10 ms. All 250 frames decode; ~194 are shown (~140 in the
       first 5 s, which are harder to decode, ~90% after).
     - Drawing: blit_yuv 12-14 ms a frame (was 22 ms). The launcher repacks the planes in 16 KB strips in
       internal RAM, and the SRM converts one strip while the CPU packs the next. present ~1 ms (async).
     - What did not work: the decoder's send() blocks ~19 ms. On the main thread it made due frames late:
       moved to its own thread. Handing frames over in a single slot stalled the decoder until each frame's
       time. Copying frames into a ring costs ~13 ms each (PSRAM to PSRAM, ~26 MB/s while the decoder runs).
       Hence draw at once, present later.
     - The rest is CPU: the decoder alone does ~35 fps on both cores, and drawing takes ~1/3 of one core.
       More frames need phase 0's decode work.
     - Camera's VID_0033.mp4 (960x540): ~3 fps shown, skipping keyframe to keyframe (decode is too slow,
       phase 0).
3. **UI** (M): picker, overlay, music screen, resume, next file; touch, pad, keyboard, mouse.
3b. **Photos** (S-M): viewer, zoom/pan, slideshow, EXIF orientation.
4. **Release** (S): launcher 0.40 with CODC v2 (+ INPT v6 mouse), Store entry, docs.

## Open

- Video rotation (phone portrait videos: tkhd rotation 90/270) is read but not applied: blit_yuv has no
  rotation. A turned surface or a PPA rotate pass would be needed.

- Hardware JPEG decode of big phone photos (4000x3000 = 24 MB in RGB565): does the engine scale on decode?
  If not, decode in strips or in software at a reduced size.
