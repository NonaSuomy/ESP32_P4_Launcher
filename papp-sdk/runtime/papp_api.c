/*
 * Import table + thin C API over the launcher interfaces.
 * The loader fills .iface in each import before _papp_start runs.
 */
#include "papp/papp.h"

__attribute__((section(".papp_imports"), used))
papp_import_t __papp_imports[] = {
    { PAPP_IF_SYS, 1, PAPP_IMPORT_REQUIRED, 0 },     /* v2 papp_local_time, v3 papp_utc_time, v4 papp_chip_rev */
    { PAPP_IF_MEM, 1, PAPP_IMPORT_REQUIRED, 0 },          /* v2 code memory checked at call */
    { PAPP_IF_FS,  1,  PAPP_IMPORT_OPTIONAL, 0 },             /* v2 directories, v3 space checked at call */
    { PAPP_IF_DISP, 3, PAPP_IMPORT_OPTIONAL, 0 },             /* v3 present_ext; v4 blit checked at call */
    { PAPP_IF_AUDI, PAPP_IF_AUDI_VER, PAPP_IMPORT_OPTIONAL, 0 },
    { PAPP_IF_INPT, 1, PAPP_IMPORT_OPTIONAL, 0 },          /* v2 functions checked at call */
    { PAPP_IF_THRD, PAPP_IF_THRD_VER, PAPP_IMPORT_OPTIONAL, 0 },
    { PAPP_IF_UI, 1, PAPP_IMPORT_OPTIONAL, 0 },              /* v2 functions checked at call */
    { PAPP_IF_NET, 1, PAPP_IMPORT_OPTIONAL, 0 },             /* launcher 0.29+ */
    { PAPP_IF_BLE, 1, PAPP_IMPORT_OPTIONAL, 0 },             /* launcher 0.29+, boards with BLE */
    { PAPP_IF_USBH, 1, PAPP_IMPORT_OPTIONAL, 0 },            /* boards with a USB host port */
    { PAPP_IF_PWR, 1, PAPP_IMPORT_OPTIONAL, 0 },             /* battery and charging */
    { PAPP_IF_HIDD, 1, PAPP_IMPORT_OPTIONAL, 0 },            /* USB HID device on the device port */
    { PAPP_IF_IRQ, 1, PAPP_IMPORT_OPTIONAL, 0 },             /* GPIO pins, timers, interrupts (0.35+) */
    { PAPP_IF_CODC, 1, PAPP_IMPORT_OPTIONAL, 0 },            /* hardware JPEG (0.37+) */
    { PAPP_IF_CAM, 1, PAPP_IMPORT_OPTIONAL, 0 },             /* camera (0.39+, boards with one) */
    { PAPP_IF_ESPN, 1, PAPP_IMPORT_OPTIONAL, 0 },            /* ESP-NOW (0.39+, a C6 with launcher firmware) */
    { PAPP_IF_MICR, PAPP_IF_MICR_VER, PAPP_IMPORT_OPTIONAL, 0 }, /* microphone capture */
};

#define SYS ((const papp_if_sys_t *)__papp_imports[0].iface)
#define MEM ((const papp_if_mem_t *)__papp_imports[1].iface)
#define FS  ((const papp_if_fs_t *)__papp_imports[2].iface)
#define DISP ((const papp_if_disp_t *)__papp_imports[3].iface)
#define AUDI ((const papp_if_audi_t *)__papp_imports[4].iface)
#define INPT ((const papp_if_inpt_t *)__papp_imports[5].iface)
#define THRD ((const papp_if_thrd_t *)__papp_imports[6].iface)
#define UI   ((const papp_if_ui_t *)__papp_imports[7].iface)
#define NET  ((const papp_if_net_t *)__papp_imports[8].iface)
#define BLE  ((const papp_if_ble_t *)__papp_imports[9].iface)
#define USBH ((const papp_if_usbh_t *)__papp_imports[10].iface)
#define PWR  ((const papp_if_pwr_t *)__papp_imports[11].iface)
#define HIDD ((const papp_if_hidd_t *)__papp_imports[12].iface)
#define IRQ  ((const papp_if_irq_t *)__papp_imports[13].iface)
#define CODC ((const papp_if_codc_t *)__papp_imports[14].iface)
#define CAM  ((const papp_if_cam_t *)__papp_imports[15].iface)
#define ESPN ((const papp_if_espn_t *)__papp_imports[16].iface)
#define MICR ((const papp_if_micr_t *)__papp_imports[17].iface)

