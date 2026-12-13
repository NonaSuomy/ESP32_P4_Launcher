/* Host-side driver for papp/ui.h: one command per line on stdin, key=value on stdout.
 * Built and driven by tests/host/test_ui.py; never runs on the board.
 *
 * Drawing goes into a private 800x480 buffer through ui_target(), so the whole
 * renderer is exercised without a display. Touch input is scripted through
 * papp_disp_touch's stub (see ui_stub.c). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "papp/ui.h"
#include "papp/fonts/ui_fonts_digits.h"
#include "papp/fonts/ui_fonts_latin1.h"

#define BW 800
#define BH 480

extern int64_t ui_test_now_us;
extern int ui_test_touch_down, ui_test_touch_x, ui_test_touch_y;

static uint16_t buf[BW * BH];
static const ui_font_t *font = NULL;
static int s_act = -2;
static ui_focus_t s_focus;
static char s_para_buf[4096];
static ui_flow_t s_flow[24];

static void on_act(int id, int x) { s_act = id; (void)x; }

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = 0;
    return s;
}

static int count_px(uint16_t c)
{
    int n = 0;
    for (int i = 0; i < BW * BH; i++) n += (buf[i] == c);
    return n;
}

static int rightmost_px(uint16_t c)
{
    int best = -1;
    for (int y = 0; y < BH; y++)
        for (int x = 0; x < BW; x++)
            if (buf[y * BW + x] == c && x > best) best = x;
    return best;
}

int main(void)
{
    char line[2048];
    font = ui_med;
    ui_target(buf, BW);
    memset(buf, 0, sizeof buf);

    while (fgets(line, sizeof line, stdin)) {
        char cmd[32];
        int off = 0;
        if (sscanf(line, "%31s%n", cmd, &off) != 1) continue;
        char *rest = trim(line + off);

        if (!strcmp(cmd, "font")) {
            if (!strcmp(rest, "small")) font = ui_small;
            else if (!strcmp(rest, "med")) font = ui_med;
            else if (!strcmp(rest, "large")) font = ui_large;
            else if (!strcmp(rest, "digits")) font = (const ui_font_t *)&F_BIG;
            printf("font=%s\n", rest);

        } else if (!strcmp(cmd, "lineh")) {
            printf("lineh=%d\n", ui_line_h(font));

        } else if (!strcmp(cmd, "width")) {
            printf("width=%d\n", ui_text_w(font, rest));

        } else if (!strcmp(cmd, "wrap")) {
            int w = 0, maxl = 0, n = 0;
            if (sscanf(rest, "%d %d%n", &w, &maxl, &n) != 2) { printf("err=wrap\n"); continue; }
            printf("lines=%d\n", ui_text_wrap(font, 10, 40, w, rest + n, 0xFFFF, maxl));

        } else if (!strcmp(cmd, "mix")) {
            int a, b, t;
            if (sscanf(rest, "%d %d %d", &a, &b, &t) != 3) { printf("err=mix\n"); continue; }
            printf("mix=%d\n", ui_mix((uint16_t)a, (uint16_t)b, t));

        } else if (!strcmp(cmd, "reset")) {
            memset(buf, 0, sizeof buf);
            printf("reset=1\n");

        } else if (!strcmp(cmd, "begin")) {
            papp_surface_t *s = ui_open();
            ui_begin(s);
            ui_target(buf, BW);          /* keep drawing into the test buffer */
            printf("begin=1\n");

        } else if (!strcmp(cmd, "fill")) {
            int x, y, w, h, c;
            if (sscanf(rest, "%d %d %d %d %d", &x, &y, &w, &h, &c) != 5) { printf("err=fill\n"); continue; }
            ui_fill(x, y, w, h, (uint16_t)c);
            printf("fill=1\n");

        } else if (!strcmp(cmd, "textn")) {
            int x, top, xmax, n = 0;
            if (sscanf(rest, "%d %d %d%n", &x, &top, &xmax, &n) != 3) { printf("err=textn\n"); continue; }
            const char *s = rest + n;
            ui_text_n(font, x, top, s, (int)strlen(s), 0xFFFF, xmax);
            printf("textn=%d\n", (int)strlen(s));

        } else if (!strcmp(cmd, "count")) {
            int c = 0;
            if (sscanf(rest, "%d", &c) != 1) { printf("err=count\n"); continue; }
            printf("count=%d\n", count_px((uint16_t)c));

        } else if (!strcmp(cmd, "nonzero")) {
            int n = 0;
            for (int i = 0; i < BW * BH; i++) n += (buf[i] != 0);
            printf("nonzero=%d\n", n);

        } else if (!strcmp(cmd, "topmost_nz")) {
            int best = -1;
            for (int i = 0; i < BW * BH && best < 0; i++)
                if (buf[i]) best = i / BW;
            printf("topmost_nz=%d\n", best);

        } else if (!strcmp(cmd, "rightmost_nz")) {
            int best = -1;
            for (int y = 0; y < BH; y++)
                for (int x = 0; x < BW; x++)
                    if (buf[y * BW + x] && x > best) best = x;
            printf("rightmost_nz=%d\n", best);

        } else if (!strcmp(cmd, "rightmost")) {
            int c = 0;
            if (sscanf(rest, "%d", &c) != 1) { printf("err=rightmost\n"); continue; }
            printf("rightmost=%d\n", rightmost_px((uint16_t)c));

        } else if (!strcmp(cmd, "clip")) {
            int x, y, w, h;
            if (sscanf(rest, "%d %d %d %d", &x, &y, &w, &h) != 4) { printf("err=clip\n"); continue; }
            ui_clip_push(x, y, w, h);
            printf("clip=1\n");

        } else if (!strcmp(cmd, "unclip")) {
            ui_clip_pop();
            printf("unclip=1\n");

        } else if (!strcmp(cmd, "progress")) {
            int x, y, w, h, v, mx, fc, tc;
            if (sscanf(rest, "%d %d %d %d %d %d %d %d", &x, &y, &w, &h, &v, &mx, &fc, &tc) != 8) {
                printf("err=progress\n"); continue;
            }
            ui_progress(x, y, w, h, v, mx, (uint16_t)fc, (uint16_t)tc);
            printf("progress=1\n");

        } else if (!strcmp(cmd, "sliderval")) {
            int x, w, mx, tx;
            if (sscanf(rest, "%d %d %d %d", &x, &w, &mx, &tx) != 4) { printf("err=sliderval\n"); continue; }
            printf("sliderval=%d\n", ui_slider_value(x, w, mx, tx));

        } else if (!strcmp(cmd, "toast")) {
            int hold = 0, n = 0;
            if (sscanf(rest, "%d%n", &hold, &n) != 1) { printf("err=toast\n"); continue; }
            ui_toast(trim(rest + n), hold);
            printf("toast=1\n");

        } else if (!strcmp(cmd, "toastdraw")) {
            printf("drew=%d\n", ui_toast_draw() ? 1 : 0);

        } else if (!strcmp(cmd, "list")) {
            int x, y, w, hh, rh, n, sc, sel, base;
            if (sscanf(rest, "%d %d %d %d %d %d %d %d %d",
                       &x, &y, &w, &hh, &rh, &n, &sc, &sel, &base) != 9) {
                printf("err=list\n"); continue;
            }
            static char labels[64][16];
            static const char *rows[64];
            if (n > 64) n = 64;
            for (int i = 0; i < n; i++) {
                snprintf(labels[i], sizeof labels[i], "row %d", i);
                rows[i] = labels[i];
            }
            ui_list_t l = { x, y, w, hh, rh, n, sc, sel, base };
            ui_list_draw(&l, rows);
            printf("list=%d\n", n);

        } else if (!strcmp(cmd, "listindex")) {
            int x, y, rh, n, sc, ty;
            if (sscanf(rest, "%d %d %d %d %d %d", &x, &y, &rh, &n, &sc, &ty) != 6) {
                printf("err=listindex\n"); continue;
            }
            ui_list_t l = { x, y, 100, 400, rh, n, sc, -1, 1 };
            printf("listindex=%d\n", ui_list_index(&l, ty));

        } else if (!strcmp(cmd, "listclamp")) {
            int n, rh, hh, sc;
            if (sscanf(rest, "%d %d %d %d", &n, &rh, &hh, &sc) != 4) {
                printf("err=listclamp\n"); continue;
            }
            ui_list_t l = { 0, 0, 100, hh, rh, n, 0, -1, 1 };
            printf("listclamp=%d\n", ui_list_clamp_scroll(&l, sc));

        } else if (!strcmp(cmd, "u8next")) {
            char buf[8] = {0};
            int n = 0, hi = 1;
            for (const char *s = rest; *s && n < 7; s++) {
                int v;
                if (*s >= '0' && *s <= '9') v = *s - '0';
                else if (*s >= 'a' && *s <= 'f') v = *s - 'a' + 10;
                else break;
                if (hi) { buf[n] = (char)(v << 4); hi = 0; }
                else { buf[n++] |= (char)v; hi = 1; }
            }
            const char *p = buf;
            int cp = ui_utf8_next(&p);
            printf("cp=%d\nn=%d\n", cp, (int)(p - buf));

        } else if (!strcmp(cmd, "u8map")) {
            int cp;
            if (sscanf(rest, "%d", &cp) != 1) { printf("err=u8map\n"); continue; }
            printf("map=%d\n", ui_utf8_map(cp));

        } else if (!strcmp(cmd, "u8w")) {
            int which;
            const char *txt;
            if (sscanf(rest, "%d", &which) != 1 || !(txt = strchr(rest, ' '))) {
                printf("err=u8w\n"); continue;
            }
            static const ui_font_t *F[8] = { 0 };
            F[0] = ui_small; F[1] = ui_med; F[2] = UI_SMALL_L1; F[3] = UI_MED_L1;
            F[4] = (const ui_font_t *)&F_BIG;
            printf("u8w=%d\n", ui_utf8_w(F[which & 7], txt + 1));

        } else if (!strcmp(cmd, "u8draw")) {
            int which;
            const char *txt;
            if (sscanf(rest, "%d", &which) != 1 || !(txt = strchr(rest, ' '))) {
                printf("err=u8draw\n"); continue;
            }
            static const ui_font_t *F[4] = { 0 };
            F[0] = ui_small; F[1] = ui_med; F[2] = UI_SMALL_L1; F[3] = UI_MED_L1;
            ui_text_utf8(F[which & 3], 0, 0, txt + 1, 65535);
            printf("u8draw=1\n");

        } else if (!strcmp(cmd, "flow") || !strcmp(cmd, "flowdraw")) {
            int w, hh, page = 0;
            int is_draw = !strcmp(cmd, "flowdraw");
            int got = is_draw ? sscanf(rest, "%d %d %d", &w, &hh, &page)
                              : sscanf(rest, "%d %d", &w, &hh);
            if (got < 2) { printf("err=flow\n"); continue; }
            const char *txt = rest;
            for (int k = 0; k < got; k++) txt = strchr(txt, ' ') + 1;
            if (!txt) { printf("err=flow-text\n"); continue; }

            snprintf(s_para_buf, sizeof s_para_buf, "%s", txt);
            int np = 1;
            s_flow[0].text = s_para_buf;
            s_flow[0].gap = 12;
            for (char *q = s_para_buf; *q; q++)
                if (*q == '|' && np < 24) { *q = 0; s_flow[np].text = q + 1; s_flow[np].gap = 12; np++; }
            /* Tripwire: the kit must not read past the np paragraphs it was given. */
            for (int k = np; k < 24; k++) { s_flow[k].text = (const char *)1; s_flow[k].gap = 0; }

            ui_page_t pages[64];
            int n = ui_flow_layout(ui_small, w, hh, s_flow, np, pages, 64);
            if (is_draw) {
                if (page >= 0 && page < n) ui_flow_draw(ui_small, &pages[page], 0, 0, s_flow, 65535);
                printf("pages=%d drawn=%d\n", n, page);
            } else {
                printf("pages=%d\n", n);
                for (int i = 0; i < n; i++)
                    printf("pg %d p%d o%d ep%d eo%d l%d\n", i, pages[i].para, pages[i].off,
                           pages[i].end_para, pages[i].end_off, pages[i].lines);
            }

        } else if (!strcmp(cmd, "px")) {
            int x, y;
            if (sscanf(rest, "%d %d", &x, &y) != 2) { printf("err=px\n"); continue; }
            printf("px=%d\n", (x >= 0 && x < BW && y >= 0 && y < BH) ? buf[y * BW + x] : -1);

        } else if (!strcmp(cmd, "blit")) {
            int x, y, w, hh, col, al;
            if (sscanf(rest, "%d %d %d %d %d %d", &x, &y, &w, &hh, &col, &al) != 6) {
                printf("err=blit\n"); continue;
            }
            static uint16_t px[64 * 64];
            static uint8_t am[64 * 64];
            if (w * hh > 64 * 64) { printf("err=blit-big\n"); continue; }
            for (int i = 0; i < w * hh; i++) { px[i] = (uint16_t)col; am[i] = (uint8_t)al; }
            ui_blit_rgba(x, y, w, hh, px, am);
            printf("blit=1\n");

        } else if (!strcmp(cmd, "icon")) {
            int cx, cy, size, which;
            if (sscanf(rest, "%d %d %d %d", &cx, &cy, &size, &which) != 4) { printf("err=icon\n"); continue; }
            ui_icon(cx, cy, size, (ui_icon_t)which, 65535);
            printf("icon=1\n");

        } else if (!strcmp(cmd, "focusreset")) {
            ui_focus_reset(&s_focus);
            printf("focusreset=1\n");

        } else if (!strcmp(cmd, "focusadd")) {
            int id, x, y, w, hh;
            if (sscanf(rest, "%d %d %d %d %d", &id, &x, &y, &w, &hh) != 5) { printf("err=focusadd\n"); continue; }
            ui_focus_add(&s_focus, id, x, y, w, hh);
            printf("focusadd=%d\n", id);

        } else if (!strcmp(cmd, "focusmove")) {
            int dx, dy;
            if (sscanf(rest, "%d %d", &dx, &dy) != 2) { printf("err=focusmove\n"); continue; }
            printf("focusid=%d\n", ui_focus_move(&s_focus, dx, dy));

        } else if (!strcmp(cmd, "theme")) {
            int bg, text;
            if (sscanf(rest, "%d %d", &bg, &text) != 2) { printf("err=theme\n"); continue; }
            ui_theme_t th = { (uint16_t)bg, UI_C_PANEL, UI_C_RAISED, UI_C_BORDER, (uint16_t)text,
                              UI_C_DIM, UI_C_FAINT, UI_C_BLUE, UI_C_GREEN, UI_C_ORANGE, UI_C_RED, UI_C_IN, UI_C_OUT };
            ui_set_theme(&th);
            printf("theme=%d\n", bg);

        } else if (!strcmp(cmd, "fillbg")) {
            ui_fill(0, 0, BW, BH, UI_C_BG);
            printf("fillbg=%d\n", UI_C_BG);

        } else if (!strcmp(cmd, "hit")) {
            int x, y, w, h, id;
            if (sscanf(rest, "%d %d %d %d %d", &x, &y, &w, &h, &id) != 5) { printf("err=hit\n"); continue; }
            ui_hit(x, y, w, h, id, UI_TAP);
            printf("hit=%d\n", id);

        } else if (!strcmp(cmd, "tap")) {
            int x, y;
            if (sscanf(rest, "%d %d", &x, &y) != 2) { printf("err=tap\n"); continue; }
            papp_surface_t *s = ui_open();
            s_act = -2;
            ui_test_touch_x = x; ui_test_touch_y = y;
            ui_test_touch_down = 1;  ui_touch(s, on_act);
            ui_test_touch_down = 0;  ui_touch(s, on_act);
            printf("act=%d\n", s_act);

        } else if (!strcmp(cmd, "now")) {
            if (sscanf(rest, "%lld", (long long *)&ui_test_now_us) != 1) { printf("err=now\n"); continue; }
            printf("now=%lld\n", (long long)ui_test_now_us);

        } else {
            printf("err=unknown:%s\n", cmd);
        }
        fflush(stdout);
    }
    return 0;
}
