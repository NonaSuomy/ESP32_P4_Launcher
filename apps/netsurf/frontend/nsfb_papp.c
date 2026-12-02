/*
 * libnsfb surface on the launcher's display (PAPP DISP), with touch, USB mouse,
 * USB keyboard and gamepad input.
 *
 * NetSurf draws straight into a 1-buffer RGB565 app surface; the changed area is
 * presented once per input poll. Input:
 *   touch    tap = click (on release), drag = scroll, long press = right click (menu)
 *   mouse    pointer, buttons, wheel (+ tilt wheel = sideways)
 *   keyboard keys as NSFB keycodes (fbtk turns them into text with the shift state)
 *   gamepad  d-pad / stick moves the pointer, A = click, B = back, X = reload,
 *            Y = on-screen keyboard, L1/R1 = page up/down, START = address bar,
 *            SELECT = menu
 * Part of the NetSurf port for the ESP32-P4 Launcher (MIT, like libnsfb).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <papp/papp.h>

#include "libnsfb.h"
#include "libnsfb_plot.h"
#include "libnsfb_event.h"
#include "libnsfb_plot_util.h"
#include "nsfb.h"
#include "surface.h"
#include "plot.h"
#include "cursor.h"

#include "nsfb_papp.h"

#define EVQ 64
#define TAP_SLOP 14            /* px a finger may move and still be a tap */
#define LONG_PRESS_MS 650

static papp_surface_t *s_surf;
static nsfb_event_t s_q[EVQ];
static int s_qhead, s_qtail;
static nsfb_bbox_t s_dirty;
static bool s_has_dirty;
static bool s_cursor_on;        /* shown for mouse / pad, hidden for touch */
static int s_px, s_py;          /* pointer */

/* touch gesture */
static bool s_touching, s_dragging, s_long_done;
static int s_t0x, s_t0y, s_tlx, s_tly;
static int64_t s_t0;

/* pad */
static uint32_t s_pad_prev;
static int64_t s_pad_last;
static int s_pad_speed;
static int s_scroll_acc;

int nsfb_papp_scroll_px;        /* read by gui.c for the next MOUSE_4/5 (0 = its 100 px) */
int nsfb_papp_hscroll_px;       /* != 0: the MOUSE_4/5 event scrolls sideways by this */
nsfb_papp_hook_t nsfb_papp_hook; /* back / reload / address bar / keyboard / menu */

static void push(enum nsfb_event_type_e type, int a, int b)
{
    int next = (s_qtail + 1) % EVQ;
    if (next == s_qhead)
        return;                 /* full: drop */
    nsfb_event_t *e = &s_q[s_qtail];
    memset(e, 0, sizeof(*e));
    e->type = type;
    if (type == NSFB_EVENT_MOVE_ABSOLUTE || type == NSFB_EVENT_MOVE_RELATIVE) {
        e->value.vector.x = a;
        e->value.vector.y = b;
    } else if (type == NSFB_EVENT_CONTROL) {
        e->value.controlcode = a;
    } else {
        e->value.keycode = a;
    }
    s_qtail = next;
}

static void key(int code)
{
    push(NSFB_EVENT_KEY_DOWN, code, 0);
    push(NSFB_EVENT_KEY_UP, code, 0);
}

static void move_to(int x, int y)
{
    s_px = x;
    s_py = y;
    push(NSFB_EVENT_MOVE_ABSOLUTE, x, y);
}

static void cursor_show(nsfb_t *nsfb, bool on)
{
    if (on == s_cursor_on)
        return;
    s_cursor_on = on;
    struct nsfb_cursor_s *c = nsfb->cursor;
    if (!on && c && c->plotted) {
        nsfb_cursor_clear(nsfb, c);
        nsfb_bbox_t b = c->savloc;
        nsfb_plot_add_rect(&s_dirty, &b, &s_dirty);
        if (!s_has_dirty) s_dirty = b;
        s_has_dirty = true;
    }
}

static void add_dirty(const nsfb_bbox_t *box)
{
    if (!s_has_dirty) {
        s_dirty = *box;
        s_has_dirty = true;
    } else {
        nsfb_plot_add_rect(&s_dirty, box, &s_dirty);
    }
}

