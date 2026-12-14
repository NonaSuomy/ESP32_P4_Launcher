/*
 * Template: list-detail — a scrolling list on the left, the selected item on the right.
 *
 * Copy this folder, rename it, and replace k_items with your data:
 *
 *   cp -r papp-sdk/templates/list-detail apps/my-browser
 *   python apps/my-browser/build.py      -> build/apps/my-browser/my-browser.papp
 *
 * What it shows, and why each piece is here:
 *   - ui_list_t        a viewport that draws only the rows that intersect it, one touch id per row
 *   - ui_list_index()  turns a finger's y into a row, so touch and pad land on the same selection
 *   - ui_list_clamp_scroll()  keeps the viewport inside the content when the selection moves
 *   - ui_text_wrap()   long text in a fixed width, which is what a detail pane needs
 *   - ui_focus_*       pad navigation across a set of rectangles, so up/down and left/right agree
 *
 * The list owns ids LIST_ID_BASE + row; the buttons on the right own their own. act() is the only
 * place state changes, and the main loop feeds it the same ids the pad would.
 */
#include <stdio.h>
#include <string.h>
#include "papp/ui.h"

#define APP_ID   "template.list"
#define APP_NAME "List template"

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

/* ── Content ───────────────────────────────────────────────────────────── */

typedef struct { const char *title; const char *body; } entry_t;

static const entry_t k_items[] = {
    { "Chapter 1",  "The list on the left is a ui_list_t. It draws only the rows that intersect "
                    "its viewport, and registers one touch target per visible row, so a list of "
                    "hundreds costs the same as a list of eight." },
    { "Chapter 2",  "Selection is a single integer. Touch sets it through ui_list_index(), the pad "
                    "moves it by one, and both go through the same clamp so the viewport follows." },
    { "Chapter 3",  "The detail pane wraps text with ui_text_wrap(). A paragraph that runs past the "
                    "pane is broken on word boundaries, and the call returns how many lines it drew." },
    { "Chapter 4",  "The right-hand buttons are ordinary tap targets. Nothing about them depends on "
                    "the list, so this pane can hold anything an app needs." },
    { "Chapter 5",  "Scrolling is pixels, not rows: ui_list_clamp_scroll() keeps the viewport inside "
                    "the content whatever the selection does." },
    { "Chapter 6",  "Long titles are truncated by the row renderer, not by the caller, so the data "
                    "can be as long as it likes." },
    { "Chapter 7",  "A row's height is fixed. That keeps the arithmetic exact and the touch ids "
                    "predictable; variable heights belong in a custom draw." },
    { "Chapter 8",  "Empty state: when the list has no rows, draw your own message above it. The "
                    "detail pane simply shows nothing." },
};
#define N_ITEMS ((int)(sizeof k_items / sizeof k_items[0]))

enum { ID_OPEN = 1, ID_ALL, LIST_ID_BASE = 10 };

#define BAR_H      64
#define LIST_X     24
#define LIST_Y     120
#define LIST_W     300
#define LIST_H     292
#define ROW_H      46

#define PANE_X     352
#define PANE_W     424

static int  s_sel;
static int  s_scroll;
static char s_status[64] = "Select an item";
static bool s_quit;

/* ── Input ─────────────────────────────────────────────────────────────── */

static void select_row(int row)
{
    if (row < 0 || row >= N_ITEMS) return;
    s_sel = row;
    snprintf(s_status, sizeof s_status, "%s selected", k_items[row].title);
}

static void act(int id, int x)
{
    (void)x;
    if (id == UI_ID_CLOSE) { s_quit = true; return; }
    if (id >= LIST_ID_BASE && id < LIST_ID_BASE + N_ITEMS) { select_row(id - LIST_ID_BASE); return; }
    if (id == ID_OPEN) snprintf(s_status, sizeof s_status, "Open: %s", k_items[s_sel].title);
    if (id == ID_ALL)  { select_row(0); s_scroll = 0; }
}

/* ── Drawing ───────────────────────────────────────────────────────────── */

static const char *const *rows(void)
{
    static const char *r[N_ITEMS];
    for (int i = 0; i < N_ITEMS; i++) r[i] = k_items[i].title;
    return r;
}

static void draw(papp_surface_t *s)
{
    char buf[64];

    ui_begin(s);
    ui_bar(APP_NAME, NULL, 0, 0, s_status, UI_C_BLUE, false);

    ui_list_t list = { LIST_X, LIST_Y, LIST_W, LIST_H, ROW_H, N_ITEMS, s_scroll, s_sel, LIST_ID_BASE };
    list.scroll = ui_list_clamp_scroll(&list, s_scroll);
    s_scroll = list.scroll;
    ui_list_draw(&list, rows());

    ui_rrect(PANE_X, LIST_Y, PANE_W, LIST_H + 60, 12, UI_C_PANEL);
    ui_text_l(ui_large, PANE_X + 24, LIST_Y + 44, k_items[s_sel].title, UI_C_TEXT);
    ui_text_wrap(ui_med, PANE_X + 24, LIST_Y + 78, PANE_W - 48, k_items[s_sel].body, UI_C_DIM, 6);

    ui_button(PANE_X + 24, LIST_Y + LIST_H + 12, 180, 48, "Open", UI_C_BLUE, ID_OPEN);
    ui_button(PANE_X + 220, LIST_Y + LIST_H + 12, 180, 48, "First", UI_C_RAISED, ID_ALL);

    snprintf(buf, sizeof buf, "%d of %d", s_sel + 1, N_ITEMS);
    ui_text_r(ui_small, PANE_X + PANE_W - 24, LIST_Y + 44, buf, UI_C_FAINT);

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

        if (pressed & (PAPP_BTN_START | PAPP_BTN_X)) s_quit = true;
        if (pressed & PAPP_BTN_UP)   select_row(s_sel > 0 ? s_sel - 1 : 0);
        if (pressed & PAPP_BTN_DOWN) select_row(s_sel < N_ITEMS - 1 ? s_sel + 1 : N_ITEMS - 1);
        if (pressed & PAPP_BTN_A)    snprintf(s_status, sizeof s_status, "Open: %s", k_items[s_sel].title);

        ui_touch(s, act);
        draw(s);

#ifdef TEMPLATE_SHOT
        if (!shot_done) { shot_dump(); shot_done = true; s_quit = true; }
#endif
    }

    papp_disp_surface_destroy(s);
    return 0;
}