const papp_if_sys_t *papp_if_sys(void) { return SYS; }
const papp_if_mem_t *papp_if_mem(void) { return MEM; }
const papp_if_fs_t  *papp_fs(void)     { return FS; }
bool papp_fs_space(const char *path, uint64_t *total_bytes, uint64_t *free_bytes)
{
    if (!FS || FS->hdr.version < 3 ||
        FS->hdr.size < offsetof(papp_if_fs_t, space) + sizeof(FS->space) || !FS->space)
        return false;
    return FS->space(path, total_bytes, free_bytes) == 0;
}

void papp_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    SYS->log_vprintf(fmt, ap);
    va_end(ap);
}

int64_t     papp_time_us(void)        { return SYS->time_us(); }
void        papp_delay_ms(uint32_t ms) { SYS->delay_ms(ms); }
bool        papp_exit_requested(void) { return SYS->exit_requested(); }
const char *papp_board_id(void)       { return SYS->board_id(); }
uint32_t    papp_launcher_abi(void)   { return SYS->abi_version; }
bool        papp_local_time(papp_datetime_t *out)
{
    return SYS->hdr.version >= 2 && SYS->local_time(out);
}

bool papp_random(void *buf, size_t len)
{
    if (SYS->hdr.version < 5 || !SYS->random) return false;
    SYS->random(buf, len);
    return true;
}

bool        papp_utc_time(int64_t *seconds)
{
    return SYS->hdr.version >= 3 && SYS->utc_time(seconds);
}

int         papp_chip_rev(void)
{
    return SYS->hdr.version >= 4 ? SYS->chip_rev() : -1;
}

void  *papp_alloc(size_t size, uint32_t caps, size_t align)
{
    if ((caps & PAPP_MEM_LPRAM) && MEM->hdr.version < 3) return NULL;     /* an older launcher would give other memory */
    return MEM->alloc(size, caps, align);
}
void  *papp_realloc(void *ptr, size_t size)                 { return MEM->realloc(ptr, size); }
void   papp_free(void *ptr)                                 { MEM->free(ptr); }
size_t papp_mem_free_size(uint32_t caps)
{
    if ((caps & PAPP_MEM_LPRAM) && MEM->hdr.version < 3) return 0;
    return MEM->free_size(caps);
}
void  *papp_code_alloc(size_t size)        { return MEM->hdr.version >= 2 ? MEM->code_alloc(size) : NULL; }
void   papp_code_free(void *code)          { if (MEM->hdr.version >= 2) MEM->code_free(code); }
int    papp_code_sync(void *code, size_t size)
{
    return MEM->hdr.version >= 2 ? MEM->code_sync(code, size) : PAPP_E_UNSUPPORTED;
}

const papp_if_disp_t *papp_if_disp(void) { return DISP; }

bool papp_disp_info(papp_disp_info_t *out)
{
    if (!DISP) return false;
    DISP->info(out);
    return true;
}

papp_surface_t *papp_disp_surface_create(const papp_surface_cfg_t *cfg)
{
    return DISP ? DISP->surface_create(cfg) : NULL;
}

void  papp_disp_surface_destroy(papp_surface_t *s)            { DISP->surface_destroy(s); }
void *papp_disp_lock(papp_surface_t *s, int *stride_px)       { return DISP->lock(s, stride_px); }
int   papp_disp_present_ext(papp_surface_t *s, const void *pixels) { return DISP->present_ext(s, pixels, 0); }
int   papp_disp_blit(papp_surface_t *s, const papp_blit_t *b)
{
    return DISP->hdr.version >= 4 ? DISP->blit(s, b) : PAPP_E_UNSUPPORTED;
}
int   papp_disp_fill(papp_surface_t *s, int x, int y, int w, int h, uint16_t color)
{
    return DISP->hdr.version >= 4 ? DISP->fill(s, x, y, w, h, color) : PAPP_E_UNSUPPORTED;
}
int   papp_disp_blit_yuv(papp_surface_t *s, const papp_yuv_t *f)
{
    return DISP->hdr.version >= 5 ? DISP->blit_yuv(s, f) : PAPP_E_UNSUPPORTED;
}
int   papp_disp_present(papp_surface_t *s)                    { return DISP->present(s, 0); }
int   papp_disp_touch(papp_surface_t *s, papp_touch_point_t *pts, int max)
{
    return DISP->touch_read(s, pts, max);
}

