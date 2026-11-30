/*
 * Input manager core — logical devices, event queue, system chord, injection.
 * USB HID lives in lx_input_usb.c and only calls the source functions below.
 */
#include "lx_input.h"
#include "lx_input_priv.h"
#include "bsp.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "nvs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "lx_input";

#define QUEUE_LEN      64
#define CHORD_HOLD_US  1000000

typedef struct {
    bool     attached;              /* a real device owns the slot */
    papp_gamepad_t st;              /* device state (buttons without injection) */
    uint32_t injected;
    uint32_t effective;             /* st.buttons | injected, as last reported */
    int64_t  chord_since;           /* Select+Start both down since (0 = no) */
    bool     chord_fired;
    esp_timer_handle_t release;
    uint16_t last_vid, last_pid;    /* survive a disconnect: the pad gets its slot back */
    bool     has_map;
    uint8_t  map[LX_INPUT_MAP_BITS];    /* raw button bit -> PAPP_BTN_ bit, 0xFF = none */
    uint8_t  kind;                  /* PAPP_PAD_* */
    lx_padmap_ext_t ext;            /* gamepads.txt additions of its line */
    uint32_t ext_gen;               /* +1 when the files were read again */
    bool     has_joy;               /* the source sends the full view (lx_input_pad_joystick) */
    papp_joystick_t joy;
    bool     has_motion;
    papp_motion_t motion;
    /* a throttle that joined this player (handle = player + PAPP_MAX_PLAYERS) */
    bool     joined;
    papp_gamepad_t jst;
    bool     jhas_joy;
    papp_joystick_t jjoy;
    /* outputs: rumble, lights (lx_padout task) */
    lx_pad_out_fn out_fn;
    void    *out_ctx;
    uint16_t rum_strong, rum_weak;  /* asked for */
    int64_t  rum_until;             /* 0 = until changed */
    lx_pad_out_state_t sent;        /* last sent */
    bool     out_fresh;             /* never sent: send the lights */
    /* force-feedback wheel (lx_input_pad_set_ffb): what the app asked for, else the user's (ext range / spring) */
    bool     ffb;
    uint16_t app_range;             /* 0 = the user's */
    int32_t  app_spring;            /* -1 = the user's */
    int16_t  app_force;
    int64_t  shake_at;              /* the next flip of a rumble shake */
    uint8_t  shake;
} pad_t;

static SemaphoreHandle_t s_lock;
static lx_input_sys_cb_t s_sys_cb;
static EXT_RAM_BSS_ATTR pad_t s_pads[PAPP_MAX_PLAYERS];      /* PSRAM: internal RAM is short at start-up */
static bool s_kbd_attached;
static uint8_t s_kbd_mods, s_kbd_keys[6];
static uint8_t s_keymap[32];                /* bitmap of HID usages down */
static uint16_t s_injected_key;
static esp_timer_handle_t s_key_release, s_chord_tick;
static papp_input_event_t s_queue[QUEUE_LEN];
static uint32_t s_q_head, s_q_tail;
static bool s_board;                        /* board buttons merge into player 1 */
static uint32_t s_board_buttons;
static int s_paddle = -1;
static SemaphoreHandle_t s_out_lock;        /* held while a source's output function runs */
static TaskHandle_t s_out_task;

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

/* ── Events ─────────────────────────────────────────────────────────────── */

static void push_event(uint8_t type, uint8_t device, uint16_t code, uint16_t text)
{
    if (s_q_head - s_q_tail == QUEUE_LEN) s_q_tail++;      /* full: drop the oldest */
    s_queue[s_q_head++ % QUEUE_LEN] = (papp_input_event_t){
        .type = type, .device = device, .code = code, .mods = s_kbd_mods, .text = text,
        .time_ms = (uint32_t)(esp_timer_get_time() / 1000),
    };
}

bool lx_input_poll_event(papp_input_event_t *out)
{
    LOCK();
    bool any = s_q_tail != s_q_head;
    if (any) *out = s_queue[s_q_tail++ % QUEUE_LEN];
    UNLOCK();
    return any;
}

void lx_input_flush(void)
{
    LOCK();
    s_q_tail = s_q_head;
    UNLOCK();
}

/* ── Gamepads ───────────────────────────────────────────────────────────── */

static uint32_t pad_mapped(const pad_t *p, uint32_t raw)
{
    if (!p->has_map) return raw;
    uint32_t out = 0;
    for (int i = 0; i < LX_INPUT_MAP_BITS; i++)
        if ((raw & (1u << i)) && p->map[i] < 32) out |= 1u << p->map[i];
    return out;
}

/* Emit button events for a change of a pad's effective state; detect chords.
 * Called with the lock held. Returns true if the system chord fired. */
static bool pad_refresh(int player)
{
    pad_t *p = &s_pads[player];
    uint32_t now = pad_mapped(p, p->st.buttons | p->injected) | (player == 0 ? s_board_buttons : 0);
    uint32_t diff = now ^ p->effective;
    for (int b = 0; diff; b++, diff >>= 1) {
        if (diff & 1)
            push_event(now & (1u << b) ? PAPP_EV_BUTTON_DOWN : PAPP_EV_BUTTON_UP, player, b, 0);
    }
    bool fire = (now & PAPP_BTN_HOME) && !(p->effective & PAPP_BTN_HOME);
    p->effective = now;

    const uint32_t chord = PAPP_BTN_SELECT | PAPP_BTN_START;
    if ((now & chord) == chord) {
        int64_t t = esp_timer_get_time();
        if (!p->chord_since) p->chord_since = t;
        else if (!p->chord_fired && t - p->chord_since >= CHORD_HOLD_US) {
            p->chord_fired = true;
            fire = true;
        }
    } else {
        p->chord_since = 0;
        p->chord_fired = false;
    }
    return fire;
}

