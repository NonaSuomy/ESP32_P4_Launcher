/*
 * PAPP SDK — public API for apps (preview).
 *
 * Apps include only this header. It wraps the launcher interfaces imported at
 * load time (see papp_abi.h); the plumbing lives in the SDK runtime.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "papp_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PAPP_SDK_VERSION  0x00000100u   /* 0.1.0 */

/* ── Manifest ───────────────────────────────────────────────────────────── */
/* PAPP_MANIFEST(.id = "demo.hello", .name = "Hello", .version = PAPP_APP_VERSION, .main_stack = 16384);
 * PAPP_APP_VERSION comes from the version.txt beside the app's sources ("1.2.0"),
 * which papp_build.py passes in; the launcher compares it with the online one. */
#ifndef PAPP_APP_VERSION
#define PAPP_APP_VERSION "1.0.0"
#endif
#define PAPP_MANIFEST(...)                                                       \
    __attribute__((section(".papp_manifest"), used))                             \
    const papp_manifest_t __papp_manifest = {                                    \
        .magic = PAPP_MANIFEST_MAGIC, .sdk_version = PAPP_SDK_VERSION, __VA_ARGS__ }

/* ── Placement ──────────────────────────────────────────────────────────────
 * Everything runs from PSRAM by default (through the CPU caches). Tag hot
 * functions and the data they hammer to put them in internal SRAM instead:
 *   PAPP_FAST void cpu_step(void) { ... }
 *   PAPP_FAST_DATA static uint8_t ram[2048] = { ... };
 *   PAPP_FAST_BSS  static uint16_t line[320];
 * Internal SRAM is small (the launcher caps it per app): use it for inner
 * loops, not whole programs. Calls between FAST and normal code are fine.
 * On a launcher without executable SRAM the tagged parts load into PSRAM. */
#define PAPP_FAST       __attribute__((section(".fast.text"), noinline))
#define PAPP_FAST_DATA  __attribute__((section(".fast.data")))
#define PAPP_FAST_BSS   __attribute__((section(".fast.bss")))

/* ── System ─────────────────────────────────────────────────────────────── */
void        papp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int64_t     papp_time_us(void);
void        papp_delay_ms(uint32_t ms);
bool        papp_exit_requested(void);          /* poll in your main loop */
void        papp_exit(int code) __attribute__((noreturn));
const char *papp_board_id(void);
uint32_t    papp_launcher_abi(void);
bool        papp_local_time(papp_datetime_t *out);  /* false: clock not set, or older launcher */
bool        papp_utc_time(int64_t *seconds);        /* Unix time (UTC); false: not set, or launcher < 0.27 */
/* The chip revision, major * 100 + minor (v1.3 = 103, v3.2 = 302); -1: launcher < 0.33, which can't
 * tell. SIMD code must match it: PIE (-march ..._xesppie) below 300, _xespv from 300 (other encodings
 * of the same instructions; either faults on the other generation). Unknown = use plain C. */
int         papp_chip_rev(void);
/* Bytes from the hardware random number generator (keys, nonces). False on a launcher without it (SYS v5, launcher < 0.34):
 * buf is then left as it was, and the app must not use it for anything secret. */
bool        papp_random(void *buf, size_t len);

/* ── Memory ─────────────────────────────────────────────────────────────── */
void  *papp_alloc(size_t size, uint32_t caps, size_t align);   /* PAPP_MEM_* caps */
/* PAPP_MEM_LPRAM: the P4's low-power RAM (about 30 KB, ~50x slower than SRAM), never handed out
 * for any other request; NULL on launchers before 0.33. papp_mem_free_size(PAPP_MEM_LPRAM) = free. */
void  *papp_realloc(void *ptr, size_t size);
void   papp_free(void *ptr);
size_t papp_mem_free_size(uint32_t caps);
/* Memory for generated code (a JIT): written and run at the same address, whole 64 KB
 * pages. papp_code_sync(range) after writing, before running it. NULL / PAPP_E_UNSUPPORTED
 * before launcher 0.29.1 (MEM v2): use an interpreter then. Launcher 0.29.2+ also syncs
 * code an app writes into its own PAPP_FAST_BSS (internal SRAM, faster fetch); older ones
 * return PAPP_E_ARG for it. */