const papp_if_audi_t *papp_if_audi(void) { return AUDI; }

uint32_t papp_audio_output_rate(void) { return AUDI ? AUDI->output_rate() : 0; }

papp_audio_stream_t *papp_audio_open(const papp_audio_cfg_t *cfg)
{
    return AUDI ? AUDI->open(cfg) : NULL;
}

void   papp_audio_close(papp_audio_stream_t *s)                { AUDI->close(s); }
size_t papp_audio_write(papp_audio_stream_t *s, const void *data, size_t frames, uint32_t timeout_ms)
{
    return AUDI->write(s, data, frames, timeout_ms);
}
void   papp_audio_pause(papp_audio_stream_t *s, bool pause)    { AUDI->pause(s, pause); }
void   papp_audio_set_gain(papp_audio_stream_t *s, int percent) { AUDI->set_gain(s, percent); }
void   papp_audio_clear(papp_audio_stream_t *s)                { AUDI->clear(s); }
void   papp_audio_stats(papp_audio_stream_t *s, papp_audio_stats_t *out) { AUDI->stats(s, out); }

const papp_if_inpt_t *papp_if_inpt(void) { return INPT; }

bool papp_input_gamepad(int player, papp_gamepad_t *out)
{
    if (INPT) return INPT->gamepad(player, out);
    *out = (papp_gamepad_t){ 0 };
    return false;
}

bool     papp_input_key_down(uint16_t usage)          { return INPT && INPT->key_down(usage); }
uint16_t papp_input_modifiers(void)                   { return INPT ? INPT->modifiers() : 0; }
bool     papp_input_poll_event(papp_input_event_t *e) { return INPT && INPT->poll_event(e); }
void     papp_input_flush(void)                       { if (INPT) INPT->flush(); }

bool papp_input_keyboard(void)
{
    return INPT && INPT->hdr.version >= 3 && INPT->keyboard ? INPT->keyboard() : false;
}

int papp_input_analog(int ch)
{
    return INPT && INPT->hdr.version >= 2 ? INPT->analog(ch) : -1;
}

bool papp_input_joystick(int player, papp_joystick_t *out)
{
    if (INPT && INPT->hdr.version >= 4 && INPT->joystick) return INPT->joystick(player, out);
    *out = (papp_joystick_t){ .hat = { -1, -1 } };
    papp_gamepad_t g;
    if (!papp_input_gamepad(player, &g)) return false;     /* an older launcher: the standard view */
    static const uint8_t roles[6] = { PAPP_AXIS_X, PAPP_AXIS_Y, PAPP_AXIS_RX, PAPP_AXIS_RY, PAPP_AXIS_LT, PAPP_AXIS_RT };
    const int16_t v[6] = { g.lx, g.ly, g.rx, g.ry, (int16_t)(g.lt - 32768), (int16_t)(g.rt - 32768) };
    out->connected = 1;
    out->naxes = 6;
    for (int i = 0; i < 6; i++) { out->role[i] = roles[i]; out->axis[i] = v[i]; }
    out->nbuttons = 20;
    out->flags = PAPP_JOY_STD_BUTTONS;
    out->buttons = g.buttons;
    out->vid = g.vid;
    out->pid = g.pid;
    for (int i = 0; i < (int)sizeof(out->name) - 1 && g.name[i]; i++) out->name[i] = g.name[i];
    return true;
}

bool papp_input_motion(int player, papp_motion_t *out)
{
    if (INPT && INPT->hdr.version >= 4 && INPT->motion) return INPT->motion(player, out);
    *out = (papp_motion_t){ 0 };
    return false;
}

bool papp_input_rumble(int player, uint16_t strong, uint16_t weak, uint32_t ms)
{
    return INPT && INPT->hdr.version >= 4 && INPT->rumble && INPT->rumble(player, strong, weak, ms);
}

bool papp_input_wheel_range(int player, uint16_t degrees)
{
    return INPT && INPT->hdr.version >= 5 && INPT->wheel_range && INPT->wheel_range(player, degrees);
}