static void present(nsfb_t *nsfb)
{
    if (!s_has_dirty)
        return;
    struct nsfb_cursor_s *c = nsfb->cursor;
    if (s_cursor_on && c && !c->plotted)
        nsfb_cursor_plot(nsfb, c);
    s_has_dirty = false;
    papp_disp_present(s_surf);
    int stride;
    uint8_t *p = papp_disp_lock(s_surf, &stride);
    if (p && p != nsfb->ptr) {          /* 1-buffer surfaces keep their memory; just in case */
        nsfb->ptr = p;
        nsfb->linelen = stride * 2;
    }
}

/* ── keyboard: HID usage -> NSFB keycode (US layout; fbtk applies shift) ── */
static int hid_to_nsfb(int u)
{
    static const char row[] = "1234567890";
    if (u >= 0x04 && u <= 0x1d) return NSFB_KEY_a + (u - 0x04);
    if (u >= 0x1e && u <= 0x27) return row[u - 0x1e];
    switch (u) {
    case 0x28: return NSFB_KEY_RETURN;
    case 0x29: return NSFB_KEY_ESCAPE;
    case 0x2a: return NSFB_KEY_BACKSPACE;
    case 0x2b: return NSFB_KEY_TAB;
    case 0x2c: return NSFB_KEY_SPACE;
    case 0x2d: return NSFB_KEY_MINUS;
    case 0x2e: return NSFB_KEY_EQUALS;
    case 0x2f: return NSFB_KEY_LEFTBRACKET;
    case 0x30: return NSFB_KEY_RIGHTBRACKET;
    case 0x31: return NSFB_KEY_BACKSLASH;
    case 0x33: return NSFB_KEY_SEMICOLON;
    case 0x34: return NSFB_KEY_QUOTE;
    case 0x35: return NSFB_KEY_BACKQUOTE;
    case 0x36: return NSFB_KEY_COMMA;
    case 0x37: return NSFB_KEY_PERIOD;
    case 0x38: return NSFB_KEY_SLASH;
    case 0x39: return NSFB_KEY_CAPSLOCK;
    case 0x4a: return NSFB_KEY_HOME;
    case 0x4b: return NSFB_KEY_PAGEUP;
    case 0x4c: return NSFB_KEY_DELETE;
    case 0x4d: return NSFB_KEY_END;
    case 0x4e: return NSFB_KEY_PAGEDOWN;
    case 0x4f: return NSFB_KEY_RIGHT;
    case 0x50: return NSFB_KEY_LEFT;
    case 0x51: return NSFB_KEY_DOWN;
    case 0x52: return NSFB_KEY_UP;
    case 0x58: return NSFB_KEY_KP_ENTER;
    case 0xe0: return NSFB_KEY_LCTRL;
    case 0xe1: return NSFB_KEY_LSHIFT;
    case 0xe2: return NSFB_KEY_LALT;
    case 0xe4: return NSFB_KEY_RCTRL;
    case 0xe5: return NSFB_KEY_RSHIFT;
    case 0xe6: return NSFB_KEY_RALT;
    }
    if (u >= 0x3a && u <= 0x45) return NSFB_KEY_F1 + (u - 0x3a);
    return NSFB_KEY_UNKNOWN;
}

static void wheel(int px, bool sideways)
{
    if (px == 0)
        return;
    nsfb_papp_scroll_px = px < 0 ? -px : px;
    nsfb_papp_hscroll_px = sideways ? px : 0;
    key(px < 0 ? NSFB_KEY_MOUSE_4 : NSFB_KEY_MOUSE_5);
}