static void fire_sys(bool fire)
{
    if (fire && s_sys_cb) s_sys_cb(LX_INPUT_SYS_HOME);
}

bool lx_input_gamepad(int player, papp_gamepad_t *out)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return false;
    LOCK();
    pad_t *p = &s_pads[player];
    bool board = player == 0 && s_board;
    *out = p->st;
    out->buttons = p->effective;
    if (p->joined && p->kind == PAPP_PAD_FLIGHTSTICK && !p->st.rt && !p->st.ry) {
        out->ry = p->jst.ry;                /* the stick has no throttle of its own: the joined one's */
        out->rt = p->jst.rt;
    }
    out->connected = p->attached || p->injected || board;
    if (!p->attached && board) snprintf(out->name, sizeof(out->name), "Board pad");
    else if (!p->attached && p->injected) snprintf(out->name, sizeof(out->name), "DevLink");
    bool c = out->connected;
    UNLOCK();
    return c;
}

/* Mappings live on the SD card (lx_padmap.c). Launchers before 0.23 kept them in
 * NVS: such a mapping still applies and is copied to the card for sharing. */
static void map_key(char *key, uint16_t vid, uint16_t pid)
{
    snprintf(key, 16, "p%04x%04x", vid, pid);
}

static bool map_load_nvs(uint16_t vid, uint16_t pid, uint8_t *map)
{
    nvs_handle_t h;
    if (nvs_open("padmap", NVS_READONLY, &h) != ESP_OK) return false;
    char key[16];
    map_key(key, vid, pid);
    size_t len = LX_INPUT_MAP_BITS;
    bool ok = nvs_get_blob(h, key, map, &len) == ESP_OK && len == LX_INPUT_MAP_BITS;
    nvs_close(h);
    return ok;
}

static const char *map_load(const char *name, uint16_t vid, uint16_t pid, uint8_t *map)
{
    switch (lx_padmap_load(vid, pid, map)) {
    case LX_PADMAP_MINE: return "your mapping";
    case LX_PADMAP_DB:   return "mapping from the database";
    }
    if (!map_load_nvs(vid, pid, map)) return NULL;
    lx_padmap_save(vid, pid, name, map);
    return "saved mapping";
}

int lx_input_pad_attach(const char *name, uint16_t vid, uint16_t pid)
{
    return lx_input_pad_attach_kind(name, vid, pid, PAPP_PAD_GAMEPAD);
}

/* A throttle joins the first flight stick that has none: one player for both */
static int join_throttle(const char *name, uint16_t vid, uint16_t pid)
{
    LOCK();
    int player = -1;
    for (int i = 0; i < PAPP_MAX_PLAYERS && player < 0; i++)
        if (s_pads[i].attached && s_pads[i].kind == PAPP_PAD_FLIGHTSTICK && !s_pads[i].joined) player = i;
    if (player >= 0) {
        pad_t *p = &s_pads[player];
        p->joined = true;
        p->jst = (papp_gamepad_t){ .connected = 1, .vid = vid, .pid = pid };
        snprintf(p->jst.name, sizeof(p->jst.name), "%s", name);
        p->jhas_joy = false;
    }
    UNLOCK();
    if (player >= 0) ESP_LOGI(TAG, "player %d: %s (%04X:%04X) joins as the throttle", player + 1, name, vid, pid);
    return player < 0 ? -1 : player + PAPP_MAX_PLAYERS;
}

int lx_input_pad_attach_kind(const char *name, uint16_t vid, uint16_t pid, int kind)
{
    lx_padmap_ext_t ext;
    if (lx_padmap_ext(vid, pid, &ext) && ext.kind >= 0 && ext.kind != kind) {
        ESP_LOGI(TAG, "%s: %s by gamepads.txt", name, ext.kind == PAPP_PAD_FLIGHTSTICK ? "a flight stick" :
                 ext.kind == PAPP_PAD_THROTTLE ? "a throttle" : ext.kind == PAPP_PAD_WHEEL ? "a wheel" : "a gamepad");
        kind = ext.kind;
    }
    if (kind == PAPP_PAD_THROTTLE) {
        int h = join_throttle(name, vid, pid);
        if (h >= 0) return h;
    }
    uint8_t map[LX_INPUT_MAP_BITS];
    const char *from = map_load(name, vid, pid, map);
    bool has_map = from != NULL;
    LOCK();
    int player = 0;                                             /* the only pad: player 1, whoever */
    for (int i = 0; i < PAPP_MAX_PLAYERS; i++)                  /* held the slots before (one-player */
        if (s_pads[i].attached) player = -1;                    /* games read player 1 only) */
    for (int i = 0; i < PAPP_MAX_PLAYERS && player < 0; i++)    /* back to its own slot */
        if (!s_pads[i].attached && s_pads[i].last_vid == vid && s_pads[i].last_pid == pid) player = i;
    for (int i = 0; i < PAPP_MAX_PLAYERS && player < 0; i++)    /* else a slot nobody left */
        if (!s_pads[i].attached && !s_pads[i].last_vid) player = i;
    for (int i = 0; i < PAPP_MAX_PLAYERS && player < 0; i++)
        if (!s_pads[i].attached) player = i;
    if (player >= 0) {
        pad_t *p = &s_pads[player];
        p->attached = true;
        p->last_vid = vid;
        p->last_pid = pid;
        p->has_map = has_map;
        if (has_map) memcpy(p->map, map, sizeof(map));
        p->st = (papp_gamepad_t){ .connected = 1, .vid = vid, .pid = pid };
        snprintf(p->st.name, sizeof(p->st.name), "%s", name);
        p->kind = (uint8_t)kind;
        p->ext = ext;
        p->has_joy = p->has_motion = p->joined = false;
        push_event(PAPP_EV_DEVICE_ADDED, player, 0, 0);
    }
    UNLOCK();
    if (player >= 0) ESP_LOGI(TAG, "player %d: %s (%04X:%04X)%s%s", player + 1, name, vid, pid,
                              has_map ? ", " : "", has_map ? from : "");
    return player;
}