bool papp_input_force(int player, int16_t force)
{
    return INPT && INPT->hdr.version >= 5 && INPT->force && INPT->force(player, force);
}

bool papp_input_spring(int player, int32_t strength)
{
    return INPT && INPT->hdr.version >= 5 && INPT->spring && INPT->spring(player, strength);
}

bool papp_input_mouse(papp_mouse_t *out)
{
    if (INPT && INPT->hdr.version >= 6 && INPT->mouse) return INPT->mouse(out);
    *out = (papp_mouse_t){ 0 };
    return false;
}

/* ── Threads ────────────────────────────────────────────────────────────── */

const papp_if_thrd_t *papp_if_thrd(void) { return THRD; }

/* Frees the C library's per-thread state when a thread ends (libc_glue.c). */
void papp_rt_thread_end(void) __attribute__((weak));

typedef struct { papp_thread_fn_t fn; void *arg; } tramp_t;

static int thread_tramp(void *p)
{
    tramp_t t = *(tramp_t *)p;
    papp_free(p);
    int code = t.fn(t.arg);
    if (papp_rt_thread_end) papp_rt_thread_end();
    return code;
}

papp_thread_t *papp_thread_create(papp_thread_fn_t fn, void *arg, const papp_thread_cfg_t *cfg)
{
    if (!THRD || !fn) return NULL;
    tramp_t *t = papp_alloc(sizeof(*t), PAPP_MEM_FAST, 0);
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    papp_thread_t *h = THRD->thread_create(cfg, thread_tramp, t);
    if (!h) papp_free(t);
    return h;
}

bool papp_thread_join(papp_thread_t *t, uint32_t timeout_ms, int *exit_code)
{
    return THRD && THRD->thread_join(t, timeout_ms, exit_code);
}

void papp_thread_exit(int code)
{
    if (THRD && THRD->thread_self()) {
        if (papp_rt_thread_end) papp_rt_thread_end();
        THRD->thread_exit(code);
    }
    papp_exit(code);                       /* main thread: ends the app */
}

papp_thread_t *papp_thread_self(void) { return THRD ? THRD->thread_self() : NULL; }
void           papp_yield(void)       { if (THRD) THRD->yield(); else SYS->delay_ms(0); }

papp_mutex_t *papp_mutex_create(bool recursive)          { return THRD ? THRD->mutex_create(recursive) : NULL; }
void          papp_mutex_destroy(papp_mutex_t *m)        { if (THRD) THRD->mutex_destroy(m); }
void          papp_mutex_lock(papp_mutex_t *m)           { THRD->mutex_lock(m, PAPP_WAIT_FOREVER); }
bool          papp_mutex_trylock(papp_mutex_t *m, uint32_t timeout_ms) { return THRD->mutex_lock(m, timeout_ms); }
void          papp_mutex_unlock(papp_mutex_t *m)         { THRD->mutex_unlock(m); }

papp_sem_t *papp_sem_create(uint32_t initial, uint32_t max) { return THRD ? THRD->sem_create(initial, max) : NULL; }
void        papp_sem_destroy(papp_sem_t *s)                 { if (THRD) THRD->sem_destroy(s); }
bool        papp_sem_take(papp_sem_t *s, uint32_t timeout_ms) { return THRD->sem_take(s, timeout_ms); }
void        papp_sem_give(papp_sem_t *s)                    { THRD->sem_give(s); }

papp_queue_t *papp_queue_create(uint32_t length, uint32_t item_size)
{
    return THRD ? THRD->queue_create(length, item_size) : NULL;
}
void     papp_queue_destroy(papp_queue_t *q)                               { if (THRD) THRD->queue_destroy(q); }
bool     papp_queue_send(papp_queue_t *q, const void *item, uint32_t timeout_ms) { return THRD->queue_send(q, item, timeout_ms); }
bool     papp_queue_recv(papp_queue_t *q, void *item, uint32_t timeout_ms)       { return THRD->queue_recv(q, item, timeout_ms); }
uint32_t papp_queue_count(papp_queue_t *q)                                 { return THRD->queue_count(q); }

/* ── UI ─────────────────────────────────────────────────────────────────── */

const papp_if_ui_t *papp_if_ui(void) { return UI; }

