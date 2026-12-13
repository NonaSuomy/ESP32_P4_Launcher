/*
 * hello-ui — a starting point for a PAPP that uses papp/ui.h.
 *
 * Shows the whole kit in one screen: a title, a button that counts taps, a list with a
 * selection, and wrapped text. Copy this folder, change the id and name, and build.
 *
 *   python build.py        -> build/apps/hello-ui/hello-ui.papp
 */
#include <stdio.h>

#include "papp/papp.h"
#include "papp/ui.h"

PAPP_MANIFEST(.id = "you.hello-ui", .name = "Hello UI", .version = PAPP_APP_VERSION,
              .main_stack = 16384);

static const char *const k_items[] = { "Buttons", "Lists", "Text wrap", "Hit testing", "Fonts" };
#define N_ITEMS ((int)(sizeof k_items / sizeof k_items[0]))

static int s_sel, s_clicks;

/* Called by ui_touch() when a registered target is tapped. */
static void act(int id, int x)
{
    (void)x;
    if (id == 1) s_clicks++;
    else if (id >= 10 && id < 10 + N_ITEMS) s_sel = id - 10;
}

int main(void)
{
    papp_surface_t *s = ui_open();
    if (!s) return 1;                      /* no display */

    while (!papp_exit_requested()) {
        /* Touch is read before drawing: it acts on the targets the last frame registered. */
        ui_touch(s, act);

        ui_begin(s);                       /* clear to UI_C_BG and forget last frame's targets */

        ui_text_l(ui_large, 40, 76, "Hello UI", UI_C_TEXT);
        char buf[64];
        snprintf(buf, sizeof buf, "taps %d   selected: %s", s_clicks, k_items[s_sel]);
        ui_text_l(ui_small, 40, 110, buf, UI_C_DIM);

        ui_button(40, 140, 240, 56, "Tap me", UI_C_BLUE, 1);

        for (int i = 0; i < N_ITEMS; i++) {
            int y = 230 + i * 44;
            ui_rrect(40, y, 720, 38, 8, i == s_sel ? UI_C_RAISED : UI_C_PANEL);
            ui_text_l(ui_med, 60, y + 19, k_items[i], i == s_sel ? UI_C_TEXT : UI_C_DIM);
            ui_hit(40, y, 720, 38, 10 + i, UI_TAP);
        }

        ui_text_l(ui_small, 40, 440,
                  "ui_small / ui_med / ui_large, wrap with ui_text_wrap().", UI_C_FAINT);
        ui_text_r(ui_small, 760, 462, "START: exit", UI_C_FAINT);

        ui_end(s);
        papp_delay_ms(16);
    }
    return 0;
}
