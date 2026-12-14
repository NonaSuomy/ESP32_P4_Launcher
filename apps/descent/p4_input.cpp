/*
 * Input for ChocolateDescent on the ESP32-P4 Launcher (MIT License).
 * A USB keyboard works as on a PC. The gamepad is turned into the keys of Descent's
 * default keyboard layout, so menus and the cockpit both work without setup:
 *
 *   in the game                         in menus
 *   D-pad / left stick  pitch + turn    move
 *   right stick         slide           -
 *   A    fire primary   (Ctrl)          select (Enter)
 *   B    fire secondary (Space)         back (Esc)
 *   X    next primary weapon            -
 *   Y    next secondary weapon          -
 *   R1 / L1  forward / reverse (A / Z)  -
 *   R2 / L2  bank right / left (E / Q)  -
 *   L3   flare (F)   R3  bomb (B)       -
 *   Start  game menu (Esc)              select (Enter)
 *   Select automap (Tab)                back (Esc)
 *
 * A key belongs to the button that pressed it until that button is released, so a
 * button held while a menu opens or closes never turns into another key half way.
 */
#include <string.h>
#include "papp/papp.h"
#include "p4_glue.h"

#include "platform/key.h"
#include "platform/mouse.h"
#include "platform/joy.h"
#include "main_d1/inferno.h"
#include "main_d1/weapon.h"

int p4_menu_depth = 0;

/* HID usage -> Descent (PC set 1) scancode; 0 = none */
static const uint8_t hid_to_key[128] = {
    0, 0, 0, 0,
    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
    KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
    KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0,                 /* 30..39 */
    KEY_ENTER, KEY_ESC, KEY_BACKSP, KEY_TAB, KEY_SPACEBAR, KEY_MINUS, KEY_EQUAL,          /* 40..46 */
    KEY_LBRACKET, KEY_RBRACKET, KEY_SLASH, 0, KEY_SEMICOL, KEY_RAPOSTRO, KEY_LAPOSTRO,    /* 47..53 */
    KEY_COMMA, KEY_PERIOD, KEY_DIVIDE, KEY_CAPSLOCK,                                      /* 54..57 */
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
    KEY_PRINT_SCREEN, KEY_SCROLLOCK, KEY_PAUSE, KEY_INSERT, KEY_HOME, KEY_PAGEUP,         /* 70..75 */
    KEY_DELETE, KEY_END, KEY_PAGEDOWN, KEY_RIGHT, KEY_LEFT, KEY_DOWN, KEY_UP,             /* 76..82 */
    KEY_NUMLOCK, KEY_PADDIVIDE, KEY_PADMULTIPLY, KEY_PADMINUS, KEY_PADPLUS, KEY_PADENTER, /* 83..88 */
    KEY_PAD1, KEY_PAD2, KEY_PAD3, KEY_PAD4, KEY_PAD5, KEY_PAD6, KEY_PAD7, KEY_PAD8, KEY_PAD9,
    KEY_PAD0, KEY_PADPERIOD,                                                              /* 98..99 */
};

static const uint8_t mod_keys[8] = { KEY_LCTRL, KEY_LSHIFT, KEY_LALT, KEY_LCMD,
                                     KEY_RCTRL, KEY_RSHIFT, KEY_RALT, KEY_RCMD };

static uint16_t s_prev_mods;

/* Every key pressed on behalf of the pad, with how many pad sources hold it */
static uint8_t s_pad_hold[256];

static void pad_key(int key, bool down)
{
    if (!key) return;
    if (down) {
        if (s_pad_hold[key]++ == 0) KeyPressed(key);
    } else if (s_pad_hold[key]) {
        if (--s_pad_hold[key] == 0) KeyReleased(key);
    }
}

static bool in_menu(void)
{
    return p4_menu_depth > 0 || Function_mode != FMODE_GAME;
}

/* Weapon cycling: the number key of the next weapon the player has */
static int next_weapon_key(bool secondary)
{
    int cur = secondary ? Secondary_weapon : Primary_weapon;
    for (int i = 1; i <= MAX_PRIMARY_WEAPONS; i++) {
        int w = (cur + i) % MAX_PRIMARY_WEAPONS;
        if ((player_has_weapon(w, secondary) & HAS_ALL) == HAS_ALL) {
            if (!secondary) return KEY_1 + w;
            return w == 4 ? KEY_0 : KEY_6 + w;
        }
    }
    return 0;
}

/* Buttons: index = PAPP_BTN_* bit, the key(s) each holds while down */
#define NBTN 20
static uint8_t s_btn_keys[NBTN][2];

