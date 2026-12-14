/*
 * rdr.c — the reader's primitives, in page coordinates.
 *
 * Glyphs come from the same tables the kit uses (papp/fonts/font_types.h), read with the same
 * dense/sparse rule as ui.c, so a line laid out with ui_utf8_w draws at the width it was measured
 * at. The only difference from ui.c is the final coordinate: map() puts it on the surface.
 */
#include <string.h>

#include "rdr.h"
#include "papp/fonts/font_types.h"
#include "doc.h"

#define RDR_CF(f) ((const cf_font_t *)(f))

static uint16_t *s_px;
static int s_stride, s_rot, s_w, s_h;

void rdr_begin(uint16_t *px, int stride, int rotation)
{
    s_px = px;
    s_stride = stride;
    s_rot = (rotation == 1 || rotation == 3) ? rotation : 0;
    s_w = s_rot ? 480 : 800;
    s_h = s_rot ? 800 : 480;
}

int rdr_w(void) { return s_w; }
int rdr_h(void) { return s_h; }

static inline void map(int u, int v, int *x, int *y)
{
    if (s_rot == 1)      { *x = 799 - v; *y = u; }
    else if (s_rot == 3) { *x = v;       *y = 479 - u; }
    else                 { *x = u;       *y = v; }
}

static inline uint16_t mix(uint16_t a, uint16_t b, int t)
{
    int r = ((a >> 11) * (256 - t) + (b >> 11) * t) >> 8;
    int g = (((a >> 5) & 63) * (256 - t) + ((b >> 5) & 63) * t) >> 8;
    int bl = ((a & 31) * (256 - t) + (b & 31) * t) >> 8;
    return (uint16_t)(r << 11 | g << 5 | bl);
}

static inline void put(int u, int v, uint16_t c, int a)
{
    int x, y;
    map(u, v, &x, &y);
    if ((unsigned)x >= 800u || (unsigned)y >= 480u) return;
    uint16_t *p = &s_px[(size_t)y * s_stride + x];
    *p = (a >= 255) ? c : mix(*p, c, a);
}

void rdr_fill(int u, int v, int w, int h, uint16_t c)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) put(u + i, v + j, c, 255);
}

/* Same lookup as ui.c: dense tables start at 0x20 and run for n entries, sparse ones are
 * searched by key, and a missing glyph falls back to the space. */
static const cf_glyph_t *gof(const ui_font_t *f, int key)
{
    const cf_font_t *cf = RDR_CF(f);
    const cf_glyph_t *g = cf->g;
    int n = cf->n;
    if (n <= 0) return g;
    if (g[0].ch == 32 && g[n - 1].ch == 32 + n - 1)
        return &g[(key >= 32 && key < 32 + n) ? key - 32 : 0];
    for (int i = 0; i < n; i++) if (g[i].ch == key) return &g[i];
    for (int i = 0; i < n; i++) if (g[i].ch == ' ') return &g[i];
    return &g[0];
}

/* A glyph with no style: straight blit. Bold is a second pass one pixel to the right, which is
 * how bitmap bold has always been made. Italic shifts each row by a fraction of its height. */
static void glyph_run(const ui_font_t *f, const cf_glyph_t *g, int x, int y, uint16_t c, uint8_t sty)
{
    const cf_font_t *cf = RDR_CF(f);
    const uint8_t *bm = cf->px + g->off;
    int bw = (g->w + 1) / 2;
    int slant = (sty & STY_ITAL) ? 1 : 0;
    for (int j = 0; j < g->h; j++) {
        int dx = slant ? (g->h - j) / (g->h / 4 + 1) : 0;
        for (int i = 0; i < g->w; i++) {
            int a = bm[j * bw + i / 2];
            a = (i & 1) ? (a & 15) : (a >> 4);
            if (!a) continue;
            put(x + g->x + i + dx, y + g->y + j, c, a * 17);
            if (sty & STY_BOLD) put(x + g->x + i + dx + 1, y + g->y + j, c, a * 17);
        }
    }
}

void rdr_text_run(const ui_font_t *f, int u, int v, const char *s, int n,
                  const uint8_t *styles, int st_off, uint8_t force, uint16_t c)
{
    const char *p = s, *end = s + n;
    int x = u;
    while (p < end && *p) {
        uint8_t sty = force | (styles ? styles[st_off + (int)(p - s)] : 0);
        int cp = ui_utf8_next(&p);
        if (!cp) break;
        glyph_run(f, gof(f, ui_utf8_map(cp)), x, v, c, sty);
        x += gof(f, ui_utf8_map(cp))->adv;
    }
}

