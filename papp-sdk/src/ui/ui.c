/* papp/ui.h — see papp-sdk/include/papp/ui.h */
#include "papp/ui.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#include "papp/fonts/ui_fonts.h"
#pragma GCC diagnostic pop

#define W UI_W
#define H UI_H

/* ── Palette ─────────────────────────────────────────────── */

ui_theme_t ui_theme = {
    .bg = UI_RGB(0x081226), .panel = UI_RGB(0x0E1A30), .raised = UI_RGB(0x16274A),
    .border = UI_RGB(0x24406E), .text = UI_RGB(0xFFFFFF), .dim = UI_RGB(0x8FA3BF),
    .faint = UI_RGB(0x4A5C7A), .blue = UI_RGB(0x1E6FFF), .green = UI_RGB(0x3DDC84),
    .orange = UI_RGB(0xF5A623), .red = UI_RGB(0xD9453B), .in = UI_RGB(0x7CE0A8),
    .out = UI_RGB(0x7FB4FF),
};

void ui_set_theme(const ui_theme_t *t)
{
    if (t) ui_theme = *t;
}

const ui_font_t *const ui_small = (const ui_font_t *)&F_SMALL;
const ui_font_t *const ui_med = (const ui_font_t *)&F_MED;
const ui_font_t *const ui_large = (const ui_font_t *)&F_LARGE;
#define CF(f) ((const cf_font_t *)(f))

static uint16_t *s_px;
static int s_stride;

/* Clip rectangles, innermost last. Depth 0 means the whole screen. */
static int s_cd, s_clip_over;
static int s_cx[8], s_cy[8], s_cw[8], s_ch[8];

/* ── Frame ─────────────────────────────────────────────────────────────── */

static int s_nhit;

papp_surface_t *ui_open(void)
{
    papp_surface_cfg_t cfg = { .width = W, .height = H, .format = PAPP_PIXFMT_RGB565,
                               .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 2 };
    return papp_disp_surface_create(&cfg);
}

void ui_begin_keep(papp_surface_t *s)
{
    s_px = papp_disp_lock(s, &s_stride);
    s_nhit = 0;
    s_cd = 0;
    s_clip_over = 0;
}

void ui_begin(papp_surface_t *s)
{
    ui_begin_keep(s);
    ui_fill(0, 0, W, H, UI_C_BG);
}

void ui_end(papp_surface_t *s) { papp_disp_present(s); }

uint16_t *ui_pixels(int *stride)
{
    *stride = s_stride;
    return s_px;
}

void ui_target(uint16_t *px, int stride)
{
    s_px = px;
    s_stride = stride;
}

/* ── Shapes ────────────────────────────────────────────────────────────── */

uint16_t ui_mix(uint16_t a, uint16_t b, int t)
{
    int r = ((a >> 11) * (256 - t) + (b >> 11) * t) >> 8;
    int g = (((a >> 5) & 63) * (256 - t) + ((b >> 5) & 63) * t) >> 8;
    int bl = ((a & 31) * (256 - t) + (b & 31) * t) >> 8;
    return (uint16_t)(r << 11 | g << 5 | bl);
}

static inline void plot(int x, int y, uint16_t c, int a)
{
    if ((unsigned)x >= W || (unsigned)y >= H || a <= 0) return;
    if (s_cd) {
        int i = s_cd - 1;
        if (x < s_cx[i] || x >= s_cx[i] + s_cw[i] || y < s_cy[i] || y >= s_cy[i] + s_ch[i]) return;
    }
    uint16_t *p = &s_px[y * s_stride + x];
    *p = a >= 255 ? c : ui_mix(*p, c, a + (a >> 7));
}

static inline int cover(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (int)(v * 255.0f); }

void ui_fill(int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (s_cd) {
        int i = s_cd - 1;
        int x1 = x + w, y1 = y + h;
        if (x < s_cx[i]) x = s_cx[i];
        if (y < s_cy[i]) y = s_cy[i];
        if (x1 > s_cx[i] + s_cw[i]) x1 = s_cx[i] + s_cw[i];
        if (y1 > s_cy[i] + s_ch[i]) y1 = s_cy[i] + s_ch[i];
        w = x1 - x; h = y1 - y;
    }
    if (w <= 0 || h <= 0) return;
    for (int j = y; j < y + h; j++) {
        uint16_t *p = &s_px[j * s_stride + x];
        for (int i = 0; i < w; i++) p[i] = c;
    }
}

