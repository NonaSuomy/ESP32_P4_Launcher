/*
 * Template: tool — one screen, tabs across the top, controls down the left, result on the right.
 *
 * Copy this folder, rename it, change APP_ID/APP_NAME and the conversions, and you have an app:
 *
 *   cp -r papp-sdk/templates/tool apps/my-tool
 *   python apps/my-tool/build.py          -> build/apps/my-tool/my-tool.papp
 *
 * What it shows, and why each piece is here:
 *   - ui_bar()       the shared title bar: 64 px of tabs, a status line under it, a close button
 *   - ui_slider()    a DRAG target: the kit reads the finger and ui_slider_value() turns x into a value
 *   - ui_toggle()    a tap target that holds a bool
 *   - ui_button()    a tap target with a label
 *   - ui_progress()  a value drawn as a bar, no interaction
 *   - ui_text_*()    text at three sizes, positioned from the palette in ui_theme
 *
 * Every interactive element registers a touch id through the kit; act() receives it. Pad input is
 * read in the main loop. Both paths call the same state changes, so nothing can drift between them.
 */
#include <stdio.h>
#include <string.h>
#include "papp/ui.h"

#define APP_ID   "template.tool"
#define APP_NAME "Tool template"

PAPP_MANIFEST(.id = APP_ID, .name = APP_NAME, .version = PAPP_APP_VERSION, .main_stack = 16384);

#ifdef TEMPLATE_SHOT
/* Capture the first frame to /sd/shot.bin (build with -DTEMPLATE_SHOT) for screenshots on a PC. */
static void shot_dump(void)
{
    int stride = 0;
    const uint16_t *px = ui_pixels(&stride);
    FILE *f = px ? fopen("/sd/shot.bin", "wb") : NULL;
    if (!f) return;
    int hdr[3] = { UI_W, UI_H, stride };
    fwrite(hdr, sizeof hdr, 1, f);
    for (int y = 0; y < UI_H; y++) fwrite(px + (size_t)y * stride, 2, (size_t)UI_W, f);
    fclose(f);
}
#else
#define shot_dump() ((void)0)
#endif

enum { T_LENGTH, T_MASS, T_TEMP, T_COUNT };
static const char *const k_tabs[T_COUNT] = { "Length", "Mass", "Temp" };

enum { ID_SLIDER = 1, ID_SWAP, ID_RESET };

/* Layout: the bar owns y 0..103, so content starts at 112. */
#define BAR_H     64
#define CONTENT_Y 112
#define LEFT_X    40
#define LEFT_W    360
#define RIGHT_X   440
#define RIGHT_W   320
#define SLIDER_Y  190
#define TOGGLE_Y  250
#define BUTTON_Y  310
#define MAX_VALUE 100

static int  s_tab;
static int  s_value = 42;
static bool s_swap;                 /* false: left column unit -> right, true: the other way */
static bool s_quit;

/* ── State ─────────────────────────────────────────────────────────────── */

static void set_tab(int t)
{
    if (t < 0 || t >= T_COUNT) return;
    s_tab = t;
    s_swap = false;
}

static void reset(void)
{
    s_value = 42;
    s_swap = false;
}

/* The conversion the whole screen demonstrates. Replace these three lines with your own. */
static void convert(const char *unit_a, const char *unit_b, float a, float b,
                    const char **left_unit, const char **right_unit)
{
    if (!s_swap) *left_unit = unit_a, *right_unit = unit_b;
    else         *left_unit = unit_b, *right_unit = unit_a;
}

/* ── Input ─────────────────────────────────────────────────────────────── */

static void act(int id, int x)
{
    if (id == UI_ID_CLOSE) { s_quit = true; return; }
    if (id >= UI_ID_TAB && id < UI_ID_TAB + T_COUNT) { set_tab(id - UI_ID_TAB); return; }

    switch (id) {
    case ID_SLIDER: s_value = ui_slider_value(LEFT_X, LEFT_W, MAX_VALUE, x); break;
    case ID_SWAP:   s_swap = !s_swap; break;
    case ID_RESET:  reset(); break;
    default: break;
    }
}

/* ── Drawing ───────────────────────────────────────────────────────────── */