/* ── polling ── */
static void poll_touch(nsfb_t *nsfb)
{
    papp_touch_point_t pt[2];
    int n = papp_disp_touch(s_surf, pt, 2);
    int64_t now = papp_time_us() / 1000;
    if (n > 0) {
        int x = pt[0].x, y = pt[0].y;
        if (!s_touching) {
            s_touching = true;
            s_dragging = s_long_done = false;
            s_t0x = s_tlx = x;
            s_t0y = s_tly = y;
            s_t0 = now;
            cursor_show(nsfb, false);
            move_to(x, y);
            return;
        }
        if (!s_dragging && (abs(x - s_t0x) > TAP_SLOP || abs(y - s_t0y) > TAP_SLOP) && !s_long_done)
            s_dragging = true;
        if (s_dragging) {
            int dy = s_tly - y, dx = s_tlx - x;
            if (abs(dy) >= 4 || abs(dx) >= 4) {
                if (abs(dx) > abs(dy) * 2)
                    wheel(dx, true);
                else
                    wheel(dy, false);
                s_tlx = x;
                s_tly = y;
            }
        } else if (!s_long_done && now - s_t0 > LONG_PRESS_MS) {
            s_long_done = true;              /* long press: right click (context menu) */
            push(NSFB_EVENT_KEY_DOWN, NSFB_KEY_MOUSE_3, 0);
            push(NSFB_EVENT_KEY_UP, NSFB_KEY_MOUSE_3, 0);
        }
    } else if (s_touching) {
        s_touching = false;
        if (!s_dragging && !s_long_done) {
            move_to(s_t0x, s_t0y);
            key(NSFB_KEY_MOUSE_1);
        }
    }
}

static void poll_mouse(nsfb_t *nsfb)
{
    papp_mouse_t m;
    if (!papp_input_mouse(&m) || !m.connected)
        return;
    static uint8_t held;
    if (m.dx || m.dy) {
        cursor_show(nsfb, true);
        int x = s_px + m.dx, y = s_py + m.dy;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x >= nsfb->width) x = nsfb->width - 1;
        if (y >= nsfb->height) y = nsfb->height - 1;
        move_to(x, y);
    }
    static const struct { uint8_t bit; int code; } map[] = {
        { PAPP_MOUSE_LEFT, NSFB_KEY_MOUSE_1 }, { PAPP_MOUSE_RIGHT, NSFB_KEY_MOUSE_3 },
        { PAPP_MOUSE_MIDDLE, NSFB_KEY_MOUSE_2 } };
    for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        bool now = m.buttons & map[i].bit, was = held & map[i].bit;
        if ((m.clicks & map[i].bit) && was == now && !now) {   /* short click between two polls */
            key(map[i].code);
        } else if (now && !was) {
            push(NSFB_EVENT_KEY_DOWN, map[i].code, 0);
        } else if (!now && was) {
            push(NSFB_EVENT_KEY_UP, map[i].code, 0);
        }
    }
    held = m.buttons;
    if ((m.clicks & PAPP_MOUSE_BACK) && nsfb_papp_hook) nsfb_papp_hook(NSFB_PAPP_BACK);
    if ((m.clicks & PAPP_MOUSE_FORWARD) && nsfb_papp_hook) nsfb_papp_hook(NSFB_PAPP_FORWARD);
    if (m.wheel) wheel(-m.wheel * 60, false);
    if (m.hwheel) wheel(m.hwheel * 60, true);
}

static void poll_keys(void)
{
    papp_input_event_t ev;
    static uint16_t mods;
    while (papp_input_poll_event(&ev)) {
        if (ev.type == PAPP_EV_KEY_DOWN || ev.type == PAPP_EV_KEY_UP) {
            /* Shift / Ctrl come as the event's modifier bits (not always as key events of
             * their own, e.g. typed text): NetSurf's frontend tracks them by key events */
            static const struct { uint16_t bits; int key; } mk[] = {
                { PAPP_MOD_LSHIFT | PAPP_MOD_RSHIFT, NSFB_KEY_LSHIFT },
                { PAPP_MOD_LCTRL | PAPP_MOD_RCTRL, NSFB_KEY_LCTRL },
            };
            for (unsigned i = 0; i < sizeof(mk) / sizeof(mk[0]); i++) {
                bool was = mods & mk[i].bits, is = ev.mods & mk[i].bits;
                if (was != is)
                    push(is ? NSFB_EVENT_KEY_DOWN : NSFB_EVENT_KEY_UP, mk[i].key, 0);
            }
            mods = ev.mods;
            int k = hid_to_nsfb(ev.code);
            if (k != NSFB_KEY_UNKNOWN)
                push(ev.type == PAPP_EV_KEY_DOWN ? NSFB_EVENT_KEY_DOWN : NSFB_EVENT_KEY_UP, k, 0);
        }
    }
}