int papp_ui_pick_file(const papp_pick_cfg_t *cfg, papp_pick_result_t *out)
{
    if (!UI) {
        out->action = PAPP_PICK_CANCEL;
        return PAPP_PICK_CANCEL;
    }
    return UI->pick_file(cfg, out);
}

void papp_ui_message(const char *title, const char *text)
{
    if (UI) UI->message(title, text);
    else papp_log("%s: %s\n", title, text);
}

int papp_ui_menu(const char *title, const char *const *items, int n, int initial)
{
    return UI && UI->hdr.version >= 2 ? UI->menu(title, items, n, initial) : -1;
}

int papp_ui_volume(void)
{
    return UI && UI->hdr.version >= 3 ? UI->volume() : -1;
}

int papp_ui_wifi(void)
{
    return UI && UI->hdr.version >= 4 ? UI->wifi() : PAPP_E_UNSUPPORTED;
}

int papp_ui_open_app(const char *target, const char *arg)
{
    if (!UI || UI->hdr.version < 5 || !UI->open_app) return PAPP_E_UNSUPPORTED;
    int e = UI->open_app(target, arg ? arg : "");
    if (e != PAPP_E_OK) return e;
    papp_exit(PAPP_EXIT_OPEN_APP);
}

int papp_ui_open_store(const char *app_id)
{
    if (!UI || UI->hdr.version < 5 || !UI->open_store) return PAPP_E_UNSUPPORTED;
    int e = UI->open_store(app_id);
    if (e != PAPP_E_OK) return e;
    papp_exit(PAPP_EXIT_OPEN_APP);
}

/* ── NET ────────────────────────────────────────────────────────────────── */

const papp_if_net_t *papp_net(void) { return NET; }

/* ── BLE ────────────────────────────────────────────────────────────────── */

const papp_if_ble_t *papp_ble(void) { return BLE; }
const papp_if_usbh_t *papp_usbh(void) { return USBH; }
const papp_if_micr_t *papp_micr(void) { return MICR; }
bool papp_mic_available(void) { return MICR && MICR->available(); }
uint32_t papp_mic_sample_rate(void) { return MICR ? MICR->sample_rate() : 0; }
papp_mic_stream_t *papp_mic_open(int gain_db, uint32_t *sample_rate)
{ return MICR ? MICR->open(gain_db, sample_rate) : NULL; }
size_t papp_mic_read(papp_mic_stream_t *s, int16_t *mono, size_t frames, uint32_t timeout_ms)
{ return MICR && s ? MICR->read(s, mono, frames, timeout_ms) : 0; }
void papp_mic_close(papp_mic_stream_t *s) { if (MICR && s) MICR->close(s); }
const papp_if_pwr_t *papp_pwr(void) { return PWR; }
const papp_if_hidd_t *papp_hidd(void) { return HIDD; }
const papp_if_irq_t  *papp_irq(void)  { return IRQ; }
const papp_if_codc_t *papp_codc(void) { return CODC; }
const papp_if_cam_t  *papp_cam(void)  { return CAM; }
const papp_if_espn_t *papp_espn(void) { return ESPN; }

/* papp_irq_thread: a thread on the interrupt's core that calls fn per event until h is detached or the
 * app is asked to exit */
typedef struct { papp_irq_t *h; papp_irq_fn_t fn; void *arg; } irq_thr_t;

static int irq_thread_main(void *p)
{
    irq_thr_t t = *(irq_thr_t *)p;
    papp_free(p);
    papp_irq_event_t ev;
    int r;
    while ((r = IRQ->wait(t.h, &ev, PAPP_WAIT_FOREVER)) == 1 || r == PAPP_E_TIMEOUT)
        if (r == 1) t.fn(t.arg, &ev);
    return 0;
}

papp_thread_t *papp_irq_thread(papp_irq_t *h, papp_irq_fn_t fn, void *arg, uint8_t prio)
{
    if (!IRQ || !h || !fn) return NULL;
    irq_thr_t *t = papp_alloc(sizeof(*t), PAPP_MEM_FAST, 0);
    if (!t) return NULL;
    t->h = h; t->fn = fn; t->arg = arg;
    papp_thread_cfg_t cfg = { .name = "papp_irq", .prio = prio, .core = (int8_t)IRQ->core(h) };
    papp_thread_t *th = papp_thread_create(irq_thread_main, t, &cfg);
    if (!th) papp_free(t);
    return th;
}