static void draw(papp_surface_t *s)
{
    char buf[64];

    ui_begin(s);
    ui_bar(APP_NAME, k_tabs, T_COUNT, s_tab, "up/down: value   A: swap   Y: reset", UI_C_GREEN, false);

    /* The value, at the largest face the kit has, and its unit. */
    int v = s_value;
    float a = (float)v, b;
    const char *ua, *ub;
    switch (s_tab) {
    case T_LENGTH: b = a / 2.54f;                 convert("cm", "in", a, b, &ua, &ub); break;
    case T_MASS:   b = a / 0.45359237f;           convert("kg", "lb", a, b, &ua, &ub); break;
    default:       b = a * 9.0f / 5.0f + 32.0f;   convert("C", "F", a, b, &ua, &ub);         break;
    }

    snprintf(buf, sizeof buf, "%d %s", v, ua);
    ui_text_l(ui_large, LEFT_X, CONTENT_Y + 30, buf, UI_C_TEXT);

    ui_slider(LEFT_X, SLIDER_Y, LEFT_W, s_value, MAX_VALUE, UI_C_BLUE, ID_SLIDER);
    snprintf(buf, sizeof buf, "%d / %d", s_value, MAX_VALUE);
    ui_text_l(ui_small, LEFT_X, SLIDER_Y + 46, buf, UI_C_DIM);

    ui_toggle(LEFT_X, TOGGLE_Y, s_swap, ID_SWAP);
    ui_text_l(ui_med, LEFT_X + 76, TOGGLE_Y + 16, "Swap units", UI_C_TEXT);

    ui_button(LEFT_X, BUTTON_Y, 200, 52, "Reset", UI_C_RAISED, ID_RESET);

    /* Right panel: the result, a bar, and where the value sits in the range. */
    ui_rrect(RIGHT_X, CONTENT_Y, RIGHT_W, 300, 12, UI_C_PANEL);
    ui_text_l(ui_small, RIGHT_X + 24, CONTENT_Y + 34, "Result", UI_C_DIM);
    snprintf(buf, sizeof buf, "%.2f %s", (double)b, ub);
    ui_text_l(ui_large, RIGHT_X + 24, CONTENT_Y + 96, buf, UI_C_GREEN);

    ui_progress(RIGHT_X + 24, CONTENT_Y + 150, RIGHT_W - 48, 14, s_value, MAX_VALUE, UI_C_GREEN, UI_C_RAISED);
    snprintf(buf, sizeof buf, "%d%% of range", s_value * 100 / MAX_VALUE);
    ui_text_l(ui_small, RIGHT_X + 24, CONTENT_Y + 200, buf, UI_C_FAINT);

    ui_text_l(ui_small, RIGHT_X + 24, CONTENT_Y + 250,
              s_swap ? "right column is the input" : "left column is the input", UI_C_FAINT);

    ui_end(s);
}

/* ── Main ──────────────────────────────────────────────────────────────── */

int main(void)
{
    papp_surface_t *s = ui_open();
    if (!s) return 1;

#ifdef TEMPLATE_SHOT
    bool shot_done = false;
#endif
    uint32_t prev = 0;
    while (!papp_exit_requested() && !s_quit) {
        papp_gamepad_t gp = { 0 };
        papp_input_gamepad(0, &gp);
        uint32_t pressed = gp.buttons & ~prev;
        prev = gp.buttons;

        if (pressed & PAPP_BTN_START)   s_quit = true;
        if (pressed & PAPP_BTN_L1)      set_tab((s_tab + T_COUNT - 1) % T_COUNT);
        if (pressed & PAPP_BTN_R1)      set_tab((s_tab + 1) % T_COUNT);
        if (pressed & PAPP_BTN_LEFT)    s_value = s_value > 0 ? s_value - 1 : 0;
        if (pressed & PAPP_BTN_RIGHT)   s_value = s_value < MAX_VALUE ? s_value + 1 : MAX_VALUE;
        if (pressed & PAPP_BTN_DOWN)    s_value = s_value >= 10 ? s_value - 10 : 0;
        if (pressed & PAPP_BTN_UP)      s_value = s_value <= MAX_VALUE - 10 ? s_value + 10 : MAX_VALUE;
        if (pressed & PAPP_BTN_A)       s_swap = !s_swap;
        if (pressed & PAPP_BTN_Y)       reset();

        ui_touch(s, act);
        draw(s);

#ifdef TEMPLATE_SHOT
        if (!shot_done) { shot_dump(); shot_done = true; s_quit = true; }
#endif
    }

    papp_disp_surface_destroy(s);
    return 0;
}