void lx_input_pad_update(int player, uint32_t buttons, int16_t lx, int16_t ly, int16_t rx, int16_t ry,
                         uint16_t lt, uint16_t rt)
{
    if (player >= PAPP_MAX_PLAYERS && player < 2 * PAPP_MAX_PLAYERS) {     /* a joined throttle */
        LOCK();
        papp_gamepad_t *j = &s_pads[player - PAPP_MAX_PLAYERS].jst;
        j->buttons = buttons;
        j->lx = lx; j->ly = ly; j->rx = rx; j->ry = ry; j->lt = lt; j->rt = rt;
        UNLOCK();
        return;
    }
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    LOCK();
    pad_t *p = &s_pads[player];
    p->st.buttons = buttons;
    p->st.lx = lx; p->st.ly = ly; p->st.rx = rx; p->st.ry = ry;
    p->st.lt = lt; p->st.rt = rt;
    bool fire = pad_refresh(player);
    UNLOCK();
    fire_sys(fire);
}

uint32_t lx_input_pad_raw(int player)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return 0;
    LOCK();
    uint32_t raw = s_pads[player].st.buttons | s_pads[player].injected;
    UNLOCK();
    return raw;
}

int lx_input_pad_first(void)
{
    LOCK();
    int player = -1;
    for (int i = 0; i < PAPP_MAX_PLAYERS && player < 0; i++)
        if (s_pads[i].attached) player = i;
    UNLOCK();
    return player;
}

esp_err_t lx_input_pad_set_map(int player, const uint8_t *map)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS || !s_pads[player].attached) return ESP_ERR_INVALID_ARG;
    pad_t *p = &s_pads[player];
    esp_err_t e = lx_padmap_save(p->st.vid, p->st.pid, p->st.name, map);
    char key[16];                           /* an NVS copy from before 0.23 must not come back */
    map_key(key, p->st.vid, p->st.pid);
    nvs_handle_t h;
    if (nvs_open("padmap", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_erase_key(h, key) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    }
    uint8_t db[LX_INPUT_MAP_BITS];          /* without one of your own: the database's */
    bool from_db = !map && lx_padmap_load(p->st.vid, p->st.pid, db) == LX_PADMAP_DB;
    LOCK();
    p->has_map = map || from_db;
    if (map) memcpy(p->map, map, LX_INPUT_MAP_BITS);
    else if (from_db) memcpy(p->map, db, LX_INPUT_MAP_BITS);
    bool fire = pad_refresh(player);
    UNLOCK();
    fire_sys(fire);
    return e;
}

void lx_input_pad_reload_maps(void)
{
    for (int i = 0; i < PAPP_MAX_PLAYERS; i++) {
        LOCK();
        pad_t *p = &s_pads[i];
        bool attached = p->attached;
        uint16_t vid = p->st.vid, pid = p->st.pid;
        UNLOCK();
        if (!attached) continue;
        uint8_t map[LX_INPUT_MAP_BITS];
        bool has_map = lx_padmap_load(vid, pid, map) != LX_PADMAP_NONE;
        lx_padmap_ext_t ext;
        lx_padmap_ext(vid, pid, &ext);
        LOCK();
        if (p->attached && p->st.vid == vid && p->st.pid == pid) {
            p->has_map = has_map;
            if (has_map) memcpy(p->map, map, LX_INPUT_MAP_BITS);
            ext.kind = p->ext.kind;         /* a new kind takes a reconnect */
            p->ext = ext;
            p->ext_gen++;
        }
        bool fire = pad_refresh(i);
        UNLOCK();
        fire_sys(fire);
    }
}

void lx_input_pad_detach(int player)
{
    if (player >= PAPP_MAX_PLAYERS && player < 2 * PAPP_MAX_PLAYERS) {
        LOCK();
        pad_t *p = &s_pads[player - PAPP_MAX_PLAYERS];
        p->joined = false;
        memset(&p->jst, 0, sizeof(p->jst));
        UNLOCK();
        ESP_LOGI(TAG, "player %d: throttle disconnected", player - PAPP_MAX_PLAYERS + 1);
        return;
    }
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    lx_input_pad_set_out(player, NULL, NULL);
    LOCK();
    pad_t *p = &s_pads[player];
    p->st.buttons = 0;
    pad_refresh(player);                    /* release whatever was held */
    p->attached = false;
    memset(&p->st, 0, sizeof(p->st));
    p->has_joy = p->has_motion = p->joined = false;
    push_event(PAPP_EV_DEVICE_REMOVED, player, 0, 0);
    UNLOCK();
    ESP_LOGI(TAG, "player %d disconnected", player + 1);
}

/* ── Every control, motion, outputs (INPT v4) ───────────────────────────── */

void lx_input_pad_set_kind(int player, int kind)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    LOCK();
    s_pads[player].kind = (uint8_t)kind;
    UNLOCK();
}

uint32_t lx_input_pad_ext_gen(int player)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return 0;
    return s_pads[player].ext_gen;
}

int lx_input_pad_ext(int player, lx_padmap_ext_t *ext)
{
    memset(ext, 0, sizeof(*ext));
    ext->kind = -1;
    if (player >= PAPP_MAX_PLAYERS && player < 2 * PAPP_MAX_PLAYERS) return PAPP_PAD_THROTTLE;   /* joined */
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return -1;
    LOCK();
    int kind = s_pads[player].attached ? s_pads[player].kind : -1;
    if (kind >= 0) *ext = s_pads[player].ext;
    UNLOCK();
    return kind;
}