void  *papp_code_alloc(size_t size);
void   papp_code_free(void *code);
int    papp_code_sync(void *code, size_t size);

/* ── Files (also reachable through stdio when linking libc) ─────────────── */
const papp_if_fs_t *papp_fs(void);   /* NULL if the launcher has no FS */
bool papp_fs_space(const char *path, uint64_t *total_bytes, uint64_t *free_bytes);

/* ── Display ────────────────────────────────────────────────────────────────
 * Draw into a surface of any size; the launcher scales it to the display
 * (cfg.scale) and rotates it for the panel. Only one surface for now.
 *   papp_surface_cfg_t cfg = { .width = 320, .height = 240,
 *       .format = PAPP_PIXFMT_RGB565, .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 2 };
 *   papp_surface_t *s = papp_disp_surface_create(&cfg);
 *   for (;;) { uint16_t *px = papp_disp_lock(s, &stride); draw(px); papp_disp_present(s); } */
#define PAPP_RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

bool            papp_disp_info(papp_disp_info_t *out);       /* false: no display */
papp_surface_t *papp_disp_surface_create(const papp_surface_cfg_t *cfg);
void            papp_disp_surface_destroy(papp_surface_t *s);
void           *papp_disp_lock(papp_surface_t *s, int *stride_px);
int             papp_disp_present(papp_surface_t *s);        /* waits for vsync */
/* Zero copy: show the app's own width x height RGB565 buffer (stride = width), no lock needed. */
int             papp_disp_present_ext(papp_surface_t *s, const void *pixels);
int             papp_disp_touch(papp_surface_t *s, papp_touch_point_t *pts, int max);
/* The PPA (the P4's picture engine) draws into the buffer from papp_disp_lock, clipped.
 * papp_disp_blit: a picture (sprite), see papp_blit_t: RGB565, ARGB8888 (alpha per pixel) or
 * A8 (alpha only, in one colour), scaled in 1/16 steps, turned in quarter turns, mirrored,
 * with a colour key and an alpha for the whole picture. papp_disp_fill: a rectangle in one
 * colour. Finish the CPU's drawing under them first. Both return PAPP_E_UNSUPPORTED before
 * launcher 0.29.1 (DISP v4): draw it yourself then. */
int             papp_disp_blit(papp_surface_t *s, const papp_blit_t *b);
int             papp_disp_fill(papp_surface_t *s, int x, int y, int w, int h, uint16_t color);
/* A decoded video frame (planar YUV 4:2:0, FFmpeg's yuv420p) turned into RGB565 and scaled by the PPA into
 * the buffer from papp_disp_lock: see papp_yuv_t. PAPP_E_UNSUPPORTED before launcher 0.37 (DISP v5).
 * For video, make the surface the frame's size and blit at scale 1: present() then scales it to the screen
 * in the background while the next frame decodes. A 640x360 frame takes ~18 ms here (most of it PSRAM). */
int             papp_disp_blit_yuv(papp_surface_t *s, const papp_yuv_t *f);

/* ── Audio ──────────────────────────────────────────────────────────────────
 * Open a stream at the rate/format your engine produces; the launcher
 * resamples and mixes it. write() blocks while the stream's ring is full, so
 * a loop of write() calls is paced by playback. Use stats().queued_frames for
 * emulator-style rate control.
 *   papp_audio_cfg_t cfg = { .rate = 22050, .channels = 1, .format = PAPP_AUDIO_S16 };
 *   papp_audio_stream_t *a = papp_audio_open(&cfg);
 *   papp_audio_write(a, samples, n, 100); */
