/*
 * papp/ui.h — drawing, fonts and widgets for PAPP apps.
 *
 * A software renderer over papp_disp: RGB565 surfaces, rounded rects, alpha discs,
 * anti-aliased lines, three text sizes with word wrap, buttons, toggles and touch
 * targets. No LVGL, no launcher involvement — this compiles into the app.
 *
 *   #include "papp/ui.h"
 *   papp_surface_t *s = ui_open();
 *   for (;;) { ui_begin(s); ui_text_l(ui_med, 40, 60, "Hello", UI_C_TEXT); ui_end(s); }
 *
 * Screen size is a build flag: 800x480 by default, -DUI_W=1024 -DUI_H=600 otherwise.
 * Glyph coverage is ASCII 32..126, from a bitmap of Montserrat (SIL OFL 1.1);
 * see papp/fonts/ui_fonts.h.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "papp/papp.h"

#ifndef UI_W                                 /* another size: -DUI_W=.. -DUI_H=.. for ui.c and the app */
#define UI_W 800
#define UI_H 480
#endif

#define UI_RGB(h) PAPP_RGB565(((h) >> 16) & 255, ((h) >> 8) & 255, (h) & 255)
#define UI_C_BG     UI_RGB(0x081226)
#define UI_C_PANEL  UI_RGB(0x0E1A30)
#define UI_C_RAISED UI_RGB(0x16274A)
#define UI_C_BORDER UI_RGB(0x24406E)
#define UI_C_BLUE   UI_RGB(0x1E6FFF)
#define UI_C_TEXT   UI_RGB(0xFFFFFF)
#define UI_C_DIM    UI_RGB(0x8FA3BF)
#define UI_C_FAINT  UI_RGB(0x4A5C7A)
#define UI_C_GREEN  UI_RGB(0x3DDC84)
#define UI_C_ORANGE UI_RGB(0xF5A623)
#define UI_C_RED    UI_RGB(0xD9453B)
#define UI_C_IN     UI_RGB(0x7CE0A8)
#define UI_C_OUT    UI_RGB(0x7FB4FF)

typedef struct ui_font ui_font_t;
extern const ui_font_t *const ui_small;      /* 23 px line */
extern const ui_font_t *const ui_med;        /* 33 px line */
extern const ui_font_t *const ui_large;      /* 55 px line */

/* ── Frame ── */
papp_surface_t *ui_open(void);               /* the 800x480 surface; NULL: no display */
void ui_begin(papp_surface_t *s);            /* lock, clear to UI_C_BG, forget the touch targets */
void ui_begin_keep(papp_surface_t *s);       /* the same without clearing: the buffer keeps what it had */
void ui_end(papp_surface_t *s);              /* present (waits for vsync) */
uint16_t *ui_pixels(int *stride);           /* the frame being drawn (RGB565), stride in pixels */
/* Draw into another buffer (UI_W x UI_H at most, RGB565) until the next ui_begin or ui_target(old one);
 * the touch targets stay as they are */
void ui_target(uint16_t *px, int stride);

/* ── Shapes (x, y = top left unless noted) ── */
uint16_t ui_mix(uint16_t a, uint16_t b, int t);                  /* t 0..256 = a..b */
void ui_fill(int x, int y, int w, int h, uint16_t c);
void ui_rrect(int x, int y, int w, int h, int r, uint16_t c);
void ui_disc(float cx, float cy, float r, uint16_t c, int alpha); /* alpha 0..255 */
void ui_line(float x0, float y0, float x1, float y1, float width, uint16_t c);

/* ── Clipping: everything drawn until the matching pop stays inside the rect ──
 * ui_clip_push intersects with the rect already in force; 8 levels deep. */
void ui_clip_push(int x, int y, int w, int h);
void ui_clip_pop(void);

/* ── Widgets on top of the shapes ── */
void ui_progress(int x, int y, int w, int h, int value, int max, uint16_t fill, uint16_t track);
/* Value under a finger at tx on a bar from x, w wide. Pure: no state, no drawing. */
int  ui_slider_value(int x, int w, int max, int tx);
void ui_slider(int x, int y, int w, int value, int max, uint16_t col, int id);  /* DRAG target */
/* A scrolling list. Fill the struct, then ui_list_draw() every frame: it draws the rows
 * that intersect the viewport and registers one UI_TAP target per visible row, numbered
 * base_id + row. Touch acts on that id; ui_list_index() turns a y into a row number. */
typedef struct {
    int x, y, w, h;         /* viewport */
    int row_h;
    int count;
    int scroll;             /* pixels scrolled; use ui_list_clamp_scroll() */
    int selected;           /* -1 for none */
    int base_id;            /* touch id of row 0; keep 1..199 */
} ui_list_t;
void ui_list_draw(ui_list_t *l, const char *const *rows);
int  ui_list_index(const ui_list_t *l, int ty);      /* row under ty, or -1 */
int  ui_list_clamp_scroll(const ui_list_t *l, int scroll);

/* A message in a pill near the bottom. ui_toast() sets it; ui_toast_draw() draws it
 * while it lasts and returns true when it did, so the caller can skip other overlays. */
void ui_toast(const char *msg, int hold_ms);
bool ui_toast_draw(void);

/* ── Text: cy = vertical centre of capitals; ui_text_n takes the line top ── */
int  ui_text_w(const ui_font_t *f, const char *s);
int  ui_line_h(const ui_font_t *f);
int  ui_line_top(const ui_font_t *f, int cy);
int  ui_text_n(const ui_font_t *f, int x, int top, const char *s, int n, uint16_t c, int x_max);
void ui_text_l(const ui_font_t *f, int x, int cy, const char *s, uint16_t c);
void ui_text_c(const ui_font_t *f, int cx, int cy, const char *s, uint16_t c);
void ui_text_r(const ui_font_t *f, int x, int cy, const char *s, uint16_t c);
int  ui_text_wrap(const ui_font_t *f, int x, int top, int w, const char *s, uint16_t c, int max_lines);

/* ── Touch targets: ids 1..199 are yours; 200+ belong to edu_ui ── */
enum { UI_TAP, UI_DRAG, UI_REPEAT };         /* act on release / while held with x / on press + repeat */
void     ui_hit(int x, int y, int w, int h, int id, int kind);
uint16_t ui_pressed_color(int id, uint16_t c);   /* lighter while the finger is on it */
void     ui_button(int x, int y, int w, int h, const char *label, uint16_t bg, int id);
void     ui_toggle(int x, int y, bool on, int id);
/* Reads the touch panel and calls act(id, x): call once per frame, before drawing */
void     ui_touch(papp_surface_t *s, void (*act)(int id, int x));
void     ui_touch_reset(void);               /* ignore the touch until released (after a menu) */

/* Title bar with tabs and a close button (64 px) and a status line under it (to y 104).
 * Tapping a tab calls act(UI_ID_TAB + i); the close button act(UI_ID_CLOSE). */
enum { UI_ID_TAB = 200, UI_ID_CLOSE = 210 };
void ui_bar(const char *title, const char *const *tabs, int ntabs, int tab, const char *status,
            uint16_t dot, bool blink);

/* ── Log panel: dir 0 = in (green), 1 = out (blue), 2 = info (grey) ── */
void ui_log_bytes(int dir, const char *p, int n);    /* raw bytes: a line without newline continues */
void ui_log(int dir, const char *fmt, ...) __attribute__((format(printf, 2, 3)));   /* one line, also papp_log */
void ui_log_clear(void);
void ui_log_draw(int x, int y, int w, int h, const char *empty);