void ui_rrect(int x, int y, int w, int h, int r, uint16_t c)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    for (int j = 0; j < h; j++) {
        float py = j + 0.5f;
        float dy = py < r ? r - py : py > h - r ? py - (h - r) : 0;
        if (dy == 0) { ui_fill(x, y + j, w, 1, c); continue; }
        ui_fill(x + r, y + j, w - 2 * r, 1, c);
        for (int i = 0; i < w; i++) {
            if (i == r && w - r > r) i = w - r;
            float px = i + 0.5f;
            float dx = px < r ? r - px : px > w - r ? px - (w - r) : 0;
            plot(x + i, y + j, c, cover(r - sqrtf(dx * dx + dy * dy) + 0.5f));
        }
    }
}

void ui_disc(float cx, float cy, float r, uint16_t c, int alpha)
{
    for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
        for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            plot(x, y, c, cover(r - sqrtf(dx * dx + dy * dy) + 0.5f) * alpha / 255);
        }
}

void ui_line(float x0, float y0, float x1, float y1, float th, uint16_t c)
{
    float vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy + 1e-6f, h = th / 2 + 1;
    for (int y = (int)(fminf(y0, y1) - h); y <= (int)(fmaxf(y0, y1) + h); y++)
        for (int x = (int)(fminf(x0, x1) - h); x <= (int)(fmaxf(x0, x1) + h); x++) {
            float px = x + 0.5f - x0, py = y + 0.5f - y0;
            float t = (px * vx + py * vy) / len2;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            float dx = px - t * vx, dy = py - t * vy;
            plot(x, y, c, cover(th / 2 - sqrtf(dx * dx + dy * dy) + 0.5f));
        }
}

/* ── Text ──────────────────────────────────────────────────────────────── */

/* Dense tables start at 0x20 and run for n entries: 95 for the ASCII faces, 224 for the
 * Latin-1 ones, so the same arithmetic serves both. Sparse tables (the digit faces carry
 * 0-9, ':' and ' ') are looked up by their key instead. Anything outside falls back to the
 * space when the face has one, else slot 0: the byte-indexed calls have always drawn
 * non-ASCII bytes blank. */
static bool dense_table(const ui_font_t *f)
{
    int n = CF(f)->n;
    return n > 0 && CF(f)->g[0].ch == 32 && CF(f)->g[n - 1].ch == 32 + n - 1;
}

static const cf_glyph_t *glyph(const ui_font_t *f, int ch)
{
    const cf_glyph_t *g = CF(f)->g;
    int n = CF(f)->n;
    if (dense_table(f))
        return &g[(ch >= 32 && ch < 32 + n) ? ch - 32 : 0];
    for (int i = 0; i < n; i++)
        if (g[i].ch == ch) return &g[i];
    for (int i = 0; i < n; i++)
        if (g[i].ch == ' ') return &g[i];
    return &g[0];
}

static void draw_glyph(const ui_font_t *f, const cf_glyph_t *g, int x, int y, uint16_t c)
{
    int gx = x + g->x, gy = y + g->y, bw = (g->w + 1) / 2;
    const uint8_t *p = CF(f)->px + g->off;
    for (int j = 0; j < g->h; j++)
        for (int i = 0; i < g->w; i++) {
            int v = p[j * bw + i / 2];
            v = (i & 1) ? v & 15 : v >> 4;
            if (v) plot(gx + i, gy + j, c, v * 17);
        }
}

static int text_wn(const ui_font_t *f, const char *s, int n)
{
    int w = 0;
    for (int i = 0; i < n && s[i]; i++) w += glyph(f, (unsigned char)s[i])->adv;
    return w;
}

int ui_text_w(const ui_font_t *f, const char *s) { return text_wn(f, s, 1 << 30); }
int ui_line_h(const ui_font_t *f) { return CF(f)->height; }

int ui_line_top(const ui_font_t *f, int cy)
{
    const cf_glyph_t *g = glyph(f, 'H');
    return cy - (g->y + g->h / 2);
}

int ui_text_n(const ui_font_t *f, int x, int y, const char *s, int n, uint16_t c, int x_max)
{
    for (int k = 0; k < n && s[k]; k++) {
        const cf_glyph_t *g = glyph(f, (unsigned char)s[k]);
        if (x + g->adv > x_max) break;
        draw_glyph(f, g, x, y, c);
        x += g->adv;
    }
    return x;
}

