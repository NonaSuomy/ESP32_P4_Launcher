/* edu_kit.c: the remote's shared state and its Control screen (see edu_kit.h) */
#include "edu_kit.h"
#include <stdio.h>

/* ── The remote ────────────────────────────────────────────────────────── */

remote_t remote = { .mode = 0, .level = 50, .led = 0, .msg = "Hello from the P4" };
const char *const remote_mode_name[3] = { "Idle", "Run", "Test" };

enum { R_MODE = 220, R_SLIDER = 223, R_MINUS, R_PLUS, R_LED };
#define SL_X 64
#define SL_W 252
#define SL_Y 268

void remote_changed(int what, const char *who)
{
    if (!what) return;
    remote.rev++;
    if (who) snprintf(remote.source, sizeof(remote.source), "Last change: %s", who);
}

void remote_draw(const char *hint)
{
    char b[24];
    ui_rrect(20, 112, 372, 352, 18, C_PANEL);
    ui_text_l(ui_small, 44, 140, "MODE", C_FAINT);
    for (int i = 0; i < 3; i++) {
        int x = 44 + i * 112;
        bool on = remote.mode == i;
        ui_rrect(x, 158, 104, 48, 24, ui_pressed_color(R_MODE + i, on ? C_BLUE : C_RAISED));
        ui_text_c(ui_med, x + 52, 182, remote_mode_name[i], on ? C_TEXT : C_DIM);
        ui_hit(x, 152, 104, 60, R_MODE + i, UI_TAP);
    }

    ui_text_l(ui_small, 44, 236, "LEVEL", C_FAINT);
    snprintf(b, sizeof(b), "%d", remote.level);
    ui_text_r(ui_med, 368, 236, b, C_TEXT);
    ui_disc(40, SL_Y, 18, ui_pressed_color(R_MINUS, C_RAISED), 255);
    ui_line(32, SL_Y, 48, SL_Y, 3, C_TEXT);
    ui_hit(16, SL_Y - 26, 44, 52, R_MINUS, UI_REPEAT);
    ui_disc(340, SL_Y, 18, ui_pressed_color(R_PLUS, C_RAISED), 255);
    ui_line(332, SL_Y, 348, SL_Y, 3, C_TEXT);
    ui_line(340, SL_Y - 8, 340, SL_Y + 8, 3, C_TEXT);
    ui_hit(320, SL_Y - 26, 44, 52, R_PLUS, UI_REPEAT);
    int kx = SL_X + SL_W * remote.level / 100;
    ui_rrect(SL_X, SL_Y - 5, SL_W, 10, 5, C_BORDER);
    if (kx > SL_X) ui_rrect(SL_X, SL_Y - 5, kx - SL_X + 5, 10, 5, C_BLUE);
    ui_disc(kx, SL_Y, 13, C_TEXT, 255);
    ui_hit(SL_X - 8, SL_Y - 26, SL_W + 16, 52, R_SLIDER, UI_DRAG);

    ui_text_l(ui_small, 44, 330, "LED", C_FAINT);
    ui_text_l(ui_med, 44, 366, remote.led ? "On" : "Off", C_TEXT);
    ui_toggle(290, 349, remote.led, R_LED);

    ui_text_l(ui_small, 44, 428, remote.source[0] ? remote.source : hint, C_FAINT);

    /* the LED and the message */
    ui_rrect(408, 112, 372, 352, 18, C_PANEL);
    float cx = 594, cy = 214;
    uint16_t lc = remote.mode == 2 ? C_ORANGE : C_GREEN;
    if (remote.led) {
        int glow = 60 + remote.level * 150 / 100;
        for (int r = 70; r > 44; r -= 4) ui_disc(cx, cy, r, lc, glow * (70 - r) / 40);
        ui_disc(cx, cy, 44, ui_mix(C_RAISED, lc, 80 + remote.level * 176 / 100), 255);
    } else {
        ui_disc(cx, cy, 44, C_RAISED, 255);
    }
    ui_disc(cx - 14, cy - 14, 10, C_TEXT, remote.led ? 120 : 30);
    snprintf(b, sizeof(b), "%s  %d%%", remote_mode_name[remote.mode], remote.level);
    ui_text_c(ui_small, (int)cx, 300, b, C_DIM);

    ui_text_l(ui_small, 432, 340, "MESSAGE", C_FAINT);
    ui_rrect(428, 356, 332, 92, 12, C_RAISED);
    ui_text_wrap(ui_med, 444, 364, 300, remote.msg[0] ? remote.msg : " ", C_TEXT, 2);
}

static int set_level(int v)
{
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    if (v == remote.level) return 0;
    remote.level = (uint8_t)v;
    return REMOTE_LEVEL;
}

int remote_act(int id, int x)
{
    int what = 0;
    if (id >= R_MODE && id < R_MODE + 3) {
        remote.mode = (uint8_t)(id - R_MODE);
        what = REMOTE_MODE;
    } else if (id == R_MINUS) what = set_level(remote.level - 1);
    else if (id == R_PLUS) what = set_level(remote.level + 1);
    else if (id == R_SLIDER) what = set_level((x - SL_X) * 100 / SL_W);
    else if (id == R_LED) {
        remote.led = !remote.led;
        what = REMOTE_LED;
    }
    remote_changed(what, "screen");
    return what;
}

int remote_pad(uint32_t press)
{
    int what = 0;
    if (press & PAPP_BTN_UP) { remote.mode = (uint8_t)((remote.mode + 2) % 3); what |= REMOTE_MODE; }
    if (press & PAPP_BTN_DOWN) { remote.mode = (uint8_t)((remote.mode + 1) % 3); what |= REMOTE_MODE; }
    if (press & PAPP_BTN_LEFT) what |= set_level(remote.level - 5);
    if (press & PAPP_BTN_RIGHT) what |= set_level(remote.level + 5);
    if (press & PAPP_BTN_A) { remote.led = !remote.led; what |= REMOTE_LED; }
    remote_changed(what, "pad");
    return what;
}