static void poll_pad(nsfb_t *nsfb)
{
    papp_gamepad_t g;
    uint32_t b = 0;
    int ax = 0, ay = 0;
    if (papp_input_gamepad(0, &g)) {
        b = g.buttons;
        ax = g.lx;
        ay = g.ly;
    }
    uint32_t pressed = b & ~s_pad_prev, released = s_pad_prev & ~b;
    int64_t now = papp_time_us() / 1000;
    int dt = (int)(now - s_pad_last);
    s_pad_last = now;
    if (dt > 100) dt = 100;

    /* pointer: d-pad accelerates, the stick is proportional */
    int vx = 0, vy = 0;
    if (b & PAPP_BTN_LEFT) vx = -1;
    if (b & PAPP_BTN_RIGHT) vx = 1;
    if (b & PAPP_BTN_UP) vy = -1;
    if (b & PAPP_BTN_DOWN) vy = 1;
    if (vx || vy) {
        s_pad_speed = s_pad_speed < 900 ? s_pad_speed + dt * 2 : 900;   /* px/s */
        vx *= s_pad_speed;
        vy *= s_pad_speed;
    } else {
        s_pad_speed = 150;
        if (ax > 6000 || ax < -6000) vx = ax / 32;
        if (ay > 6000 || ay < -6000) vy = ay / 32;
    }
    if (vx || vy) {
        cursor_show(nsfb, true);
        int x = s_px + vx * dt / 1000, y = s_py + vy * dt / 1000;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x >= nsfb->width) x = nsfb->width - 1;
        if (y >= nsfb->height) y = nsfb->height - 1;
        if (x != s_px || y != s_py)
            move_to(x, y);
    }
    /* right stick scrolls */
    if (papp_input_gamepad(0, &g)) {
        int ry = g.ry;
        if (ry > 6000 || ry < -6000) {
            s_scroll_acc += ry / 40 * dt / 100;
            if (abs(s_scroll_acc) >= 8) {
                wheel(s_scroll_acc, false);
                s_scroll_acc = 0;
            }
        }
    }
    if (pressed & PAPP_BTN_A) { cursor_show(nsfb, true); push(NSFB_EVENT_KEY_DOWN, NSFB_KEY_MOUSE_1, 0); }
    if (released & PAPP_BTN_A) push(NSFB_EVENT_KEY_UP, NSFB_KEY_MOUSE_1, 0);
    if (pressed & PAPP_BTN_L1) wheel(-(nsfb->height * 3 / 4), false);
    if (pressed & PAPP_BTN_R1) wheel(nsfb->height * 3 / 4, false);
    if (nsfb_papp_hook) {
        if (pressed & PAPP_BTN_B) nsfb_papp_hook(NSFB_PAPP_BACK);
        if (pressed & PAPP_BTN_X) nsfb_papp_hook(NSFB_PAPP_RELOAD);
        if (pressed & PAPP_BTN_Y) nsfb_papp_hook(NSFB_PAPP_KEYBOARD);
        if (pressed & PAPP_BTN_START) nsfb_papp_hook(NSFB_PAPP_ADDRESS);
        if (pressed & PAPP_BTN_SELECT) nsfb_papp_hook(NSFB_PAPP_MENU);
    }
    s_pad_prev = b;
}

/* ── surface routines ── */
static int papp_defaults(nsfb_t *nsfb)
{
    papp_disp_info_t di;
    if (!papp_disp_info(&di))
        return -1;
    nsfb->width = di.width;
    nsfb->height = di.height;
    nsfb->format = NSFB_FMT_RGB565;
    select_plotters(nsfb);
    return 0;
}