void ui_text_l(const ui_font_t *f, int x, int cy, const char *s, uint16_t c)
{
    ui_text_n(f, x, ui_line_top(f, cy), s, 1 << 30, c, W);
}

void ui_text_c(const ui_font_t *f, int cx, int cy, const char *s, uint16_t c)
{
    ui_text_n(f, cx - ui_text_w(f, s) / 2, ui_line_top(f, cy), s, 1 << 30, c, W);
}

void ui_text_r(const ui_font_t *f, int x, int cy, const char *s, uint16_t c)
{
    ui_text_n(f, x - ui_text_w(f, s), ui_line_top(f, cy), s, 1 << 30, c, W);
}

int ui_text_wrap(const ui_font_t *f, int x, int y, int w, const char *s, uint16_t c, int max_lines)
{
    int lines = 0;
    while (*s && lines < max_lines) {
        int n = 0, fit = 0;                   /* n: characters that fit, fit: up to the last space */
        while (s[n] && text_wn(f, s, n + 1) <= w) {
            n++;
            if (s[n] == ' ' || !s[n]) fit = n;
        }
        if (!s[n]) fit = n;
        if (!fit) fit = n ? n : 1;            /* one long word: break it */
        ui_text_n(f, x, y, s, fit, c, x + w);
        s += fit;
        while (*s == ' ') s++;
        y += CF(f)->height;
        lines++;
    }
    return lines;
}

/* ── Clipping ─────────────────────────────────────────────── */

void ui_clip_push(int x, int y, int w, int h)
{
    /* Past the last level the push is only counted (the deepest clip stays in force), so
     * the matching pop doesn't take away a level the caller still relies on. */
    if (s_cd >= (int)(sizeof s_cx / sizeof s_cx[0])) { s_clip_over++; return; }
    int px = 0, py = 0, pw = W, ph = H;
    if (s_cd) {
        int i = s_cd - 1;
        px = s_cx[i]; py = s_cy[i]; pw = s_cw[i]; ph = s_ch[i];
    }
    int x0 = x > px ? x : px, y0 = y > py ? y : py;
    int x1 = x + w < px + pw ? x + w : px + pw;
    int y1 = y + h < py + ph ? y + h : py + ph;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    s_cx[s_cd] = x0; s_cy[s_cd] = y0; s_cw[s_cd] = x1 - x0; s_ch[s_cd] = y1 - y0;
    s_cd++;
}

void ui_clip_pop(void) { if (s_clip_over > 0) s_clip_over--; else if (s_cd > 0) s_cd--; }

/* ── Widgets ────────────────────────────────────────────── */

void ui_progress(int x, int y, int w, int h, int value, int max, uint16_t fill, uint16_t track)
{
    if (w <= 0 || h <= 0) return;
    ui_rrect(x, y, w, h, h / 2, track);
    if (max <= 0 || value <= 0) return;
    if (value > max) value = max;
    ui_rrect(x, y, (int)((long)w * value / max), h, h / 2, fill);
}

int ui_slider_value(int x, int w, int max, int tx)
{
    if (w <= 0 || max <= 0) return 0;
    int v = (int)(((long)(tx - x) * max + w / 2) / w);
    if (v < 0) v = 0;
    if (v > max) v = max;
    return v;
}

void ui_slider(int x, int y, int w, int value, int max, uint16_t col, int id)
{
    ui_progress(x, y, w, 8, value, max, col, UI_C_BORDER);
    int kx = x + (max > 0 ? (int)((long)w * value / max) : 0);
    if (kx < x) kx = x;
    if (kx > x + w) kx = x + w;
    ui_disc((float)kx, (float)y + 4, 14.0f, UI_C_TEXT, 255);
    ui_hit(x, y - 16, w, 40, id, UI_DRAG);
}

/* ── UTF-8 ────────────────────────────────────────────────────────────────
 * The glyph key is one byte, so the reachable repertoire is ASCII plus Latin-1. The marks
 * an EPUB needs beyond that are parked in C1, which this format otherwise leaves empty:
 * 0x80 ', 0x81 ', 0x82 ", 0x83 ", 0x84 -, 0x85 --, 0x86 ..., 0x87 *. */

#define U8_REPLACEMENT 0xFFFD