uint32_t             papp_audio_output_rate(void);          /* 0: no audio */
papp_audio_stream_t *papp_audio_open(const papp_audio_cfg_t *cfg);
void                 papp_audio_close(papp_audio_stream_t *s);
size_t               papp_audio_write(papp_audio_stream_t *s, const void *data, size_t frames,
                                      uint32_t timeout_ms);
void                 papp_audio_pause(papp_audio_stream_t *s, bool pause);
void                 papp_audio_set_gain(papp_audio_stream_t *s, int percent);
void                 papp_audio_clear(papp_audio_stream_t *s);
void                 papp_audio_stats(papp_audio_stream_t *s, papp_audio_stats_t *out);

/* Optional mono signed-16-bit microphone capture for this app session. */
const papp_if_micr_t *papp_micr(void);
bool                  papp_mic_available(void);
/* sample_rate() is a cheap board/default rate hint (0 if unknown). `sample_rate` from open
 * is authoritative because USB may fail and the service can fall back to a board microphone. */
uint32_t              papp_mic_sample_rate(void);
papp_mic_stream_t    *papp_mic_open(int gain_db, uint32_t *sample_rate);
size_t                papp_mic_read(papp_mic_stream_t *s, int16_t *mono, size_t frames,
                                    uint32_t timeout_ms);
void                  papp_mic_close(papp_mic_stream_t *s);

/* ── Input ──────────────────────────────────────────────────────────────────
 * Poll state (papp_input_gamepad: standard layout, PAPP_BTN_*) or drain
 * events (key/button down/up, device added/removed). HOME belongs to the
 * launcher: pressing it (or holding Select+Start 1 s) asks the app to exit.
 * Buttons built into the board (e.g. the GPIO pad add-on) merge into player 1. */
bool     papp_input_gamepad(int player, papp_gamepad_t *out);   /* false: not connected */
bool     papp_input_key_down(uint16_t usage);                   /* HID usage id */
uint16_t papp_input_modifiers(void);                            /* PAPP_MOD_*   */
bool     papp_input_poll_event(papp_input_event_t *ev);         /* false: none  */
void     papp_input_flush(void);
/* Board analog inputs: 0..65535, -1 if absent or the launcher predates INPT v2.
 * PAPP_ANALOG_PADDLE is a paddle's pot. PAPP_ANALOG_ACCEL_X/Y/Z are an accelerometer,
 * on boards that have one (the M5Stack Tab5): 32768 is 0 g, 4096 to the g, the board's
 * own axes. -1 on other boards and on launchers before these were added.
 *   int z = papp_input_analog(PAPP_ANALOG_ACCEL_Z);
 *   if (z >= 0) { float g = (z - 32768) / 4096.0f; ... }                    */
int      papp_input_analog(int ch);
/* Whether a keyboard is attached now (a USB keyboard, or one the board has of its own): an app can lay out
 * on-screen keys only when there is none. False on a launcher too old to say. */
bool     papp_input_keyboard(void);
/* Every control of a pad, flight stick, throttle or wheel (launcher >= 0.38, INPT v4): its kind, up to 8 axes
 * each with its role (PAPP_AXIS_THROTTLE ...), 32 buttons by number, 2 hats. On an older launcher it is
 * made from papp_input_gamepad. papp_input_gamepad keeps working for every device: a flight stick there has
 * X/Y = left stick, twist = right stick X, throttle = right stick Y and RT, trigger = A.
 *   papp_joystick_t j;
 *   if (papp_input_joystick(0, &j)) for (int i = 0; i < j.naxes; i++)
 *       if (j.role[i] == PAPP_AXIS_THROTTLE || j.role[i] == PAPP_AXIS_SLIDER) throttle = j.axis[i];   */
bool     papp_input_joystick(int player, papp_joystick_t *out);
/* Accelerometer / gyro of pads that have them (DualShock 4, DualSense, Wii Remote); false otherwise */
bool     papp_input_motion(int player, papp_motion_t *out);
/* Vibration: strong = the heavy motor, weak = the light one, 0..65535, for ms (0 = until the next call).
 * Stops when the app ends. False if the pad has no motors or the launcher predates INPT v4.
 *   papp_input_rumble(0, 40000, 20000, 200);      // a short hit */