bool lx_input_pad_picture(int player, char *name, size_t len)
{
    lx_padmap_ext_t ext;
    int kind = lx_input_pad_ext(player, &ext);
    if (kind < 0 || player < 0 || player >= PAPP_MAX_PLAYERS) return false;
    LOCK();
    uint16_t vid = s_pads[player].st.vid;
    UNLOCK();
    const char *pic = ext.pic[0] ? ext.pic
                    : kind == PAPP_PAD_FLIGHTSTICK ? "flightstick"
                    : kind == PAPP_PAD_THROTTLE ? "throttle"
                    : kind == PAPP_PAD_WHEEL ? "wheel"
                    : kind == PAPP_PAD_WIIMOTE ? "wiimote"
                    : kind == PAPP_PAD_WIIMOTE_NUNCHUK ? "wiimote_nunchuk"
                    : vid == 0x054C ? "playstation"                /* Sony */
                    : vid == 0x057E ? "nintendo"                   /* Nintendo: Switch Pro, Wii U Pro, ... */
                    : "gamepad";
    snprintf(name, len, "%s", pic);
    return true;
}

void lx_input_pad_joystick(int player, const papp_joystick_t *j)
{
    bool joined = player >= PAPP_MAX_PLAYERS && player < 2 * PAPP_MAX_PLAYERS;
    if (joined) player -= PAPP_MAX_PLAYERS;
    else if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    LOCK();
    pad_t *p = &s_pads[player];
    if (joined) { p->jjoy = *j; p->jhas_joy = true; }
    else { p->joy = *j; p->has_joy = true; }
    UNLOCK();
}

void lx_input_pad_motion(int player, const papp_motion_t *m)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    LOCK();
    s_pads[player].motion = *m;
    s_pads[player].has_motion = true;
    UNLOCK();
}

/* The standard view as a joystick, for sources that only send that */
static void joy_from_std(const papp_gamepad_t *g, int kind, papp_joystick_t *j)
{
    lx_pad_state_t s = { g->buttons, g->lx, g->ly, g->rx, g->ry, g->lt, g->rt };
    lx_pad_joystick_std(&s, kind, j);
}

bool lx_input_joystick(int player, papp_joystick_t *out)
{
    memset(out, 0, sizeof(*out));
    out->hat[0] = out->hat[1] = -1;
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return false;
    LOCK();
    pad_t *p = &s_pads[player];
    bool board = player == 0 && s_board;
    if (p->attached) {
        if (p->has_joy) *out = p->joy;
        else {
            joy_from_std(&p->st, p->kind, out);
            out->flags |= PAPP_JOY_STD_BUTTONS;
        }
        out->kind = p->kind;
        out->vid = p->st.vid;
        out->pid = p->st.pid;
        snprintf(out->name, sizeof(out->name), "%s", p->st.name);
        if (p->out_fn) out->flags |= p->ffb ? PAPP_JOY_RUMBLE | PAPP_JOY_FORCE : PAPP_JOY_RUMBLE | PAPP_JOY_LIGHT;
        if (p->has_motion) out->flags |= PAPP_JOY_MOTION;
        if (p->joined) {                    /* the throttle's controls after the stick's */
            papp_joystick_t t;
            if (p->jhas_joy) t = p->jjoy;
            else joy_from_std(&p->jst, PAPP_PAD_THROTTLE, &t);
            for (int i = 0; i < t.naxes && out->naxes < PAPP_JOY_AXES; i++) {
                out->role[out->naxes] = t.role[i];
                out->axis[out->naxes++] = t.axis[i];
            }
            for (int i = 0; i < t.nhats && out->nhats < PAPP_JOY_HATS; i++) out->hat[out->nhats++] = t.hat[i];
            int base = out->nbuttons;
            for (int i = 0; i < t.nbuttons && base + i < 32; i++)
                if (t.buttons & (1u << i)) out->buttons |= 1u << (base + i);
            out->nbuttons = (uint8_t)(base + t.nbuttons > 32 ? 32 : base + t.nbuttons);
            out->flags |= PAPP_JOY_JOINED;
        }
    } else if (p->injected || board) {
        papp_gamepad_t g = { .buttons = p->effective };
        joy_from_std(&g, PAPP_PAD_GAMEPAD, out);
        out->flags |= PAPP_JOY_STD_BUTTONS;
        snprintf(out->name, sizeof(out->name), "%s", board && !p->injected ? "Board pad" : "DevLink");
    }
    out->connected = p->attached || p->injected || board;
    bool c = out->connected;
    UNLOCK();
    return c;
}

bool lx_input_motion(int player, papp_motion_t *out)
{
    memset(out, 0, sizeof(*out));
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return false;
    LOCK();
    pad_t *p = &s_pads[player];
    bool ok = p->attached && p->has_motion;
    if (ok) *out = p->motion;
    UNLOCK();
    return ok;
}

/* Player colours, as PlayStation pads show them: blue, red, green, pink */
static const uint8_t k_player_rgb[PAPP_MAX_PLAYERS][3] = {
    { 0, 0, 64 }, { 64, 0, 0 }, { 0, 64, 0 }, { 64, 0, 32 },
};

#define OUT_BUZZ_MS 150

static void out_kick(void)
{
    if (s_out_task) xTaskNotifyGive(s_out_task);
}