static int u8_decode(const char **ps, const char *end)
{
    const unsigned char *s = (const unsigned char *)*ps;
    int cp, extra;

    if ((end && (const char *)s >= end) || !s[0]) return 0;

    if (s[0] < 0x80) { *ps = (const char *)s + 1; return s[0]; }
    if ((s[0] & 0xE0) == 0xC0)      { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }
    else { *ps = (const char *)s + 1; return U8_REPLACEMENT; }

    for (int i = 1; i <= extra; i++) {
        if ((end && (const char *)(s + i) >= end) || !s[i] || (s[i] & 0xC0) != 0x80) {
            *ps = (const char *)s + 1;          /* malformed: consume one byte and resync */
            return U8_REPLACEMENT;
        }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *ps = (const char *)(s + 1 + extra);
    return cp;
}

int ui_utf8_next(const char **s) { return s && *s ? u8_decode(s, NULL) : 0; }

int ui_utf8_map(int cp)
{
    if (cp >= 0x20 && cp < 0x7F) return cp;
    if (cp >= 0xA0 && cp <= 0xFF) return cp;
    switch (cp) {
    case 0x2018: return 0x80;  case 0x2019: return 0x81;
    case 0x201C: return 0x82;  case 0x201D: return 0x83;
    case 0x2013: return 0x84;  case 0x2014: return 0x85;
    case 0x2026: return 0x86;  case 0x2022: return 0x87;
    }
    return '?';
}

/* The UTF-8 calls promise '?' for anything the face lacks: a Latin-1 letter in an ASCII
 * face (ui_small, ui_med) would otherwise get the blank slot 0 and vanish. Only a dense
 * table can be checked by range; a sparse face answers for its own keys, and glyph() falls
 * back to the space it carries. */
static const cf_glyph_t *u8_glyph(const ui_font_t *f, int cp)
{
    int key = ui_utf8_map(cp);
    if (dense_table(f) && (key < 32 || key >= 32 + CF(f)->n)) key = '?';
    return glyph(f, key);
}

static int u8_wn(const ui_font_t *f, const char *s, const char *end)
{
    const char *p = s;
    int w = 0;
    while (p < end && *p) {
        int cp = u8_decode(&p, end);
        if (!cp) break;
        w += u8_glyph(f, cp)->adv;
    }
    return w;
}

int ui_utf8_w(const ui_font_t *f, const char *s)
{
    return (f && s) ? u8_wn(f, s, s + strlen(s)) : 0;
}

static int u8_draw(const ui_font_t *f, int x, int y, const char *s, const char *end,
                   uint16_t c, int x_max)
{
    const char *p = s;
    while (p < end && *p) {
        int cp = u8_decode(&p, end);
        if (!cp) break;
        const cf_glyph_t *g = u8_glyph(f, cp);
        if (x_max >= 0 && x + g->adv > x_max) break;
        draw_glyph(f, g, x, y, c);
        x += g->adv;
    }
    return x;
}

int ui_text_utf8(const ui_font_t *f, int x, int y, const char *s, uint16_t c)
{
    if (!f || !s) return x;
    return u8_draw(f, x, y, s, s + strlen(s), c, -1);
}

int ui_text_utf8_n(const ui_font_t *f, int x, int y, const char *s, int n, uint16_t c, int x_max)
{
    if (!f || !s || n <= 0) return x;
    return u8_draw(f, x, y, s, s + n, c, x_max);
}

/* ── Flow: paragraphs into pages ─────────────────────────────────────────
 * One line's worth of text, stopping at '\n', at the last space that still fits, or at the
 * first glyph that overflows. Returns bytes consumed and the line's drawn width. */
static int flow_line(const ui_font_t *f, const char *s, const char *end, int w, int *line_w)
{
    const char *p = s, *brk = NULL;
    int used = 0, brk_used = 0;

    while (p < end && *p) {
        if (*p == '\n') { p++; break; }
        const char *q = p;
        int cp = u8_decode(&q, end);
        if (!cp) break;
        const cf_glyph_t *g = u8_glyph(f, cp);
        if (used + g->adv > w && p > s) break;
        used += g->adv;
        p = q;
        if (cp == ' ') { brk = p; brk_used = used; }
    }

    if (p < end && *p && *p != '\n' && brk && brk > s) {   /* overflowed: fall back to the space */
        p = brk;
        used = brk_used;
    }
    int n = (int)(p - s);
    if (n == 0) {                                         /* one glyph wider than the column */
        const char *q = s;
        u8_decode(&q, end);
        n = (int)(q - s);
        used = 0;
    }
    *line_w = used;
    return n;
}

int ui_flow_layout(const ui_font_t *f, int w, int h, const ui_flow_t *src, int n,
                   ui_page_t *out, int max_pages)
{
    if (!f || !src || !out || n <= 0 || max_pages <= 0) return 0;

    int lh = CF(f)->height;
    int pages = 0, para = 0, off = 0;

    while (para < n && pages < max_pages) {
        int sp = para, so = off, used = 0, lines = 0;
        int first_on_page = 1;

        while (para < n) {
            int len = src[para].text ? (int)strlen(src[para].text) : 0;
            if (!first_on_page && off == 0) used += src[para].gap;   /* gap between paragraphs */
            if (used + lh > h) break;

            if (off >= len) { para++; off = 0; continue; }

            int lw = 0;
            int take = flow_line(f, src[para].text + off, src[para].text + len, w, &lw);
            if (take <= 0) { para++; off = 0; continue; }

            off += take;
            used += lh;
            lines++;
            first_on_page = 0;
            if (off >= len) { para++; off = 0; }
        }

        if (lines == 0) break;                 /* the page holds nothing: column too narrow */
        out[pages].para = sp;      out[pages].off = so;
        out[pages].end_para = para; out[pages].end_off = off;
        out[pages].lines = lines;  out[pages].w = w;
        pages++;
    }
    return pages;
}

void ui_flow_draw(const ui_font_t *f, const ui_page_t *pg, int x, int y,
                  const ui_flow_t *src, uint16_t col)
{
    if (!f || !pg || !src) return;

    int lh = CF(f)->height;
    int top = y;
    int first = 1;

    /* end_para is one past the last paragraph when the page ends on a paragraph boundary
     * (n on the last page), so it is entered only when the page ends inside it. */
    for (int p = pg->para; p < pg->end_para || (p == pg->end_para && pg->end_off > 0); p++) {
        int len = src[p].text ? (int)strlen(src[p].text) : 0;
        int off = (p == pg->para) ? pg->off : 0;
        int stop = (p == pg->end_para) ? pg->end_off : len;

        /* The gap goes before a paragraph that starts below a drawn line, as in
         * ui_flow_layout: empty paragraphs at the top of a page add nothing. */
        if (!first && off == 0) top += src[p].gap;

        while (off < stop) {
            int lw = 0;
            int take = flow_line(f, src[p].text + off, src[p].text + stop, pg->w, &lw);
            if (take <= 0) break;
            u8_draw(f, x, top, src[p].text + off, src[p].text + off + take, col, x + pg->w);
            off += take;
            top += lh;
            first = 0;
        }
    }
}

void ui_blit_rgba(int x, int y, int w, int h, const uint16_t *px, const uint8_t *a)
{
    if (!px || w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            if (a) {
                int al = a[j * w + i];
                if (al) plot(x + i, y + j, px[j * w + i], al);
            } else {
                plot(x + i, y + j, px[j * w + i], 255);
            }
        }
}

void ui_icon(int cx, int cy, int size, ui_icon_t which, uint16_t col)
{
    int h = size / 2;
    if (h <= 0) return;

    switch (which) {
    case UI_ICON_PLAY:
        for (int j = -h; j <= h; j++) {
            int d = h - (j < 0 ? -j : j);
            ui_fill(cx - h / 2, cy + j, d, 1, col);
        }
        break;

    case UI_ICON_BACK:
        for (int j = -h; j <= h; j++) {
            int d = h - (j < 0 ? -j : j);
            ui_fill(cx + h / 2 - d, cy + j, d, 1, col);
        }
        break;

    case UI_ICON_PAUSE: {
        int bw = h / 2 > 0 ? h / 2 : 1;
        ui_fill(cx - h / 2, cy - h, bw, size, col);
        ui_fill(cx + h / 2 - bw, cy - h, bw, size, col);
        break;
    }

    case UI_ICON_VOLUME:
        ui_fill(cx - h, cy - h / 3, h / 2 + 1, 2 * (h / 3) + 1, col);      /* box */
        for (int j = -h / 2; j <= h / 2; j++) {                             /* cone */
            int d = h / 2 - (j < 0 ? -j : j);
            ui_fill(cx - h / 2, cy + j, d, 1, col);
        }
        ui_line((float)(cx + h / 2), (float)(cy - h / 2),
                (float)(cx + h / 2), (float)(cy + h / 2), 2.0f, col);       /* wave */
        break;

    case UI_ICON_BATTERY: {
        int bh = size / 2;
        ui_fill(cx - h, cy - bh / 2, size, 2, col);
        ui_fill(cx - h, cy + bh / 2 - 2, size, 2, col);
        ui_fill(cx - h, cy - bh / 2, 2, bh, col);
        ui_fill(cx - h + size - 2, cy - bh / 2, 2, bh, col);
        ui_fill(cx - h + 4, cy - bh / 2 + 4, (size - 8) / 2, bh - 8, col);  /* half charge */
        ui_fill(cx - h + size, cy - 3, 3, 6, col);                          /* terminal */
        break;
    }

    case UI_ICON_WIFI:
        for (int k = 1; k <= 3; k++) {
            float r = (float)(h * k) / 3.0f;
            for (int a = -140; a <= -40; a += 4) {
                float rad = (float)a * 3.14159265f / 180.0f;
                ui_disc((float)cx + r * cosf(rad), (float)cy + h + r * sinf(rad), 1.6f, col, 255);
            }
        }
        ui_disc((float)cx, (float)cy + h, 2.5f, col, 255);
        break;
    }
}

void ui_focus_reset(ui_focus_t *f)
{
    if (!f) return;
    f->count = 0;
    f->current = -1;
}

bool ui_focus_add(ui_focus_t *f, int id, int x, int y, int w, int h)
{
    if (!f || f->count >= (int)(sizeof f->item / sizeof f->item[0])) return false;
    f->item[f->count].id = id;
    f->item[f->count].x = x; f->item[f->count].y = y;
    f->item[f->count].w = w; f->item[f->count].h = h;
    f->count++;
    if (f->current < 0) f->current = id;
    return true;
}

int ui_focus_current(const ui_focus_t *f) { return f ? f->current : -1; }

int ui_focus_move(ui_focus_t *f, int dx, int dy)
{
    if (!f || f->count <= 0) return -1;
    if (dx == 0 && dy == 0) return f->current;
    if (f->current < 0) { f->current = f->item[0].id; return f->current; }

    int ci = -1;
    for (int i = 0; i < f->count; i++) if (f->item[i].id == f->current) { ci = i; break; }
    if (ci < 0) { f->current = f->item[0].id; return f->current; }

    int cx = f->item[ci].x + f->item[ci].w / 2;
    int cy = f->item[ci].y + f->item[ci].h / 2;
    int best = -1;
    long best_score = 0;

    for (int i = 0; i < f->count; i++) {
        if (i == ci) continue;
        int ix = f->item[i].x + f->item[i].w / 2;
        int iy = f->item[i].y + f->item[i].h / 2;
        long ddx = ix - cx, ddy = iy - cy;
        long along = ddx * dx + ddy * dy;             /* how far in the direction asked */
        if (along <= 0) continue;
        long across = ddx * dy - ddy * dx;            /* how far off that axis */
        if (across < 0) across = -across;
        long score = along + 2 * across;
        if (best < 0 || score < best_score) { best = i; best_score = score; }
    }
    if (best >= 0) f->current = f->item[best].id;
    return f->current;
}

void ui_list_draw(ui_list_t *l, const char *const *rows)
{
    if (!l || l->count <= 0 || l->row_h <= 0 || l->w <= 0 || l->h <= 0) return;
    ui_clip_push(l->x, l->y, l->w, l->h);
    int first = l->scroll / l->row_h;
    int y = l->y - (l->scroll % l->row_h);
    for (int i = first; i < l->count && y < l->y + l->h; i++, y += l->row_h) {
        if (y + l->row_h > l->y) {
            uint16_t bg = (i == l->selected) ? UI_C_RAISED : UI_C_PANEL;
            ui_rrect(l->x, y + 2, l->w, l->row_h - 4, 6, bg);
            ui_text_l(ui_med, l->x + 16, y + l->row_h / 2, rows[i],
                      (i == l->selected) ? UI_C_TEXT : UI_C_DIM);
            ui_hit(l->x, y, l->w, l->row_h, l->base_id + i, UI_TAP);
        }
    }
    ui_clip_pop();
}

int ui_list_index(const ui_list_t *l, int ty)
{
    if (!l || l->row_h <= 0) return -1;
    int rel = ty - l->y + l->scroll;
    if (rel < 0) return -1;
    int i = rel / l->row_h;
    return (i >= 0 && i < l->count) ? i : -1;
}

int ui_list_clamp_scroll(const ui_list_t *l, int scroll)
{
    int max = l ? l->count * l->row_h - l->h : 0;
    if (max < 0) max = 0;
    if (scroll < 0) return 0;
    return scroll > max ? max : scroll;
}

static char s_toast[96];
static int64_t s_toast_until;

void ui_toast(const char *msg, int hold_ms)
{
    if (!msg || !*msg || hold_ms <= 0) { s_toast[0] = 0; return; }
    snprintf(s_toast, sizeof s_toast, "%s", msg);
    s_toast_until = papp_time_us() + (int64_t)hold_ms * 1000;
}

bool ui_toast_draw(void)
{
    if (!s_toast[0] || papp_time_us() >= s_toast_until) { s_toast[0] = 0; return false; }
    int w = ui_text_w(ui_med, s_toast) + 48;
    if (w > W - 40) w = W - 40;
    int x = (W - w) / 2, y = H - 72;
    ui_rrect(x, y, w, 48, 12, UI_C_PANEL);
    ui_clip_push(x + 12, y, w - 24, 48);
    ui_text_c(ui_med, W / 2, y + 24, s_toast, UI_C_TEXT);
    ui_clip_pop();
    return true;
}

/* ── Touch ─────────────────────────────────────────────────────────────── */

typedef struct { int16_t x, y, w, h; uint8_t id, kind; } hit_t;
static hit_t s_hit[48];
static int s_pressed = -1;

void ui_hit(int x, int y, int w, int h, int id, int kind)
{
    if (s_nhit < (int)(sizeof(s_hit) / sizeof(s_hit[0])))
        s_hit[s_nhit++] = (hit_t){ (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, (uint8_t)id, (uint8_t)kind };
}

static const hit_t *hit_at(int x, int y)
{
    for (int i = s_nhit - 1; i >= 0; i--)
        if (x >= s_hit[i].x && x < s_hit[i].x + s_hit[i].w && y >= s_hit[i].y && y < s_hit[i].y + s_hit[i].h)
            return &s_hit[i];
    return NULL;
}

uint16_t ui_pressed_color(int id, uint16_t c) { return id == s_pressed ? ui_mix(c, UI_C_TEXT, 60) : c; }

void ui_button(int x, int y, int w, int h, const char *label, uint16_t bg, int id)
{
    ui_rrect(x, y, w, h, h / 2, ui_pressed_color(id, bg));
    ui_text_c(ui_med, x + w / 2, y + h / 2, label, UI_C_TEXT);
    ui_hit(x, y, w, h, id, UI_TAP);
}

void ui_toggle(int x, int y, bool on, int id)
{
    ui_rrect(x, y, 72, 36, 18, ui_pressed_color(id, on ? UI_C_GREEN : UI_C_BORDER));
    ui_disc(on ? x + 54 : x + 18, y + 18, 14, UI_C_TEXT, 255);
    ui_hit(x - 30, y - 16, 112, 68, id, UI_TAP);
}

static bool s_down, s_wait_release;
static int s_down_id = -1, s_down_kind;
static int64_t s_rep_next;
static papp_touch_point_t s_last;

void ui_touch_reset(void)
{
    s_down = false;
    s_down_id = -1;
    s_wait_release = true;
}

void ui_touch(papp_surface_t *s, void (*act)(int id, int x))
{
    int64_t now = papp_time_us();
    papp_touch_point_t cur;
    bool touch = papp_disp_touch(s, &cur, 1) > 0;
    if (s_wait_release) {
        s_wait_release = touch;
    } else if (touch) {
        s_last = cur;
        if (!s_down) {
            s_down = true;
            const hit_t *h = hit_at(cur.x, cur.y);
            s_down_id = h ? h->id : -1;
            s_down_kind = h ? h->kind : UI_TAP;
            if (s_down_id >= 0 && s_down_kind == UI_REPEAT) {
                act(s_down_id, cur.x);
                s_rep_next = now + 400000;
            }
        }
        if (s_down_id >= 0 && s_down_kind == UI_DRAG) act(s_down_id, cur.x);
        else if (s_down_id >= 0 && s_down_kind == UI_REPEAT && now >= s_rep_next) {
            act(s_down_id, cur.x);
            s_rep_next = now + 60000;
        }
    } else if (s_down) {
        s_down = false;
        const hit_t *h = hit_at(s_last.x, s_last.y);
        if (h && h->id == s_down_id && s_down_kind == UI_TAP) act(s_down_id, s_last.x);
        s_down_id = -1;
    }
    s_pressed = s_down ? s_down_id : -1;
}

/* ── Title bar ─────────────────────────────────────────────────────────── */

void ui_bar(const char *title, const char *const *tabs, int ntabs, int tab, const char *status, uint16_t dot,
            bool blink)
{
    ui_fill(0, 0, W, 64, UI_C_PANEL);
    ui_text_l(ui_med, 24, 32, title, UI_C_TEXT);
    for (int i = 0; i < ntabs; i++) {
        int x = 270 + i * 150;
        bool on = tab == i;
        ui_rrect(x, 12, 136, 40, 20, ui_pressed_color(UI_ID_TAB + i, on ? UI_C_BLUE : UI_C_RAISED));
        ui_text_c(ui_med, x + 68, 32, tabs[i], on ? UI_C_TEXT : UI_C_DIM);
        ui_hit(x, 4, 136, 56, UI_ID_TAB + i, UI_TAP);
    }
    ui_disc(760, 32, 22, ui_pressed_color(UI_ID_CLOSE, UI_C_RAISED), 255);
    ui_line(752, 24, 768, 40, 3, UI_C_TEXT);
    ui_line(768, 24, 752, 40, 3, UI_C_TEXT);
    ui_hit(728, 0, 72, 64, UI_ID_CLOSE, UI_TAP);

    if (blink && (papp_time_us() / 500000) & 1) dot = ui_mix(dot, UI_C_BG, 160);
    ui_disc(32, 88, 7, dot, 255);
    ui_text_l(ui_small, 50, 88, status, dot == UI_C_RED ? UI_C_RED : UI_C_DIM);
}

/* ── Log ───────────────────────────────────────────────────────────────── */

#define LOG_N 64
#define LOG_W 72
typedef struct { char t[LOG_W + 1]; uint8_t dir; bool open; } logline_t;
static logline_t s_log[LOG_N];
static int s_logn;

static logline_t *log_new(int dir)
{
    if (s_logn == LOG_N) {
        memmove(s_log, s_log + 1, sizeof(s_log[0]) * (LOG_N - 1));
        s_logn--;
    }
    logline_t *l = &s_log[s_logn++];
    l->t[0] = 0;
    l->dir = (uint8_t)dir;
    l->open = true;
    return l;
}

void ui_log_bytes(int dir, const char *p, int n)
{
    logline_t *l = s_logn && s_log[s_logn - 1].open && s_log[s_logn - 1].dir == dir ? &s_log[s_logn - 1] : NULL;
    for (int i = 0; i < n; i++) {
        char c = p[i];
        if (c == '\r') continue;
        if (c == '\n') {
            if (!l) l = log_new(dir);
            l->open = false;
            l = NULL;
            continue;
        }
        if (!l) l = log_new(dir);
        int k = (int)strlen(l->t);
        if (k == LOG_W) {
            l->open = false;
            l = log_new(dir);
            k = 0;
        }
        l->t[k] = (c >= 32 && c < 127) ? c : '.';
        l->t[k + 1] = 0;
    }
}

void ui_log(int dir, const char *fmt, ...)
{
    char b[LOG_W + 1];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    logline_t *l = log_new(dir);
    strcpy(l->t, b);
    l->open = false;
    papp_log("%s\n", b);
}

void ui_log_clear(void) { s_logn = 0; }

void ui_log_draw(int x, int y, int w, int h, const char *empty)
{
    ui_rrect(x, y, w, h, 18, UI_C_PANEL);
    int lh = ui_line_h(ui_small), rows = (h - 24) / lh;
    int first = s_logn > rows ? s_logn - rows : 0;
    if (!s_logn) ui_text_c(ui_small, x + w / 2, y + h / 2, empty, UI_C_FAINT);
    for (int i = first, ty = y + 12; i < s_logn; i++, ty += lh) {
        const logline_t *l = &s_log[i];
        uint16_t c = l->dir == 0 ? UI_C_IN : l->dir == 1 ? UI_C_OUT : UI_C_DIM;
        ui_text_n(ui_small, x + 16, ty, l->dir == 0 ? "<" : l->dir == 1 ? ">" : "-", 1, c, x + 40);
        ui_text_n(ui_small, x + 36, ty, l->t, LOG_W, c, x + w - 12);
    }
}