int rdr_text_w(const ui_font_t *f, const char *s)
{
    const char *p = s;
    int w = 0;
    while (*p) {
        int cp = ui_utf8_next(&p);
        if (!cp) break;
        w += gof(f, ui_utf8_map(cp))->adv;
    }
    return w;
}

void rdr_text(const ui_font_t *f, int u, int v, const char *s, int n, uint16_t c)
{
    const cf_font_t *cf = RDR_CF(f);
    const char *p = s;
    const char *end = (n < 0) ? s + strlen(s) : s + n;
    int x = u;
    while (p < end && *p) {
        int cp = ui_utf8_next(&p);
        if (!cp) break;
        const cf_glyph_t *g = gof(f, ui_utf8_map(cp));
        const uint8_t *bm = cf->px + g->off;
        int bw = (g->w + 1) / 2;
        for (int j = 0; j < g->h; j++)
            for (int i = 0; i < g->w; i++) {
                int a = bm[j * bw + i / 2];
                a = (i & 1) ? (a & 15) : (a >> 4);
                if (a) put(x + g->x + i, v + g->y + j, c, a * 17);
            }
        x += g->adv;
    }
}

void rdr_text_fit(const ui_font_t *f, int u, int v, const char *s, int max_w, uint16_t c)
{
    if (rdr_text_w(f, s) <= max_w) { rdr_text(f, u, v, s, -1, c); return; }

    /* walk codepoints, stop before the width is used up, leave room for "..." */
    int dots = rdr_text_w(f, "...");
    int budget = max_w - dots, used = 0, cut = 0;
    const char *p = s;
    while (*p) {
        const char *q = p;
        int cp = ui_utf8_next(&q);
        if (!cp) break;
        int adv = gof(f, ui_utf8_map(cp))->adv;
        if (used + adv > budget) break;
        used += adv;
        cut = (int)(q - s);
        p = q;
    }
    rdr_text(f, u, v, s, cut, c);
    rdr_text(f, u + used, v, "...", -1, c);
}

void rdr_text_c(const ui_font_t *f, int cu, int v, const char *s, uint16_t c)
{
    rdr_text(f, cu - rdr_text_w(f, s) / 2, v, s, -1, c);
}

void rdr_text_r(const ui_font_t *f, int right_u, int v, const char *s, uint16_t c)
{
    rdr_text(f, right_u - rdr_text_w(f, s), v, s, -1, c);
}

void rdr_blit(int u, int v, int w, int h, const uint16_t *px, int stride)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            put(u + i, v + j, px[(size_t)j * stride + i], 255);
}

void rdr_unmap(int x, int y, int *u, int *v)
{
    if (s_rot == 1)      { *u = y;       *v = 799 - x; }
    else if (s_rot == 3) { *u = 479 - y; *v = x;       }
    else                 { *u = x;       *v = y;       }
}

void rdr_text_just(const ui_font_t *f, int u, int v, const char *s, int n,
                   const uint8_t *styles, int st_off, uint8_t force, uint16_t c, int box_w)
{
    char tmp[512];
    if (n <= 0 || n >= (int)sizeof tmp) { rdr_text_run(f, u, v, s, n, styles, st_off, force, c); return; }
    memcpy(tmp, s, (size_t)n);
    tmp[n] = 0;

    int have = ui_utf8_w(f, tmp);
    int slack = box_w - have;
    int gaps = 0;
    for (int i = 0; i < n; i++) if (s[i] == ' ') gaps++;
    if (slack <= 0 || gaps <= 0) { rdr_text_run(f, u, v, s, n, styles, st_off, force, c); return; }

    int per = slack / gaps;
    if (per > 3) per = 3;                       /* a gap of more than 3 px reads as a hole */
    int extra = slack - per * gaps;

    const char *p = s, *end = s + n;
    int x = u;
    while (p < end) {
        const char *word = p;
        while (p < end && *p != ' ') p++;
        int wl = (int)(p - word);
        if (wl) rdr_text_run(f, x, v, word, wl, styles, st_off + (int)(word - s), force, c);
        memcpy(tmp, word, (size_t)wl); tmp[wl] = 0;
        x += ui_utf8_w(f, tmp);
        if (p < end) {                          /* the gap */
            int add = per + (extra > 0 ? 1 : 0);
            if (extra > 0) extra--;
            x += ui_utf8_w(f, " ") + add;
            p++;
        }
    }
}