void lx_input_pad_set_out(int player, lx_pad_out_fn fn, void *ctx)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS || !s_out_lock) return;
    xSemaphoreTake(s_out_lock, portMAX_DELAY);  /* a send in progress finishes first: ctx may go after this */
    LOCK();
    pad_t *p = &s_pads[player];
    p->out_fn = fn;
    p->out_ctx = ctx;
    p->out_fresh = fn != NULL;
    memset(&p->sent, 0, sizeof(p->sent));
    p->ffb = false;                         /* (set_ffb after this) */
    p->app_range = 0;
    p->app_spring = -1;
    p->app_force = 0;
    p->shake = 0;
    if (fn) {                               /* a short buzz: this pad is player N */
        p->rum_strong = p->rum_weak = 0x6000;
        p->rum_until = esp_timer_get_time() + OUT_BUZZ_MS * 1000;
    } else {
        p->rum_strong = p->rum_weak = 0;
    }
    UNLOCK();
    xSemaphoreGive(s_out_lock);
    out_kick();
}

bool lx_input_rumble(int player, uint16_t strong, uint16_t weak, uint32_t ms)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return false;
    LOCK();
    pad_t *p = &s_pads[player];
    bool ok = p->attached && p->out_fn;
    if (ok) {
        p->rum_strong = strong;
        p->rum_weak = weak;
        p->rum_until = ms && (strong || weak) ? esp_timer_get_time() + (int64_t)ms * 1000 : 0;
    }
    UNLOCK();
    if (ok) out_kick();
    return ok;
}

void lx_input_rumble_stop(void)
{
    LOCK();
    for (int i = 0; i < PAPP_MAX_PLAYERS; i++) {
        pad_t *p = &s_pads[i];
        p->rum_strong = p->rum_weak = 0;
        p->app_range = 0;                   /* wheels: the user's rotation and spring again, no push */
        p->app_spring = -1;
        p->app_force = 0;
    }
    UNLOCK();
    out_kick();
}

void lx_input_pad_set_ffb(int player, bool on)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    LOCK();
    s_pads[player].ffb = on && s_pads[player].out_fn;
    s_pads[player].out_fresh = true;        /* send range and spring */
    UNLOCK();
    out_kick();
}

/* A force-feedback wheel at player, locked; NULL = none */
static pad_t *ffb_pad(int player)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return NULL;
    pad_t *p = &s_pads[player];
    return p->attached && p->out_fn && p->ffb ? p : NULL;
}

bool lx_input_wheel_range(int player, uint16_t degrees)
{
    LOCK();
    pad_t *p = ffb_pad(player);
    if (p) p->app_range = degrees == 0 ? 0 : degrees < 40 ? 40 : degrees > 900 ? 900 : degrees;
    UNLOCK();
    if (p) out_kick();
    return p != NULL;
}

bool lx_input_force(int player, int16_t force)
{
    LOCK();
    pad_t *p = ffb_pad(player);
    if (p) p->app_force = force;
    UNLOCK();
    if (p) out_kick();
    return p != NULL;
}

bool lx_input_spring(int player, int32_t strength)
{
    LOCK();
    pad_t *p = ffb_pad(player);
    if (p) p->app_spring = strength < 0 ? -1 : strength > 65535 ? 65535 : strength;
    UNLOCK();
    if (p) out_kick();
    return p != NULL;
}

bool lx_input_wheel_settings(int player, uint16_t *range, int *spring_pct)
{
    LOCK();
    pad_t *p = ffb_pad(player);
    if (p) {
        *range = p->ext.range ? p->ext.range : LX_PAD_RANGE_DEFAULT;
        *spring_pct = p->ext.has_spring ? p->ext.spring : LX_PAD_SPRING_DEFAULT;
    }
    UNLOCK();
    return p != NULL;
}

esp_err_t lx_input_wheel_set_settings(int player, uint16_t range, int spring_pct)
{
    LOCK();
    pad_t *p = ffb_pad(player);
    uint16_t vid = p ? p->st.vid : 0, pid = p ? p->st.pid : 0;
    char name[sizeof(p->st.name)];
    if (p) snprintf(name, sizeof(name), "%s", p->st.name);
    UNLOCK();
    if (!p) return ESP_ERR_INVALID_ARG;
    esp_err_t e = lx_padmap_save_wheel(vid, pid, name, range, spring_pct);
    LOCK();
    if (ffb_pad(player)) {                  /* in use now: the line's ext is read at attach */
        s_pads[player].ext.range = range;
        s_pads[player].ext.has_spring = true;
        s_pads[player].ext.spring = (uint8_t)spring_pct;
    }
    UNLOCK();
    out_kick();
    return e;
}