bool     papp_input_rumble(int player, uint16_t strong, uint16_t weak, uint32_t ms);
/* Force-feedback wheels (the joystick's flags have PAPP_JOY_FORCE; launcher >= 0.38, INPT v5). Each returns false
 * when the player's device can't, or the launcher is older. Everything goes back to the user's own settings
 * (Settings -> Map controller: rotation, strength) when the app ends; the user's strength scales what the app asks
 * for (Light = as asked, up to 2x; Off = none), so tune for Light. rumble() shakes such a wheel.
 *   papp_input_wheel_range(0, 270);           // lock to lock, 40..900 degrees; 0 = the user's setting
 *   papp_input_force(0, -12000);              // a steady push to the left (-32768..32767), 0 = none
 *   papp_input_spring(0, 30000);              // centring spring 0..65535, 0 = off, -1 = the user's        */
bool     papp_input_wheel_range(int player, uint16_t degrees);
bool     papp_input_force(int player, int16_t force);
bool     papp_input_spring(int player, int32_t strength);
/* A USB mouse, trackball, or the mouse part of a touchpad / keyboard / wireless receiver (launcher >= 0.40,
 * INPT v6; several are merged). Each call returns the movement, wheel steps and clicks since the previous call.
 * False (and *out all 0) with no mouse, or on an older launcher.
 *   papp_mouse_t m;
 *   if (papp_input_mouse(&m)) {
 *       x += m.dx; y += m.dy;                           // counts, +y = down
 *       if (m.clicks & PAPP_MOUSE_LEFT) click(x, y);    // pressed since the last call, even if already let go
 *       scroll -= m.wheel;                              // + = wheel turned away from you
 *   }                                                                                                      */
bool     papp_input_mouse(papp_mouse_t *out);

/* ── Threads ────────────────────────────────────────────────────────────────
 * NULL / false when the launcher has no THRD. cfg may be NULL (8 KB internal
 * stack, normal priority, either core). Join every thread you create. Worker
 * threads should poll papp_exit_requested() like the main loop; whatever is
 * still running when the app ends is stopped by the launcher.
 *   int worker(void *arg) { ...; return 0; }
 *   papp_thread_t *t = papp_thread_create(worker, ctx, NULL);
 *   papp_thread_join(t, PAPP_WAIT_FOREVER, &code);
 * With --libc, stdio/errno are per thread and the C library is thread-safe. */
papp_thread_t *papp_thread_create(papp_thread_fn_t fn, void *arg, const papp_thread_cfg_t *cfg);
bool           papp_thread_join(papp_thread_t *t, uint32_t timeout_ms, int *exit_code);  /* false: timeout */
void           papp_thread_exit(int code) __attribute__((noreturn));   /* main thread: = papp_exit */
papp_thread_t *papp_thread_self(void);                                 /* NULL on the main thread  */
void           papp_yield(void);

papp_mutex_t *papp_mutex_create(bool recursive);
void          papp_mutex_destroy(papp_mutex_t *m);
void          papp_mutex_lock(papp_mutex_t *m);
bool          papp_mutex_trylock(papp_mutex_t *m, uint32_t timeout_ms);
void          papp_mutex_unlock(papp_mutex_t *m);

papp_sem_t *papp_sem_create(uint32_t initial, uint32_t max);
void        papp_sem_destroy(papp_sem_t *s);
bool        papp_sem_take(papp_sem_t *s, uint32_t timeout_ms);
void        papp_sem_give(papp_sem_t *s);

papp_queue_t *papp_queue_create(uint32_t length, uint32_t item_size);   /* items are copied */
void          papp_queue_destroy(papp_queue_t *q);
bool          papp_queue_send(papp_queue_t *q, const void *item, uint32_t timeout_ms);
bool          papp_queue_recv(papp_queue_t *q, void *item, uint32_t timeout_ms);
uint32_t      papp_queue_count(papp_queue_t *q);