static int papp_initialise(nsfb_t *nsfb)
{
    papp_surface_cfg_t cfg = {
        .width = nsfb->width, .height = nsfb->height, .format = PAPP_PIXFMT_RGB565,
        .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 1,
    };
    if (nsfb->format != NSFB_FMT_RGB565)
        return -1;
    s_surf = papp_disp_surface_create(&cfg);
    if (!s_surf)
        return -1;
    int stride;
    nsfb->ptr = papp_disp_lock(s_surf, &stride);
    nsfb->linelen = stride * 2;
    memset(nsfb->ptr, 0xff, (size_t)nsfb->linelen * nsfb->height);
    s_px = nsfb->width / 2;
    s_py = nsfb->height / 2;
    s_pad_last = papp_time_us() / 1000;
    return 0;
}

static int papp_geometry(nsfb_t *nsfb, int width, int height, enum nsfb_format_e format)
{
    if (s_surf)
        return -1;              /* fixed once created */
    if (width > 0) nsfb->width = width;
    if (height > 0) nsfb->height = height;
    if (format != NSFB_FMT_ANY) nsfb->format = format;
    select_plotters(nsfb);
    return 0;
}

static int papp_finalise(nsfb_t *nsfb)
{
    if (s_surf) {
        papp_disp_surface_destroy(s_surf);
        s_surf = NULL;
    }
    nsfb->ptr = NULL;
    return 0;
}

static bool papp_input(nsfb_t *nsfb, nsfb_event_t *event, int timeout)
{
    int64_t until = papp_time_us() / 1000 + (timeout < 0 ? 1000000 : timeout);
    for (;;) {
        present(nsfb);
        if (s_qhead == s_qtail) {
            if (papp_exit_requested()) {
                push(NSFB_EVENT_CONTROL, NSFB_CONTROL_QUIT, 0);
            } else {
                poll_touch(nsfb);
                poll_mouse(nsfb);
                poll_keys();
                poll_pad(nsfb);
            }
        }
        if (s_qhead != s_qtail) {
            *event = s_q[s_qhead];
            s_qhead = (s_qhead + 1) % EVQ;
            return true;
        }
        int64_t now = papp_time_us() / 1000;
        if (now >= until) {
            event->type = NSFB_EVENT_CONTROL;
            event->value.controlcode = NSFB_CONTROL_TIMEOUT;
            return true;
        }
        int wait = (int)(until - now);
        papp_delay_ms(wait < 10 ? wait : 10);
    }
}

static int papp_claim(nsfb_t *nsfb, nsfb_bbox_t *box)
{
    struct nsfb_cursor_s *c = nsfb->cursor;
    if (c && c->plotted && nsfb_plot_bbox_intersect(box, &c->loc))
        nsfb_cursor_clear(nsfb, c);
    return 0;
}

static int papp_cursor(nsfb_t *nsfb, struct nsfb_cursor_s *c)
{
    if (!c || !c->plotted)
        return true;
    nsfb_bbox_t shifted = c->loc, area;
    shifted.x0 -= c->hotspot_x;
    shifted.y0 -= c->hotspot_y;
    shifted.x1 -= c->hotspot_x;
    shifted.y1 -= c->hotspot_y;
    nsfb_plot_add_rect(&c->savloc, &shifted, &area);
    nsfb_cursor_clear(nsfb, c);
    if (s_cursor_on)
        nsfb_cursor_plot(nsfb, c);
    nsfb_bbox_t fb = { 0, 0, nsfb->width, nsfb->height };
    nsfb_plot_clip(&fb, &area);
    add_dirty(&area);
    return true;
}

static int papp_update(nsfb_t *nsfb, nsfb_bbox_t *box)
{
    struct nsfb_cursor_s *c = nsfb->cursor;
    if (s_cursor_on && c && !c->plotted)
        nsfb_cursor_plot(nsfb, c);
    add_dirty(box);
    return 0;
}

const nsfb_surface_rtns_t papp_rtns = {
    .defaults = papp_defaults,
    .initialise = papp_initialise,
    .finalise = papp_finalise,
    .input = papp_input,
    .claim = papp_claim,
    .update = papp_update,
    .cursor = papp_cursor,
    .geometry = papp_geometry,
};

NSFB_SURFACE_DEF(papp, NSFB_SURFACE_LINUX, &papp_rtns)