/* Sends what changed to each pad's source; ends rumbles whose time is up */
static void out_task(void *arg)
{
    for (;;) {
        int64_t now = esp_timer_get_time(), next = 0;
        xSemaphoreTake(s_out_lock, portMAX_DELAY);
        for (int i = 0; i < PAPP_MAX_PLAYERS; i++) {
            LOCK();
            pad_t *p = &s_pads[i];
            if (p->rum_until && now >= p->rum_until) {
                p->rum_strong = p->rum_weak = 0;
                p->rum_until = 0;
            }
            if (p->rum_until && (!next || p->rum_until < next)) next = p->rum_until;
            lx_pad_out_state_t want;
            memset(&want, 0, sizeof(want));     /* (compared whole, padding included) */
            want.strong = p->rum_strong;
            want.weak = p->rum_weak;
            want.player = (uint8_t)i;
            want.r = k_player_rgb[i][0];
            want.g = k_player_rgb[i][1];
            want.b = k_player_rgb[i][2];
            if (p->ffb) {
                want.range = p->app_range ? p->app_range : p->ext.range ? p->ext.range : LX_PAD_RANGE_DEFAULT;
                /* the user's strength (spring=, Map controller): the centring spring outside apps, and a gain on
                   what apps ask for: Light (25 %, the default) = as asked, Medium 1.5x, Strong 2x, Off = none */
                int pct = p->ext.has_spring ? p->ext.spring : LX_PAD_SPRING_DEFAULT;
                int gain = pct ? 50 + pct * 2 : 0;      /* percent */
                int32_t sp = p->app_spring >= 0 ? p->app_spring * gain / 100 : pct * 65535 / 100;
                int32_t fo = (int32_t)p->app_force * gain / 100;
                want.spring = (uint16_t)(sp > 65535 ? 65535 : sp);
                want.force = (int16_t)(fo > 32767 ? 32767 : fo < -32767 ? -32767 : fo);
                uint32_t rs = (uint32_t)want.strong * gain / 100, rw = (uint32_t)want.weak * gain / 100;
                want.strong = (uint16_t)(rs > 65535 ? 65535 : rs);
                want.weak = (uint16_t)(rw > 65535 ? 65535 : rw);
                if (p->rum_strong || p->rum_weak) {     /* rumble = a shake, flipped every LX_PAD_SHAKE_MS */
                    if (!p->shake || now >= p->shake_at) {
                        p->shake = p->shake == 1 ? 2 : 1;
                        p->shake_at = now + LX_PAD_SHAKE_MS * 1000;
                    }
                    if (!next || p->shake_at < next) next = p->shake_at;
                } else {
                    p->shake = 0;
                }
                want.shake = p->shake;
            }
            lx_pad_out_fn fn = p->out_fn;
            void *ctx = p->out_ctx;
            bool send = fn && (p->out_fresh || memcmp(&want, &p->sent, sizeof(want)) != 0);
            if (send) {
                p->sent = want;
                p->out_fresh = false;
            }
            UNLOCK();
            if (send) fn(ctx, &want);       /* may block on the transport: not under the input lock */
        }
        xSemaphoreGive(s_out_lock);
        TickType_t wait = portMAX_DELAY;
        if (next) {
            int64_t ms = (next - esp_timer_get_time()) / 1000 + 1;
            wait = pdMS_TO_TICKS(ms < 1 ? 1 : ms > 60000 ? 60000 : ms);
            if (!wait) wait = 1;
        }
        ulTaskNotifyTake(pdTRUE, wait);
    }
}

/* ── Keyboard ───────────────────────────────────────────────────────────── */

/* US layout: usage 0x04.. -> unshifted / shifted character */
static uint16_t key_text(uint8_t usage, uint8_t mods)
{
    static const char plain[]   = "abcdefghijklmnopqrstuvwxyz1234567890\r\x1b\b\t -=[]\\#;'`,./";
    static const char shifted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\r\x1b\b\t _+{}|~:\"~<>?";
    bool shift = mods & (PAPP_MOD_LSHIFT | PAPP_MOD_RSHIFT);
    if (usage >= 0x04 && usage < 0x04 + sizeof(plain) - 1)
        return (uint8_t)(shift ? shifted : plain)[usage - 0x04];
    return 0;
}

static void key_set(uint8_t usage, bool down)
{
    if (!usage) return;
    bool was = s_keymap[usage >> 3] & (1u << (usage & 7));
    if (was == down) return;
    if (down) s_keymap[usage >> 3] |= 1u << (usage & 7);
    else      s_keymap[usage >> 3] &= ~(1u << (usage & 7));
    push_event(down ? PAPP_EV_KEY_DOWN : PAPP_EV_KEY_UP, 0xFF, usage, down ? key_text(usage, s_kbd_mods) : 0);
}

static bool has_key(const uint8_t keys[6], uint8_t k)
{
    for (int i = 0; i < 6; i++) if (keys[i] == k) return true;
    return false;
}

void lx_input_kbd_attach(void)
{
    LOCK();
    s_kbd_attached = true;
    push_event(PAPP_EV_DEVICE_ADDED, 0xFF, 0, 0);
    UNLOCK();
    ESP_LOGI(TAG, "keyboard connected");
}

void lx_input_kbd_report(uint8_t mods, const uint8_t keys[6])
{
    if (keys[0] == 0x01) return;            /* phantom state (too many keys): ignore */
    LOCK();
    s_kbd_mods = mods;
    for (int i = 0; i < 6; i++)
        if (s_kbd_keys[i] && !has_key(keys, s_kbd_keys[i])) key_set(s_kbd_keys[i], false);
    for (int i = 0; i < 6; i++)
        if (keys[i] && !has_key(s_kbd_keys, keys[i])) key_set(keys[i], true);
    memcpy(s_kbd_keys, keys, 6);
    UNLOCK();
}

void lx_input_kbd_detach(void)
{
    static const uint8_t none[6];
    lx_input_kbd_report(0, none);
    LOCK();
    s_kbd_attached = false;
    push_event(PAPP_EV_DEVICE_REMOVED, 0xFF, 0, 0);
    UNLOCK();
    ESP_LOGI(TAG, "keyboard disconnected");
}

bool lx_input_keyboard_attached(void)
{
    return s_kbd_attached;
}

bool lx_input_key_down(uint16_t usage)
{
    if (usage > 255) return false;
    return s_keymap[usage >> 3] & (1u << (usage & 7));
}

uint16_t lx_input_modifiers(void)
{
    return s_kbd_mods;
}

/* ── Mice ───────────────────────────────────────────────────────────────── */

#define MOUSE_INJ (LX_MOUSE_SOURCES - 1)
#define MOUSE_INJ_ATTACHED_US (10 * 1000000LL)

static struct {
    uint16_t attached;                      /* bit = source */
    uint8_t  held[LX_MOUSE_SOURCES];        /* each source's buttons */
    uint8_t  clicks;
    int32_t  dx, dy;
    int16_t  wheel, hwheel;
    int64_t  inj_until;                     /* the injected mouse counts as attached until then */
} s_mouse;
static esp_timer_handle_t s_mouse_release;