/* ── Launcher screens ───────────────────────────────────────────────────────
 * The content browser every emulator needs: folders, Favorites / Recent tabs,
 * search, and Run / Resume / Restart / Delete save per ROM. It takes over the
 * screen and input until the user picks (your surface returns on its next
 * present). Returns CANCEL when the user backs out or the app must exit.
 *   papp_pick_cfg_t cfg = { .title = "NES", .root = "/sd/roms/nes", .extensions = ".nes",
 *                           .save_dir = "/sd/data/nes/saves", .save_ext = ".sav" };
 *   papp_pick_result_t r;
 *   if (papp_ui_pick_file(&cfg, &r) == PAPP_PICK_RESUME) load_state(r.save_path); */
int  papp_ui_pick_file(const papp_pick_cfg_t *cfg, papp_pick_result_t *out);
void papp_ui_message(const char *title, const char *text);
/* A menu over your (dimmed) picture: returns the item index, or -1 when the
 * user backs out or the app must exit. At most 7 items.
 *   static const char *const items[] = { "Resume", "Save", "Exit" };
 *   switch (papp_ui_menu("Game menu", items, 3, 0)) { ... } */
int  papp_ui_menu(const char *title, const char *const *items, int n, int initial);
/* The launcher's volume overlay (what Y does in the emulators). Returns the
 * new level 0..100, or -1 on a launcher without it. */
int  papp_ui_volume(void);
/* The launcher's Wi-Fi picker: the user chooses a network and types its
 * password; it becomes the board's saved network. Returns 1 connected, 0
 * cancelled, < 0 no Wi-Fi or a launcher before 0.29 (PAPP_E_UNSUPPORTED).
 *   if (papp_net()->up() < 0 && papp_ui_wifi() == 1) ... connected */
int  papp_ui_wifi(void);
/* Hand over to another installed app: target = its app id ("emu.nes") or a
 * /sd/apps/.../x.papp path, arg = its argv[1] (NULL = none). On success this app
 * exits (like papp_exit) and the other one starts; it does not return. Errors
 * leave this app running: PAPP_E_NOT_FOUND (not installed: papp_ui_open_store
 * offers it), PAPP_E_ARG, PAPP_E_UNSUPPORTED (an older launcher).
 *   papp_ui_open_app("emu.nes", "/sd/roms/nes/game.nes"); */
int  papp_ui_open_app(const char *target, const char *arg);
/* Exit to the launcher's Store, on the page of app_id ("emu.gbc"), e.g. to
 * install a missing app. Does not return on success; PAPP_E_ARG,
 * PAPP_E_UNSUPPORTED (an older launcher). */
int  papp_ui_open_store(const char *app_id);

/* ── Network ────────────────────────────────────────────────────────────── */
/* Wi-Fi, sockets, TLS and HTTP(S): the NET interface (papp_abi.h has the calls). NULL on a
 * launcher before 0.29. The first call keeps Wi-Fi on for the run; what the app opens is
 * closed when it ends.
 *   const papp_if_net_t *net = papp_net();
 *   if (net && net->up(15000) == PAPP_E_OK) {
 *       int status;
 *       papp_http_req_t req = { .url = "https://example.com/data.json" };
 *       papp_http_t *h = net->http_open(&req, &status);
 *       if (h) { char buf[512]; int n; while ((n = net->http_read(h, buf, sizeof(buf))) > 0) use(buf, n);
 *                net->http_close(h); }
 *   } */
const papp_if_net_t *papp_net(void);