static void button_down(int bit)
{
    bool menu = in_menu();
    uint8_t k0 = 0, k1 = 0;
    switch (1u << bit) {
    case PAPP_BTN_A:      k0 = menu ? KEY_ENTER : KEY_LCTRL; break;
    case PAPP_BTN_B:      k0 = menu ? KEY_ESC : KEY_SPACEBAR; break;
    case PAPP_BTN_X:      if (!menu) k0 = next_weapon_key(false); break;
    case PAPP_BTN_Y:      if (!menu) k0 = next_weapon_key(true); break;
    case PAPP_BTN_R1:     k0 = KEY_A; break;
    case PAPP_BTN_L1:     k0 = KEY_Z; break;
    case PAPP_BTN_R2:     k0 = KEY_E; break;
    case PAPP_BTN_L2:     k0 = KEY_Q; break;
    case PAPP_BTN_L3:     k0 = KEY_F; break;
    case PAPP_BTN_R3:     k0 = KEY_B; break;
    case PAPP_BTN_START:  k0 = menu ? KEY_ENTER : KEY_ESC; break;
    case PAPP_BTN_SELECT: k0 = menu ? KEY_ESC : KEY_TAB; break;
    case PAPP_BTN_UP:     k0 = KEY_UP; break;
    case PAPP_BTN_DOWN:   k0 = KEY_DOWN; break;
    case PAPP_BTN_LEFT:   k0 = KEY_LEFT; break;
    case PAPP_BTN_RIGHT:  k0 = KEY_RIGHT; break;
    default: break;
    }
    s_btn_keys[bit][0] = k0;
    s_btn_keys[bit][1] = k1;
    pad_key(k0, true);
    pad_key(k1, true);
}

static void button_up(int bit)
{
    pad_key(s_btn_keys[bit][0], false);
    pad_key(s_btn_keys[bit][1], false);
    s_btn_keys[bit][0] = s_btn_keys[bit][1] = 0;
}

/* Sticks: virtual direction keys with hysteresis */
enum { ST_LU, ST_LD, ST_LL, ST_LR, ST_RU, ST_RD, ST_RL, ST_RR, ST_N };
static const uint8_t stick_keys[ST_N] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
                                          KEY_PADMINUS, KEY_PADPLUS, KEY_PAD1, KEY_PAD3 };
static uint8_t s_stick_key[ST_N];

static void stick_dir(int idx, int v)            /* v > 0 = towards that direction */
{
    bool on = s_stick_key[idx] != 0;
    bool want = on ? v > 9000 : v > 16000;
    if (want == on) return;
    if (want) {
        int key = stick_keys[idx];
        if (idx >= ST_RU && in_menu()) key = 0;   /* right stick: game only */
        if (!key) return;
        s_stick_key[idx] = (uint8_t)key;
        pad_key(key, true);
    } else {
        pad_key(s_stick_key[idx], false);
        s_stick_key[idx] = 0;
    }
}

static uint32_t s_prev_buttons;

void p4_poll_input(void)
{
    papp_input_event_t ev;
    while (papp_input_poll_event(&ev)) {
        if (ev.type == PAPP_EV_KEY_DOWN || ev.type == PAPP_EV_KEY_UP) {
            int k = ev.code < 128 ? hid_to_key[ev.code] : 0;
            if (k) {
                if (ev.type == PAPP_EV_KEY_DOWN) KeyPressed(k);
                else KeyReleased(k);
            }
        }
    }
    uint16_t mods = papp_input_modifiers();
    uint16_t changed = mods ^ s_prev_mods;
    for (int i = 0; i < 8; i++)
        if (changed & (1u << i)) {
            if (mods & (1u << i)) KeyPressed(mod_keys[i]);
            else KeyReleased(mod_keys[i]);
        }
    s_prev_mods = mods;

    papp_gamepad_t pad;
    memset(&pad, 0, sizeof(pad));
    papp_input_gamepad(0, &pad);
    uint32_t b = pad.buttons & ~PAPP_BTN_HOME;
    uint32_t diff = b ^ s_prev_buttons;
    for (int bit = 0; bit < NBTN; bit++)
        if (diff & (1u << bit)) {
            if (b & (1u << bit)) button_down(bit);
            else button_up(bit);
        }
    s_prev_buttons = b;

    stick_dir(ST_LU, -pad.ly);
    stick_dir(ST_LD, pad.ly);
    stick_dir(ST_LL, -pad.lx);
    stick_dir(ST_LR, pad.lx);
    stick_dir(ST_RU, -pad.ry);
    stick_dir(ST_RD, pad.ry);
    stick_dir(ST_RL, -pad.rx);
    stick_dir(ST_RR, pad.rx);
}

/* ── Mouse / joystick: none on the board (the pad becomes keys) ─────────── */
void mouse_get_pos(int *x, int *y) { *x = *y = 0; }
void mouse_get_delta(int *dx, int *dy) { *dx = *dy = 0; }
int mouse_get_btns(void) { return 0; }
void mouse_set_pos(int x, int y) { (void)x; (void)y; }
void I_MouseHandler(uint32_t button, dbool down) { (void)button; (void)down; }

void I_InitSDLJoysticks(void) {}
void I_JoystickHandler(void) {}
void I_ControllerHandler(void) {}
