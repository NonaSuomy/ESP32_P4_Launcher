# Camera plan: CAM interface, H.264 + AAC recording to MP4, Camera app

Goal: apps use the board's MIPI-CSI camera: preview, frames, photos (hardware JPEG) and recordings into
MP4 files on the SD card (hardware H.264 video + the board's microphone as AAC). A Camera app in the Store
(Tools) shows it off and is the test app.

Decided (2026-11-28): MP4 (not raw .h264), with microphone audio, apps get frames + launcher-managed
recording (not an encoder of their own), and a Camera app.

## Hardware

| Board | Sensor | Bus | Clock / power | Mic |
|---|---|---|---|---|
| Guition 7" (`guition_p4_7`, `_v3`) | OV02C10, SCCB 0x36, PID 0x5602; 1288x728 RAW10 30 fps on 1 lane (1080p overflows the ISP on v1.x) | I2C port 1 (GT911, ES8311) | own oscillator, no reset / power-down line; first SCCB reads may answer 0: probe up to 10 x 50 ms | ES8311 ADC, I2S0 DIN = GPIO 48 |
| M5Stack Tab5 | SC202CS (sold as "SC2356"), 1280x720 RAW8 30 fps in M5Stack's demo | I2C port 1, SDA 31 / SCL 32 | 24 MHz XCLK on GPIO 36 (LEDC) in M5Stack's demo, not in Espressif's BSP: check; enable = PI4IOE5V6408 0x43 pin 6 high, 100 ms | ES7210 (4 mics, TDM) on I2S0 RX, DIN = GPIO 28, shares MCLK/BCLK/WS with the ES8388 |

Reference code: `C:\ESPIDFprojects\ESP32_P4_FingerprintLoginSystem\main\camera.c` (7", OV02C10 via esp_video,
the probe loop, "esp_video deinit/re-init hangs: init once"); its `components/espressif__esp_cam_sensor`
(1.2.1, vendored: the OV02C10 driver is not in the registry; also has sc202cs).

## Components

`espressif/esp_video` 1.1.0, `esp_cam_sensor` 1.2.1 (vendored, as the reference project), `esp_ipa` 1.0.1,
`esp_sccb_intf` 0.0.9, `esp_h264` 1.0.4 (what esp_video 1.1.0 pins; check 1.5.x), pinned exactly. AAC encoder:
`esp_audio_codec` 2.5.0, already in the launcher for the decoders.

Image size: the launcher is 2.89 MB (7" v3). The camera stack goes over the 3 MB that 0.38 (the bridge, see
`tools/make_release.py --bridge`) must stay under, so it ships in 0.39 or later. Boards without a camera
(4.3", Elecrow, Waveshare) leave it out (`CONFIG_LX_CAMERA` in their sdkconfig.board).

## Design

- BSP: `bsp_camera_info()` (sensor name, I2C handle, reset / power hooks, XCLK) per board, `BSP_CAP_CAMERA`;
  `bsp_audio_in_*` for the microphone (16-bit at `bsp_audio_rate()`, mono or stereo), `BSP_CAP_MIC`.
- `components/lx_camera`: esp_video initialised once at the first open, never torn down; a capture task
  (internal stack) keeps the latest frame. The ISP gives YUV420 in the PPA's / H.264 encoder's packed
  layout ("U Y Y / V Y Y"), so recording feeds the encoder without a copy and the preview is one PPA
  conversion + scale into the app's surface (as DISP v5 `blit_yuv`, without the CPU repack).
- Recording: H.264 (hardware, GOP 1 s, bitrate from the size) + AAC-LC from the microphone, into an MP4
  written by a small muxer of our own (mdat streamed, moov at the end; a recording cut short by power loss is
  lost: later a fragmented MP4 or a moov rewritten every few seconds). Writes through 64-byte-aligned buffers
  (`lx_file_fast_io` rule) on a task of its own.
- ABI: new interface `CAM ` (PAPP_IF_CAM, v1), SDK wrappers `papp_cam_*`:
  - `info` (present, sensor, native w x h, fps), `open(cfg)` (size, fps), `close`
  - `frame(timeout)` / `release`: the latest frame (YUV420 packed, or RGB565 converted on request)
  - `blit(surface, x, y, w, h, flags)`: the latest frame onto an app surface by the PPA (preview)
  - `photo(path, quality)`: JPEG of the next frame (hardware encoder)
  - `record_start(path, cfg)` (bitrate, audio on/off), `record_stop`, `record_status` (time, bytes, dropped)
  - teardown stops a recording (the file is closed properly), stops the stream, frees the buffers.
- Camera app (`apps/camera`, Store Tools): full-screen preview, Photo / Record buttons + pad / touch,
  files in `/sd/DCIM` (`IMG_0001.JPG`, `VID_0001.MP4`), the last shot as a thumbnail.
- DevLink: `cam status`, `cam shot out.jpg` for testing without touching the board.

## Phases

1. 7" (COM6, v3.2): BSP camera, lx_camera stream, CAM `info/open/close/frame/blit`, Camera app preview.
2. Photo (hardware JPEG), H.264 recording into MP4 (video only); plays on the PC.
3. Microphone: `bsp_audio_in` on the 7" (ES8311 ADC) and Tab5 (ES7210 TDM), AAC into the MP4.
4. Tab5 (COM15): SC202CS, XCLK, expander enable; 7" v1.x (COM10): ISP / encoder limits of the older chip.
5. Store entry, docs (ARCHITECTURE section, CLAUDE.md), release with the bridge.

### Status

- Phase 1 runs on the 7" v3.2 (COM6): OV02C10 1288x728 RAW10 30 fps -> ISP YUV420 -> `cam->blit` (PPA) at
  30 fps on a 1024x600 surface (PPA ~14 ms/frame), 1 frame dropped in 240; IPA auto-exposure works
  (esp_ipa, ov02c10_default.json). Free internal RAM after a run: ~135 KB. A lit room shows
  right colours (red, orange, blue), a bit washed out with a slight magenta cast: IPA tuning (AWB / CCM /
  contrast) later. Not yet checked: `frame()` from an app.
- Phase 2 works on the 7" v3.2: `photo()` = newest frame cropped to 1280x720, PPA to RGB565, hardware
  JPEG (CODC's engine), one aligned write: ~150 ms, ~135 KB at quality 90. `record_start()` = the camera
  sink encodes each frame (esp_h264 hardware, 1288x728, GOP 30, 4 Mbit/s, QP 20..38) and lx_mp4 writes
  ftyp / free / mdat from 4 KB / moov at the end through 64 KB aligned blocks and its own task (internal
  stack). Windows Media Foundation plays the files and transcodes every frame (camera app arg `rec`).
- **Recording frame rate is the open problem**: the encoder's 3-row reference buffer (93 KB at 1288 wide)
  wants contiguous internal RAM; with an app running the largest internal block is 38..64 KB (130 KB free
  in pieces; the launcher's static use is only 154 KB, the rest is runtime: Wi-Fi, Bluetooth, drivers,
  stacks). drivers/espressif__esp_h264 falls back to PSRAM, where a macroblock takes 9.9 us instead of 4.7:
  37 ms a frame alone, ~48-73 ms with the preview's PPA blit sharing DMA2D = 13-20 fps recorded (timestamps
  keep playback at the right speed). With internal RAM it would be ~18 ms = 30 fps. Ways out: an internal
  RAM audit to free ~100 KB contiguous while recording, or a smaller recording size (PPA-scaled).
- **Recording size** (CAM `papp_rec_cfg_t.w/h`, camera app arg `WxH`): 0 = the camera's 1288x728,
  encoded straight from the camera's buffer. Any other even size from about half the camera's size up to
  the full size: the sink scales the frame first (lx_comp_frame_scale_yuv: PPA SRM YUV420 -> YUV420 by
  8..16 sixteenths, even steps, centre crop). Measured on COM6 (10 s, preview on unless noted):

  | size | encode/frame | PPA scale/frame | recorded fps |
  |------|-------------:|----------------:|-------------:|
  | 1288x728 (native) | 37-40 ms | - | 14 |
  | 1280x720 (crop) | 38 ms | 29 ms | 14 |
  | 960x540 | 19 ms | ~15-30 ms | 16-17 |
  | 800x450 | 14 ms | ~15-30 ms | 17-18 |
  | 640x360 | 8.4 ms | 31 ms | 19 |
  | 640x360, no preview | 4.8 ms | 15 ms | 30 |
  | 960x540, no preview | 10.8 ms | ~10 ms | 29 |

  The PPA scale is bandwidth-bound: 15 ms on its own, ~30 ms while the preview's blit + present share
  PSRAM / DMA2D. Tried, no gain: encoding on a second task while the next frame is scaled (the scale got
  slower: 36 ms); a 15 fps preview while recording (the app then holds a camera buffer longer: more
  drops); 5 camera buffers instead of 3. So: a smaller size alone gives ~19 fps with the preview. Next ideas:
  preview from the recorder's scaled frame (one PPA pass less), or the sensor's own smaller mode.
- The writer's 1.5 MB of blocks hides ordinary SD latency; the COM6 board's known bad D1-D3 made the card
  fall back to 1-bit during one recording (a 5 s stall: frames dropped up to the next keyframe, the file
  stays valid).
- IDF 5.5.6 vs esp_video 1.1.0 needed two patches: drivers/esp_driver_cam (CSI bridge: RAW input =
  bypass, README_LAUNCHER.md) and drivers/espressif__esp_video (zeroed ISP configs: AWB subwindow,
  README_LAUNCHER.md).

- Phase 5 (Store): apps/camera/build.py, icon, id `tool.camera` v1.0.0, apps/store.json (Tools). On-screen
  buttons (ARGB8888 pictures drawn once, blitted by the PPA over the preview): shutter, record / stop, close;
  touch where a press starts, or A / Y / B. Shutter = a white frame. No CAM interface (launcher < 0.39) or no camera
  = papp_ui_message and exit. Tested on COM6: photo 160 ms, 10 s recording at full size 14 fps; the 0.38 message on the 4.3".
  The Store has no minimum launcher version: on 0.38 the app installs and shows the message.
- Settings (CAM v2, app settings panel): `control_set` / `control_get` (PAPP_CAM_CTRL_*), implemented in
  drivers/lx_camdrv/lx_camctl.c through a hook patched into esp_video's ISP pipeline (esp_video_lx_hook.h):
  the closed-source esp_ipa keeps running, the hook adjusts what it sees (stats) and what it decides (metadata).
  Findings on the OV02C10 (COM6):
  - Exposure is in microseconds (200..32900, the 30 fps frame), gain 1x..63x. Manual exposure / gain are exact.
  - EV: the AE statistics and the 16-bin histogram are scaled. They are gamma-encoded (luma ~ light^0.42): a
    linear 2^ev made the +2 target unreachable (gain ran to 63x) and -2 gave 27x less light. With
    2^(ev/2.2): +1 = 2.1x, -1 = 2.0x, -2 = 3.7x less; +2 still reaches the gain limit in a dim room (the clipped
    highlights keep the mean down), the picture is right.
  - The ISP's "contrast" is a luma gain (0 = black), so contrast = that gain 0.5..1.5x plus the brightness
    offset that keeps 128 in place.
  - The colour registers latch once per frame: a second colour write in the same frame fails
    (ESP_ERR_INVALID_STATE). One colour write every other frame (each write carries all four values).
  - Warmth = the AWB's red / blue gains x / / 2^(w/300); hold = the AWB's gains are dropped.
  - Panel: drawn by the CPU (edu_ui) straight into the frame cost 9 ms = 15 fps; into its own buffer when it
    changes + a scaled shade blend + a colour-keyed blend = 15 fps (two full-height PPA blends); one ARGB8888
    blend = 21 fps (30 without the panel).
- Phase 3 (microphone) on the 7": `bsp_audio_in_start/stop/read/gain` (bsp.h, `BSP_CAP_MIC`; weak "no microphone"
  versions in lx_svc_cam.c). board_audio.c sets the ES8311 up in DAC + ADC mode at boot (mic gain 30 dB);
  `bsp_audio_in_start` creates an I2S0 RX channel (DIN GPIO 48 on a _Y board, 11 on an I_W one) that IDF pairs
  with the running TX as its full-duplex slave, `_stop` deletes it: its DMA buffers are internal RAM (an RX
  channel kept from boot cost ~19 KB of it). The left slot is the mic. `info.mic` = the cap. Recording with `cfg.audio`: task "lx_mic" (32 KB stack in PSRAM: internal RAM is
  gone once H.264 has its buffers; 3.4 KB used) reads 1024 samples at 48 kHz, esp_aac_enc (AAC-LC mono 64 kbit/s,
  raw frames, ~3.2 ms a frame) and `lx_mp4_audio` into the same mdat (a mutex between the two producers). Audio
  frames before the first video frame are left out; an edit list puts the track's start at its time (34-42 ms).
  Tested on COM6 (v3.2, _Y): Windows Media Foundation decodes the files; a tone from the board's speaker (camera
  arg `beep`: 1 kHz at 2-3 s, 2 kHz at 4-5 s) shows up in the sound track at those times (~-18 dBFS); the room
  is ~-40 dBFS. Not tested: an I_W board (GPIO 11), the Tab5's ES7210.

## Open

- Does the H.264 hardware encoder run on v1.x chips (the docs gate only some pixel formats to rev >= 3.0)?
- Does the Tab5's SC202CS need the 24 MHz XCLK from GPIO 36?