static int32_t add_sat32(int32_t a, int b) { int64_t v = (int64_t)a + b; return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v; }
static int16_t add_sat16(int16_t a, int b) { int v = a + b; return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }

static uint8_t mouse_buttons(void)
{
    uint8_t b = 0;
    for (int i = 0; i < LX_MOUSE_SOURCES; i++) b |= s_mouse.held[i];
    return b;
}

static bool mouse_attached(void)
{
    return s_mouse.attached || esp_timer_get_time() < s_mouse.inj_until;
}

void lx_input_mouse_attach(int src)
{
    if (src < 0 || src >= LX_MOUSE_SOURCES) return;
    LOCK();
    s_mouse.attached |= 1u << src;
    s_mouse.held[src] = 0;
    UNLOCK();
    ESP_LOGI(TAG, "mouse connected");
}

void lx_input_mouse_report(int src, int dx, int dy, int wheel, int hwheel, uint8_t buttons)
{
    if (src < 0 || src >= LX_MOUSE_SOURCES) return;
    LOCK();
    s_mouse.dx = add_sat32(s_mouse.dx, dx);
    s_mouse.dy = add_sat32(s_mouse.dy, dy);
    s_mouse.wheel = add_sat16(s_mouse.wheel, wheel);
    s_mouse.hwheel = add_sat16(s_mouse.hwheel, hwheel);
    s_mouse.clicks |= buttons & ~s_mouse.held[src];
    s_mouse.held[src] = buttons;
    UNLOCK();
}

void lx_input_mouse_detach(int src)
{
    if (src < 0 || src >= LX_MOUSE_SOURCES) return;
    LOCK();
    s_mouse.attached &= ~(1u << src);
    s_mouse.held[src] = 0;
    UNLOCK();
    ESP_LOGI(TAG, "mouse disconnected");
}

bool lx_input_mouse(papp_mouse_t *out)
{
    LOCK();
    bool c = mouse_attached();
    *out = (papp_mouse_t){ 0 };
    if (c) {
        *out = (papp_mouse_t){ .connected = 1, .buttons = mouse_buttons(), .clicks = s_mouse.clicks,
                               .wheel = s_mouse.wheel, .hwheel = s_mouse.hwheel, .dx = s_mouse.dx, .dy = s_mouse.dy };
    }
    s_mouse.dx = s_mouse.dy = 0;
    s_mouse.wheel = s_mouse.hwheel = 0;
    s_mouse.clicks = 0;
    UNLOCK();
    return c;
}

bool lx_input_mouse_attached(void)
{
    return mouse_attached();
}

void lx_input_mouse_reset(void)
{
    LOCK();
    s_mouse.dx = s_mouse.dy = 0;
    s_mouse.wheel = s_mouse.hwheel = 0;
    s_mouse.clicks = 0;
    UNLOCK();
}

static void mouse_release_cb(void *arg)
{
    lx_input_mouse_report(MOUSE_INJ, 0, 0, 0, 0, 0);
}

void lx_input_inject_mouse(int dx, int dy, int wheel, uint8_t buttons, uint32_t hold_ms)
{
    esp_timer_stop(s_mouse_release);
    LOCK();
    s_mouse.inj_until = esp_timer_get_time() + MOUSE_INJ_ATTACHED_US;
    UNLOCK();
    lx_input_mouse_report(MOUSE_INJ, dx, dy, wheel, 0, buttons);
    if (buttons) esp_timer_start_once(s_mouse_release, (uint64_t)(hold_ms ? hold_ms : 100) * 1000);
}

/* ── Injection ──────────────────────────────────────────────────────────── */

static void pad_release_cb(void *arg)
{
    int player = (int)(intptr_t)arg;
    LOCK();
    s_pads[player].injected = 0;
    pad_refresh(player);
    UNLOCK();
}

void lx_input_inject_buttons(int player, uint32_t buttons, uint32_t hold_ms)
{
    if (player < 0 || player >= PAPP_MAX_PLAYERS) return;
    pad_t *p = &s_pads[player];
    esp_timer_stop(p->release);
    LOCK();
    p->injected = buttons;
    bool fire = pad_refresh(player);
    UNLOCK();
    fire_sys(fire);
    esp_timer_start_once(p->release, (uint64_t)(hold_ms ? hold_ms : 100) * 1000);
}

static void key_release_cb(void *arg)
{
    LOCK();
    if (s_injected_key) key_set(s_injected_key, false);
    s_injected_key = 0;
    s_kbd_mods = 0;
    UNLOCK();
}

void lx_input_inject_key(uint16_t usage, uint16_t mods, uint32_t hold_ms)
{
    if (!usage || usage > 255) return;
    esp_timer_stop(s_key_release);
    LOCK();
    if (s_injected_key) key_set(s_injected_key, false);
    s_kbd_mods = mods;
    s_injected_key = usage;
    key_set(usage, true);
    UNLOCK();
    esp_timer_start_once(s_key_release, (uint64_t)(hold_ms ? hold_ms : 50) * 1000);
}

/* Pads that only report on change would never complete a held chord: re-check
 * every 100 ms while one is being held. */
static void chord_tick_cb(void *arg)
{
    bool fire = false;
    LOCK();
    for (int i = 0; i < PAPP_MAX_PLAYERS; i++)
        if (s_pads[i].chord_since && !s_pads[i].chord_fired) fire |= pad_refresh(i);
    UNLOCK();
    fire_sys(fire);
}

/* ── Board buttons ──────────────────────────────────────────────────────── */

_Static_assert(BSP_BTN_A == PAPP_BTN_A && BSP_BTN_L1 == PAPP_BTN_L1 && BSP_BTN_SELECT == PAPP_BTN_SELECT &&
               BSP_BTN_HOME == PAPP_BTN_HOME && BSP_BTN_UP == PAPP_BTN_UP && BSP_BTN_RIGHT == PAPP_BTN_RIGHT,
               "BSP button bits must match PAPP_BTN_*");