/* ── Bluetooth LE ───────────────────────────────────────────────────────── */
/* The BLE interface (papp_abi.h has the calls). NULL on a launcher before 0.29 and on boards
 * without BLE; available() starts the host (false: the C6 firmware has no BLE). A peripheral:
 *   static uint16_t h_val;
 *   static const papp_ble_chr_t chrs[] = { { PAPP_BLE_UUID16(0x2A19), PAPP_BLE_READ | PAPP_BLE_NOTIFY, 1, &h_val } };
 *   static const papp_ble_svc_t svc = { PAPP_BLE_UUID16(0x180F), chrs, 1 };
 *   ble->gatt_register(&svc, 1);              (first: the table goes in when the host starts)
 *   uint8_t adv[31]; int n = 0;
 *   papp_ble_ad_flags(adv, &n); papp_ble_ad_name(adv, &n, "my-app");
 *   papp_ble_adv_cfg_t a = { .adv = adv, .adv_len = n, .connectable = 1 };
 *   ble->adv_start(&a);    then wait_event() for CONNECTED / WRITE / SUBSCRIBE, notify() values */
const papp_if_ble_t *papp_ble(void);

/* The USB host interface (papp_abi.h has the calls): NULL on launchers without it; on boards
 * without a USB host port its list() answers PAPP_E_UNSUPPORTED. */
const papp_if_usbh_t *papp_usbh(void);

/* The battery and charging (papp_abi.h has the calls): NULL on launchers without it. */
const papp_if_pwr_t *papp_pwr(void);
/* The USB HID device (papp_abi.h has the calls): NULL on launchers and boards without it. */
const papp_if_hidd_t *papp_hidd(void);

/* GPIO pins, hardware timers and their interrupts (papp_abi.h has the calls and the rules for a direct
 * handler): NULL on launchers before 0.35. A deferred interrupt is taken with wait(), or with
 * papp_irq_thread(): a thread on the interrupt's core (prio PAPP_PRIO_*) that calls fn for each event
 * until the interrupt is detached or the app is asked to exit; join it after detach.
 *   const papp_if_irq_t *irq = papp_irq();
 *   irq->gpio_config(5, PAPP_GPIO_INPUT, PAPP_GPIO_PULL_UP);
 *   papp_irq_cfg_t c = { .core = 1 };  papp_irq_t *h;
 *   if (irq->gpio_attach(5, PAPP_IRQ_FALLING, &c, &h) == PAPP_E_OK)
 *       papp_irq_thread(h, on_press, NULL, PAPP_PRIO_HIGH); */
const papp_if_irq_t *papp_irq(void);
/* Codecs (papp_abi.h has the calls): the hardware JPEG engine, video and audio decoders, and (hdr.version >= 2,
 * launcher 0.40) the demuxer: MP4 / MOV / M4A, MP3, ADTS files as packets with times for the decoders.
 * NULL on launchers before 0.37.
 *   const papp_if_codc_t *c = papp_codc();
 *   papp_demux_t *dm; papp_demux_info_t in; papp_demux_packet_t pk;
 *   if (c && c->hdr.version >= 2 && c->demux_open("/sd/DCIM/VID_0001.mp4", &dm, &in) == PAPP_E_OK) {
 *       // open a decoder per track: codec = in.track[in.video].codec, extra = in.track[in.video].extra
 *       while (c->demux_read(dm, 0, &pk) == 1) { ... c->send(dec[pk.track], pk.data, pk.len, pk.pts) ... }
 *       c->demux_close(dm);
 *   }                                                                                              */
const papp_if_codc_t *papp_codc(void);
/* The camera (papp_abi.h has the calls): preview onto a surface, frames, JPEG photos, MP4 recordings.
 * NULL on launchers before 0.39; on a board without one, info() says present = 0.
 *   const papp_if_cam_t *cam = papp_cam();  papp_cam_info_t ci;
 *   if (cam && cam->info(&ci) == PAPP_E_OK && ci.present && cam->open(NULL) == PAPP_E_OK)
 *       for (;;) { cam->blit(surf, 0, 0, w, h, 0); papp_disp_present(surf); }  */
