/*
 * hello-ui — a starting point for a PAPP that uses papp/ui.h.
 *
 * Shows the kit in one screen: a title, a button that counts taps and raises a toast, a
 * scrolling list with a selection, wrapped text and a progress bar. Copy this folder,
 * change the id and name, and build.
 *
 *   python papp-sdk/templates/hello-ui/build.py   -> build/apps/hello-ui/hello-ui.papp
 */
#include <stdio.h>

#include "papp/papp.h"
#include "papp/ui.h"

PAPP_MANIFEST(.id = "you.hello-ui", .name = "Hello UI", .version = PAPP_APP_VERSION,
              .main_stack = 16384);

static const char *const k_items[] = {
    "Buttons", "Lists", "Text wrap", "Hit testing", "Fonts", "Sprites",
    "Icons", "Pad focus", "Themes", "Progress", "Toasts", "Scrolling",
};
#define N_ITEMS ((int)(sizeof k_items / sizeof k_items[0]))

static int s_sel = 2, s_clicks, s_scroll;

/* Called by ui_touch() when a registered target is tapped. */
static void act(int id, int x)
{
    (void)x;
    if (id == 1) {
        s_clicks++;
        char msg[48];
        snprintf(msg, sizeof msg, "Tapped %d time%s", s_clicks, s_clicks == 1 ? "" : "s");
        ui_toast(msg, 1200);
    } else if (id >= 10 && id < 10 + N_ITEMS) {
        s_sel = id - 10;
    }
}

int main(void)
{
    papp_surface_t *s = ui_open();
    if (!s) return 1;                      /* no display */

    while (!papp_exit_requested()) {
        /* Touch is read before drawing: it acts on the targets the last frame registered. */
        ui_touch(s, act);

        ui_begin(s);                       /* clear to UI_C_BG and forget last frame's targets */

        ui_text_l(ui_large, 40, 70, "Hello UI", UI_C_TEXT);
        char buf[64];
        snprintf(buf, sizeof buf, "taps %d   selected: %s", s_clicks, k_items[s_sel]);
        ui_text_l(ui_small, 40, 106, buf, UI_C_DIM);

        ui_button(40, 132, 240, 56, "Tap me", UI_C_BLUE, 1);

        /* A list draws and hit-tests itself: fill the struct, call it every frame. */
        ui_list_t list = {
            .x = 40, .y = 214, .w = 420, .h = 196,
            .row_h = 44, .count = N_ITEMS, .scroll = s_scroll,
            .selected = s_sel, .base_id = 10,
        };
        ui_list_draw(&list, k_items);

        /* The right column: text that wraps inside a clip, and a bar. */
        ui_text_l(ui_med, 500, 222, "Wrapped text", UI_C_TEXT);
        ui_clip_push(500, 238, 262, 110);
        ui_text_wrap(ui_small, 500, 248, 262,
                     "ui_text_wrap breaks a long line at spaces and returns how many "
                     "lines it used. The clip stops it running past the panel.",
                     UI_C_DIM, 4);
        ui_clip_pop();

        ui_text_l(ui_small, 500, 380, "Progress", UI_C_DIM);
        ui_progress(500, 394, 262, 12, s_sel + 1, N_ITEMS, UI_C_GREEN, UI_C_PANEL);

        ui_text_l(ui_small, 40, 442,
                  "ui_small / ui_med / ui_large - ASCII 32-126, from papp/fonts.", UI_C_FAINT);
        ui_text_r(ui_small, 760, 462, "START: exit", UI_C_FAINT);

        ui_toast_draw();                   /* draws nothing unless a toast is live */

        ui_end(s);
        papp_delay_ms(16);
    }
    return 0;
}