#define BOARD_POLL_MS 5

/* A keyboard of the board's own (BSP_CAP_KEYBOARD): its reports go where a USB keyboard's do. A board without one
 * gets this default. */
__attribute__((weak)) int bsp_keyboard_read(bool *present, uint8_t *mods, uint8_t keys[6])
{
    (void)mods; (void)keys;
    *present = false;
    return 0;
}

static void board_keyboard_poll(void)
{
    static bool attached;
    bool present = false;
    uint8_t mods, keys[6];
    while (bsp_keyboard_read(&present, &mods, keys)) {
        if (!attached) { lx_input_kbd_attach(); attached = true; }
        lx_input_kbd_report(mods, keys);
    }
    if (present && !attached) { lx_input_kbd_attach(); attached = true; }
    else if (!present && attached) { lx_input_kbd_detach(); attached = false; }
}

/* Polls the board's buttons (merged into player 1, so a built-in pad and a
 * USB pad both drive single-player apps) and the paddle. A change is taken
 * once two polls in a row agree: the shared ADC pins pass through the second
 * level while settling, which would otherwise flash B before A. */
static void board_task(void *arg)
{
    bool pad = bsp_info()->caps & BSP_CAP_GPIO_PAD;
    bool paddle = bsp_info()->caps & BSP_CAP_PADDLE;
    bool kbd = bsp_info()->caps & BSP_CAP_KEYBOARD;
    uint32_t last = 0, n = 0;
    for (;;) {
        if (kbd && (n++ & 1) == 0) board_keyboard_poll();   /* every other pass: 10 ms */
        if (paddle) s_paddle = bsp_analog_read(BSP_ANALOG_PADDLE);
        if (pad) {
            uint32_t b = bsp_buttons_read();
            if (b == last && b != s_board_buttons) {
                LOCK();
                s_board_buttons = b;
                bool fire = pad_refresh(0);
                UNLOCK();
                fire_sys(fire);
            }
            last = b;
        }
        vTaskDelay(pdMS_TO_TICKS(BOARD_POLL_MS));
    }
}

static void board_start(void)
{
    esp_err_t found = bsp_buttons_init();
    uint32_t caps = bsp_info()->caps;
    if (found != ESP_OK && !(caps & BSP_CAP_KEYBOARD)) return;
    if (caps & BSP_CAP_GPIO_PAD) {
        LOCK();
        s_board = true;
        push_event(PAPP_EV_DEVICE_ADDED, 0, 0, 0);
        UNLOCK();
    }
    ESP_LOGI(TAG, "board input:%s%s%s", caps & BSP_CAP_GPIO_PAD ? " GPIO pad (P1)" : "",
             caps & BSP_CAP_PADDLE ? " paddle" : "", caps & BSP_CAP_KEYBOARD ? " keyboard (when attached)" : "");
    xTaskCreatePinnedToCore(board_task, "lx_btn", 4096, NULL, 6, NULL, 0);   /* the keyboard's I2C and its log want more than 3 KB */
}

int lx_input_analog(int ch)
{
    if (ch >= PAPP_ANALOG_ACCEL_X && ch <= PAPP_ANALOG_ACCEL_Z) return bsp_analog_read(ch);   /* read when asked, not polled */
    return ch == PAPP_ANALOG_PADDLE ? s_paddle : -1;
}

/* ── Init / summary ─────────────────────────────────────────────────────── */

void lx_input_describe(char *buf, size_t len)
{
    size_t n = 0;
    buf[0] = 0;
    LOCK();
    for (int i = 0; i < PAPP_MAX_PLAYERS && n < len; i++) {
        if (s_pads[i].attached)
            n += snprintf(buf + n, len - n, "%sP%d %s", n ? ", " : "", i + 1, s_pads[i].st.name);
    }
    if (s_board && n < len) n += snprintf(buf + n, len - n, "%sboard pad (P1)", n ? ", " : "");
    if (s_kbd_attached && n < len) n += snprintf(buf + n, len - n, "%skeyboard", n ? ", " : "");
    if (s_mouse.attached && n < len) n += snprintf(buf + n, len - n, "%smouse", n ? ", " : "");
    UNLOCK();
}

esp_err_t lx_input_init(lx_input_sys_cb_t sys_cb)
{
    if (s_lock) return ESP_OK;
    s_lock = xSemaphoreCreateMutex();
    s_out_lock = xSemaphoreCreateMutex();
    s_sys_cb = sys_cb;
    xTaskCreatePinnedToCore(out_task, "lx_padout", 3072, NULL, 5, &s_out_task, 0);
    for (int i = 0; i < PAPP_MAX_PLAYERS; i++) {
        esp_timer_create_args_t a = { .callback = pad_release_cb, .arg = (void *)(intptr_t)i, .name = "inj_pad" };
        esp_timer_create(&a, &s_pads[i].release);
    }
    esp_timer_create_args_t k = { .callback = key_release_cb, .name = "inj_key" };
    esp_timer_create(&k, &s_key_release);
    esp_timer_create_args_t m = { .callback = mouse_release_cb, .name = "inj_mouse" };
    esp_timer_create(&m, &s_mouse_release);
    esp_timer_create_args_t c = { .callback = chord_tick_cb, .name = "chord" };
    esp_timer_create(&c, &s_chord_tick);
    esp_timer_start_periodic(s_chord_tick, 100 * 1000);

    board_start();

    if (bsp_info()->caps & BSP_CAP_USB_HOST) return lx_input_usb_start();
    ESP_LOGI(TAG, "no USB host on this board");
    return ESP_OK;
}