const papp_if_cam_t *papp_cam(void);
/* ESP-NOW (papp_abi.h has the calls): packets by MAC address between Espressif chips, no access point:
 * IoT nodes, remotes, games between boards. NULL on launchers before 0.39; info() says present = 0 when
 * the board's Wi-Fi chip lacks the launcher's firmware (Settings > Update). All boards on one channel.
 *   const papp_if_espn_t *en = papp_espn();  papp_espn_info_t ei;  papp_espn_rx_t rx;  uint8_t b[250];
 *   if (en && en->info(&ei) == PAPP_E_OK && ei.present && en->start(1) == PAPP_E_OK) {
 *       en->send(NULL, "hello", 5);                          // broadcast
 *       int n = en->recv(&rx, b, sizeof(b), 1000);           // n bytes from rx.mac
 *   } */
const papp_if_espn_t *papp_espn(void);
typedef void (*papp_irq_fn_t)(void *arg, const papp_irq_event_t *ev);
papp_thread_t *papp_irq_thread(papp_irq_t *h, papp_irq_fn_t fn, void *arg, uint8_t prio);

#define PAPP_BLE_UUID16(v) { 2, { (uint8_t)((v) & 0xFF), (uint8_t)((v) >> 8) } }

/* Advertising data: appends one AD structure to buf (31 bytes at most); false if it doesn't fit */
static inline bool papp_ble_ad_add(uint8_t *buf, int *len, uint8_t type, const void *data, int n)
{
    if (*len + 2 + n > 31) return false;
    buf[(*len)++] = (uint8_t)(n + 1);
    buf[(*len)++] = type;
    for (int i = 0; i < n; i++) buf[(*len)++] = ((const uint8_t *)data)[i];
    return true;
}
static inline bool papp_ble_ad_flags(uint8_t *buf, int *len)        /* general discoverable, LE only */
{
    uint8_t f = 0x06;
    return papp_ble_ad_add(buf, len, 0x01, &f, 1);
}
static inline bool papp_ble_ad_name(uint8_t *buf, int *len, const char *name)
{
    int n = 0;
    while (name[n]) n++;
    return papp_ble_ad_add(buf, len, 0x09, name, n);
}
static inline bool papp_ble_ad_uuid(uint8_t *buf, int *len, const papp_ble_uuid_t *u)  /* complete list of one */
{
    return papp_ble_ad_add(buf, len, u->len == 2 ? 0x03 : u->len == 4 ? 0x05 : 0x07, u->u, u->len);
}
/* Finds an AD structure in received data (an ADV event): its payload and length, or NULL */
static inline const uint8_t *papp_ble_ad_find(const uint8_t *data, int len, uint8_t type, int *out_len)
{
    for (int i = 0; i + 1 < len && data[i];) {
        int n = data[i];
        if (i + 1 + n > len) break;
        if (data[i + 1] == type) { *out_len = n - 1; return &data[i + 2]; }
        i += n + 1;
    }
    return 0;
}
/* "6e400001-b5a3-f393-e0a9-e50e24dcca9e" -> a 128-bit UUID (stored little endian, as on air) */
static inline bool papp_ble_uuid_parse(const char *s, papp_ble_uuid_t *out)
{
    int k = 15, half = -1;
    out->len = 16;
    for (; *s && k >= 0; s++) {
        int v = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 :
                *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
        if (v < 0) { if (*s == '-') continue; return false; }
        if (half < 0) half = v;
        else { out->u[k--] = (uint8_t)(half << 4 | v); half = -1; }
    }
    return k < 0 && !*s;
}

/* ── Raw interfaces ─────────────────────────────────────────────────────── */
extern const papp_if_sys_t *papp_if_sys(void);
extern const papp_if_mem_t *papp_if_mem(void);
extern const papp_if_disp_t *papp_if_disp(void);   /* NULL if absent */
extern const papp_if_audi_t *papp_if_audi(void);   /* NULL if absent */
extern const papp_if_inpt_t *papp_if_inpt(void);   /* NULL if absent */
extern const papp_if_thrd_t *papp_if_thrd(void);   /* NULL if absent */
extern const papp_if_ui_t   *papp_if_ui(void);     /* NULL if absent */

#ifdef __cplusplus
}
#endif
