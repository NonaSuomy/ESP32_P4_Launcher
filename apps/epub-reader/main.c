/*
 * EPUB reader — a library of the EPUBs on the card, and the reader itself.
 *
 *   /sd/books/<name>.epub                         the library
 *   argv[1] = path [chapter] [page] [text size]    opens one book directly
 *
 * The container, the text, the layout, pagination and pictures live in epub.c, doc.c, page.c and
 * img.c. Drawing goes through rdr.c, which takes page coordinates and maps them onto the surface:
 * the identity in landscape, a quarter turn in portrait, so the reader has a portrait page on a
 * panel the launcher cannot rotate.
 *
 *   library   up / down select, A or a tap opens a book
 *   reader    left / right page, L1 / R1 chapter, L2 / R2 text size, Y rotate, B library
 *   either    start or the x at the top right exits
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "papp/papp.h"
#include "papp/ui.h"
#include "epub.h"
#include "doc.h"
#include "page.h"
#include "papp/img.h"
#include "rdr.h"
#include "lib.h"
#include "state.h"
#include "gesture.h"

#define APP_ID   "reader.epub"
#define APP_NAME "EPUB Reader"
#define BOOK_DIR "/sd/books"

PAPP_MANIFEST(.id = APP_ID, .name = APP_NAME, .version = PAPP_APP_VERSION, .main_stack = 32768);

#ifdef READER_SHOT
/* Capture the first frame to /sd/shot.bin (build with -DREADER_SHOT) for screenshots on a PC. */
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
    papp_delay_ms(1200);      /* let the card settle: an app that exits at once can lose the tail */
}
#else
#define shot_dump() ((void)0)
#endif

enum { MODE_LIB, MODE_READ };

static epub_t g_book;
static doc_t  g_doc;
static layout_t g_layout;
static bool g_cover;          /* this chapter is the cover page: no text, the book names a cover */
static int g_mode = MODE_LIB;
static int g_chapter;
static int g_page, g_pages, g_font;      /* text size: 0 small, 1 medium, 2 large */
static int g_rot;                        /* 0 landscape, 1 portrait 90 CW, 3 90 CCW */
static char g_title[96];
static char g_path[192];
static char g_short[96];      /* the title without the translator note */       /* the book open in the reader */
static bool g_open, g_quit;
static int  g_msg;

static bool g_kbd;                /* a physical keyboard is attached */
static bool g_mouse;              /* a mouse is attached, and where its pointer is */
static int  g_ptr_x = -1, g_ptr_y = -1;

static int g_sel, g_top, g_search;

/* Reading themes: the kit swaps all thirteen palette entries at once, so the reader only says
 * which set it wants. Paper is the one people expect from a book. */
static ui_theme_t g_dark, g_light;
static int g_theme = 1;                    /* 0 paper, 1 dark */


static void tap(int u, int v);          /* input layer, below the drawing code */
static void draw_pointer(void);
static uint16_t *g_img;                  /* the inline picture decoded for the page just drawn */
static char g_img_href[256];      /* as long as a resolved picture path */
static int g_img_w, g_img_h, g_img_stride;

static uint16_t *g_pane;                 /* the selected cover, decoded for the library pane */
static int g_pane_w, g_pane_h, g_pane_stride, g_pane_for = -1;

/* ── Geometry ───────────────────────────────────────────────────────────── */

/* Page size follows the rotation state, not the renderer: layout runs before any frame exists. */
static int page_w(void)   { return g_rot ? 480 : 800; }
static int page_h(void)   { return g_rot ? 800 : 480; }

static int geo_head(void) { return g_rot ? 40 : 44; }
static int geo_top(void)  { return g_rot ? 52 : 60; }
static int geo_foot(void) { return g_rot ? 764 : 442; }
static int geo_x0(void)   { return g_rot ? 36 : 64; }
static int geo_w(void)    { return page_w() - 2 * geo_x0(); }
static int geo_pageh(void){ return geo_foot() - geo_top() - 6; }

/* ── Library ───────────────────────────────────────────────────────────── */

static int g_sort;                  /* 0 as found, 1 by title, 2 by author */
static int g_view[LIB_MAX];        /* the entries as displayed: sorted, then filtered */
static int g_nview;
static char g_query[40];

static int lib_row_h(void)    { return g_rot ? 92 : 76; }
static int lib_list_y(void)   { return g_rot ? 52 : 56; }
static int lib_list_w(void)   { return g_rot ? page_w() - 72 : 452; }
static int lib_visible(void)  { return (geo_foot() - lib_list_y()) / lib_row_h(); }

static bool match(const char *hay, const char *needle)
{
    if (!*needle) return true;
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++)
        if (!strncasecmp(p, needle, n)) return true;
    return false;
}

/* Rebuilds the visible list: sort, then keep what the query matches in title or author. */
static void lib_refresh(void)
{
    g_nview = 0;
    for (int i = 0; i < lib_count(); i++) g_view[g_nview++] = i;

    for (int pass = 1; pass < g_nview; pass++) {          /* insertion sort: a few dozen entries */
        int k = g_view[pass], j = pass - 1;
        while (j >= 0) {
            const lib_entry_t *a = lib_at(g_view[j]), *b = lib_at(k);
            int c;
            if (g_sort == 1)      c = strcasecmp(a->title, b->title);
            else if (g_sort == 2) c = strcasecmp(a->author[0] ? a->author : "~", 
                                                 b->author[0] ? b->author : "~");
            else                  c = g_view[j] - k;
            if (c <= 0) break;
            g_view[j + 1] = g_view[j];
            j--;
        }
        g_view[j + 1] = k;
    }

    if (*g_query) {
        int w = 0;
        for (int i = 0; i < g_nview; i++) {
            const lib_entry_t *e = lib_at(g_view[i]);
            if (match(e->title, g_query) || match(e->author, g_query)) g_view[w++] = g_view[i];
        }
        g_nview = w;
    }
    if (g_sel >= g_nview) g_sel = g_nview ? g_nview - 1 : 0;
    if (g_sel < 0) g_sel = 0;

    /* the selection now points at a different book: the pane's cover is stale */
    free(g_pane);
    g_pane = NULL;
    g_pane_for = -1;
}

static const lib_entry_t *lib_shown(int k) { return (k >= 0 && k < g_nview) ? lib_at(g_view[k]) : NULL; }

static void pane_drop(void)
{
    free(g_pane);
    g_pane = NULL;
    g_pane_for = -1;
}

/* Decodes the selected cover once per selection change. */
static void pane_load(void)
{
    if (g_pane_for == g_sel) return;
    pane_drop();
    const lib_entry_t *e = lib_shown(g_sel);
    if (!e) return;
    g_pane = lib_cover(e, 170, 244, &g_pane_w, &g_pane_h, &g_pane_stride);
    g_pane_for = g_sel;
}

/* Draws text into the pane, breaking at spaces over at most max_lines lines. */
static int pane_text(const char *s, int x, int y, int w, int max_lines)
{
    int line = 0;
    while (*s && line < max_lines) {
        const char *p = s, *last_space = NULL, *q = p;
        int used = 0;
        while (*q) {
            while (*q && *q != ' ') q++;
            char tmp[128];
            int n = (int)(q - p);
            if (n >= (int)sizeof tmp) n = (int)sizeof tmp - 1;
            memcpy(tmp, p, (size_t)n);
            tmp[n] = 0;
            int wd = rdr_text_w(ui_small, tmp);
            if (used && wd > w) break;
            used = wd;
            if (*q == ' ') { last_space = q; q++; }
            if (!*q) last_space = q;
        }
        const char *end = (last_space && *q) ? last_space : q;
        if (end > s) {
            /* keep the last word on the line even when it overflows: fitted below */
            char tmp[160];
            int n = (int)(end - s);
            if (n >= (int)sizeof tmp) n = (int)sizeof tmp - 1;
            memcpy(tmp, s, (size_t)n);
            tmp[n] = 0;
            rdr_text_fit(ui_small, x, y, tmp, w, UI_C_DIM);
        }
        y += ui_line_h(ui_small) + 2;
        line++;
        s = end;
        while (*s == ' ') s++;
    }
    return y;
}

/* ── Search keyboard ───────────────────────────────────────────────────── */

static const char *const KB[3] = { "1234567890", "qwertyuiop", "asdfghjkl" };
static const char *const KB4[10] = { "z","x","c","v","b","n","m","del","space","ok" };

static int kb_w(void)  { return (page_w() - 28) / 10; }
static int kb_h(void)  { return g_rot ? 42 : 38; }
static int kb_y0(void) { return geo_foot() - 4 * kb_h() - 10; }

static void kb_draw(void)
{
    int kw = kb_w(), kh = kb_h(), y0 = kb_y0();
    int x0 = (page_w() - 10 * kw) / 2;

    rdr_fill(x0, y0 - 30, 10 * kw, 26, ui_mix(UI_C_BG, UI_C_BORDER, 90));
    rdr_text(ui_small, x0 + 6, y0 - 27, g_query, -1, UI_C_TEXT);

    for (int r = 0; r < 3; r++) {
        int n = (int)strlen(KB[r]);
        int rx = x0 + (10 - n) * kw / 2;
        for (int c = 0; c < n; c++) {
            int kx = rx + c * kw, ky = y0 + r * kh;
            rdr_fill(kx + 1, ky + 1, kw - 2, kh - 2, ui_mix(UI_C_BG, UI_C_TEXT, 26));
            char s[2] = { KB[r][c], 0 };
            rdr_text(ui_small, kx + kw / 2 - 5, ky + 9, s, -1, UI_C_TEXT);
        }
    }

    int ry = y0 + 3 * kh;
    for (int c = 0; c < 10; c++) {
        int kx = x0 + c * kw;
        rdr_fill(kx + 1, ry + 1, kw - 2, kh - 2, ui_mix(UI_C_BG, UI_C_TEXT, 26));
        rdr_text_fit(ui_small, kx + kw / 2 - rdr_text_w(ui_small, KB4[c]) / 2, ry + 9,
                     KB4[c], kw - 6, UI_C_TEXT);
    }
}

/* Returns 1 when the tap was consumed by the keyboard. */
static int kb_tap(int u, int v)
{
    int kw = kb_w(), kh = kb_h(), y0 = kb_y0();
    if (v < y0 || v >= y0 + 4 * kh) return 0;
    int x0 = (page_w() - 10 * kw) / 2;
    int row = (v - y0) / kh;
    int col = (u - x0) / kw;

    const char *ch = NULL;
    if (row < 3) {
        int n = (int)strlen(KB[row]);
        int rx = (10 - n) / 2;
        if (col >= rx && col < rx + n) ch = &KB[row][col - rx];
    } else if (col >= 0 && col < 10) {
        ch = KB4[col];
    }
    if (!ch) return 1;

    if (!strcmp(ch, "del")) {
        size_t n = strlen(g_query);
        if (n) g_query[n - 1] = 0;
    } else if (!strcmp(ch, "ok")) {
        g_search = 0;
    } else if (!strcmp(ch, "space")) {
        size_t n = strlen(g_query);
        if (n + 2 < sizeof g_query) { g_query[n] = ' '; g_query[n + 1] = 0; }
    } else if (ch[1] == 0) {
        size_t n = strlen(g_query);
        if (n + 2 < sizeof g_query) { g_query[n] = ch[0]; g_query[n + 1] = 0; }
    } else {
        /* zxcvbnm: a string of single letters across seven keys */
        int idx = col - 1;                       /* 10 columns, 7 letters centred */
        if (idx >= 0 && idx < 7) {
            size_t n = strlen(g_query);
            if (n + 2 < sizeof g_query) { g_query[n] = ch[idx]; g_query[n + 1] = 0; }
        }
    }
    lib_refresh();
    pane_load();
    return 1;
}

static void draw_library(void)
{
    int x0 = 36;
    int list_w = lib_list_w();
    int row_h = lib_row_h();
    int y = lib_list_y();
    int n = lib_count();

    char head[96];
    static const char *const sort_name[] = { "as found", "title", "author" };
    if (*g_query)
        snprintf(head, sizeof head, "%d of %d books  \"%s\"", g_nview, n, g_query);
    else
        snprintf(head, sizeof head, "%d book%s  %s", n, n == 1 ? "" : "s", sort_name[g_sort]);
    rdr_text(ui_small, x0, 14, "Library", -1, UI_C_DIM);
    rdr_text_r(ui_small, page_w() - x0 - 26, 14, head, UI_C_DIM);
    rdr_text(ui_small, page_w() - x0 - 12, 14, "x", -1, UI_C_FAINT);
    rdr_fill(x0, geo_head(), page_w() - 2 * x0, 1, UI_C_BORDER);

    if (!n) {
        rdr_text_c(ui_med, page_w() / 2, page_h() / 2 - 16, "No EPUBs in " BOOK_DIR, UI_C_RED);
        return;
    }
    if (!g_nview) {
        rdr_text_c(ui_med, page_w() / 2, page_h() / 2 - 16, "Nothing matches", UI_C_DIM);
    }

    int vis = lib_visible();
    if (g_search && !g_kbd) vis = (kb_y0() - lib_list_y()) / row_h;
    if (g_sel < g_top) g_top = g_sel;
    if (g_sel >= g_top + vis) g_top = g_sel - vis + 1;

    for (int k = 0; k < vis && g_top + k < g_nview; k++) {
        int i = g_top + k;
        const lib_entry_t *e = lib_shown(i);
        int ry = y + k * row_h;
        int rh = row_h - 8;
        bool sel = (i == g_sel);

        if (sel) {
            rdr_fill(x0, ry, list_w, rh, ui_mix(UI_C_BG, UI_C_IN, 56));
            rdr_fill(x0, ry, 4, rh, UI_C_IN);
        }

        int tx = x0 + 12;
        if (e->thumb) {
            rdr_blit(x0 + 10, ry + 4, e->tw, e->th, e->thumb, e->tstride);
            tx = x0 + 10 + e->tw + 14;
        }

        int text_w = (g_rot ? page_w() - tx - 40 : page_w() - 36 - tx - 210);
        rdr_text_fit(ui_med, tx, ry + 2, e->title, text_w, UI_C_TEXT);
        if (e->author[0])
            rdr_text_fit(ui_small, tx, ry + 36, e->author, text_w, UI_C_DIM);

        if (g_rot) {
            char sub[64];
            snprintf(sub, sizeof sub, "%d chapters   %d KB", e->chapters, e->bytes / 1024);
            rdr_text(ui_small, tx, ry + 62, sub, -1, UI_C_FAINT);
        }
    }

    if (g_search && !g_kbd) {
        kb_draw();
    } else if (g_search) {                       /* a keyboard: the query line only */
        rdr_fill(x0, geo_foot() - 34, page_w() - 2 * x0, 26, ui_mix(UI_C_BG, UI_C_BORDER, 90));
        rdr_text(ui_small, x0 + 6, geo_foot() - 31, g_query, -1, UI_C_TEXT);
        rdr_text_r(ui_small, page_w() - x0 - 8, geo_foot() - 31, "esc to close", UI_C_FAINT);
    } else if (!g_rot && g_pane) {
        int pw = 170, px0 = page_w() - 36 - pw;
        int py0 = lib_list_y();
        rdr_blit(px0 + (pw - g_pane_w) / 2, py0, g_pane_w, g_pane_h, g_pane, g_pane_stride);
        const lib_entry_t *e = lib_shown(g_sel);
        if (e) {
            int ty = py0 + g_pane_h + 12;
            if (e->author[0]) ty = pane_text(e->author, px0, ty, pw, 2);
            char sub[64];
            snprintf(sub, sizeof sub, "%d chapters, %d KB", e->chapters, e->bytes / 1024);
            rdr_text(ui_small, px0, ty, sub, -1, UI_C_FAINT);
        }
    }

    rdr_fill(x0, geo_foot(), page_w() - 2 * x0, 1, UI_C_BORDER);
    const char *hint;
    if (g_search && g_kbd)       hint = "type to filter   esc closes";
    else if (g_search)           hint = "type to filter   ok to close   B cancels";
    else if (g_mouse)            hint = "click open   wheel scroll   right click back   start exit";
    else if (g_kbd)              hint = "up/down select   enter open   f search   esc back";
    else                         hint = "tap open   swipe scroll   L1/R1 sort   select search";
    rdr_text(ui_small, x0, geo_foot() + 8, hint, -1, UI_C_FAINT);
}

/* Saves the place. Called on anything that moves it; the file is a few hundred bytes. */
static void state_save(void)
{
    if (g_mode != MODE_READ || !g_open) return;
    state_put(g_path, g_chapter, g_page, g_pages, g_font, g_rot);
}

/* ── Reader ────────────────────────────────────────────────────────────── */

static void chapter_title(int index, char *out, size_t cap)
{
    const epub_item_t *it = epub_spine_item(&g_book, index);
    out[0] = 0;
    if (!it) return;
    char *html = NULL; size_t len = 0;
    if (epub_read(&g_book, it->href, &html, &len)) return;
    doc_t d;
    if (doc_parse(html, len, &d) == 0) {
        for (int i = 0; i < d.n; i++)
            if (d.v[i].kind == BLK_HEAD1 || d.v[i].kind == BLK_HEAD2) {
                snprintf(out, cap, "%s", d.v[i].text);
                char *nl = strchr(out, '\n');
                if (nl) *nl = 0;
                break;
            }
    }
    doc_free(&d);
    free(html);
    if (!out[0]) snprintf(out, cap, "Chapter %d", index);
}

/* Lays the document out for the current orientation and size, keeping the relative place. */
static void relayout(int keep)
{
    int approx = (keep && g_pages > 1) ? (g_page * 100) / (g_pages - 1) : 0;
    g_pages = page_layout(&g_doc, geo_w(), geo_pageh(), g_font, &g_layout);
    if (g_layout.truncated)
        papp_log("reader: chapter needs more than %d lines (or memory); tail dropped", page_line_cap());
    if (g_pages < 1) g_pages = 1;
    g_page = keep ? (approx * (g_pages - 1)) / 100 : 0;
}

/* Joins a picture's src with the chapter's directory and folds ".." — src is relative to the
 * chapter, while the zip is addressed from its root. */
static void resolve_src(const char *chapter_href, const char *src, char *out, size_t cap)
{
    char path[256];
    if (src[0] == '/') {
        snprintf(path, sizeof path, "%s", src + 1);
    } else {
        const char *slash = strrchr(chapter_href, '/');
        int dir = slash ? (int)(slash - chapter_href + 1) : 0;
        if (dir >= (int)sizeof path - 1) dir = (int)sizeof path - 2;
        memcpy(path, chapter_href, (size_t)dir);
        snprintf(path + dir, sizeof path - (size_t)dir, "%s", src);
    }

    /* normalise: drop "." segments, pop on ".." */
    char tmp[256];
    size_t o = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        const char *e = p;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - p);
        if (n == 0) break;
        if (n == 1 && p[0] == '.') { p = e; continue; }
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            while (o > 0 && tmp[o - 1] != '/') o--;
            if (o > 0) o--;
            p = e;
            continue;
        }
        if (o + n + 2 > sizeof tmp) break;
        memcpy(tmp + o, p, n);
        o += n;
        tmp[o++] = '/';
        p = e;
    }
    if (o > 0 && tmp[o - 1] == '/') o--;
    tmp[o] = 0;
    snprintf(out, cap, "%s", tmp);
}

/* A document with something to read: a block other than a picture, with a visible character. */
static bool doc_has_text(const doc_t *d)
{
    for (int i = 0; i < d->n; i++) {
        if (d->v[i].kind == BLK_IMG || !d->v[i].text) continue;
        for (const char *c = d->v[i].text; *c; c++)
            if (*c != ' ' && *c != '\n') return true;
    }
    return false;
}

/* The cover page: no text, and any picture on it is the book's cover image (a plate page in the
 * middle of a book has no text either, but shows its own picture). Picture hrefs must already be
 * resolved, as load_chapter does. */
static bool doc_is_cover(const doc_t *d)
{
    if (!g_book.cover_href[0] || doc_has_text(d)) return false;
    for (int i = 0; i < d->n; i++)
        if (d->v[i].kind == BLK_IMG && d->v[i].text && strcmp(d->v[i].text, g_book.cover_href))
            return false;
    return true;
}

static void load_chapter(int index)
{
    doc_free(&g_doc);
    memset(&g_doc, 0, sizeof g_doc);
    if (index < 0 || index >= g_book.n_spine) { g_open = false; g_msg = 2; return; }

    const epub_item_t *it = epub_spine_item(&g_book, index);
    char *html = NULL; size_t len = 0;
    if (epub_read(&g_book, it->href, &html, &len)) { g_open = false; g_msg = 3; return; }
    int rc = doc_parse(html, len, &g_doc);
    free(html);
    if (rc) { g_open = false; g_msg = 4; return; }

    /* pictures: the source size decides the height the layout will reserve, so it is read here,
     * before pagination, from the JPEG header alone (no decoding) */
    for (int i = 0; i < g_doc.n; i++) {
        blk_t *b = &g_doc.v[i];
        if (b->kind != BLK_IMG) continue;
        b->img_w = b->img_h = 0;
        char path[256];
        resolve_src(it->href, b->text, path, sizeof path);
        char *resolved = malloc(strlen(path) + 1);   /* the block owns its href */
        if (resolved) { strcpy(resolved, path); free(b->text); b->text = resolved; }
        char *jpg = NULL; size_t len = 0;
        if (epub_read(&g_book, path, &jpg, &len) == 0) {
            int iw = 0, ih = 0;
            if (papp_img_size(jpg, len, &iw, &ih) == 0) {
                b->img_w = (int16_t)iw; b->img_h = (int16_t)ih;
                b->img_png = (len > 4 && ((const unsigned char *)jpg)[1] == 'P');
            }
            papp_log("reader: picture %s, %d bytes, %dx%d", path, (int)len, iw, ih);
            free(jpg);
        } else {
            papp_log("reader: picture %s could not be read", path);
        }
    }

    g_chapter = index;
    g_open = true;
    /* A cover wrapper is a page with no text (often an SVG <image> the parser doesn't draw): show
     * the book's cover image there instead, wherever it sits in the spine. */
    g_cover = doc_is_cover(&g_doc);
    relayout(0);
    chapter_title(index, g_title, sizeof g_title);
    if (g_cover && g_book.title[0])
        snprintf(g_title, sizeof g_title, "%.*s", (int)sizeof g_title - 1, g_book.title);
    state_save();
}

/* The first document that carries text: a cover wrapper is an SVG page with nothing to read.
 * Looks at the first few only (each is decompressed and parsed); else the start of the spine. */
static int first_text_chapter(void)
{
    for (int i = 0; i < g_book.n_spine && i < 8; i++) {
        const epub_item_t *it = epub_spine_item(&g_book, i);
        char *html = NULL; size_t len = 0;
        if (!it || epub_read(&g_book, it->href, &html, &len)) continue;
        doc_t d;
        bool text = doc_parse(html, len, &d) == 0 && doc_has_text(&d);
        doc_free(&d);
        free(html);
        if (text) return i;
    }
    return 0;
}

static void close_book(void)
{
    state_save();
    doc_free(&g_doc);
    memset(&g_doc, 0, sizeof g_doc);
    epub_close(&g_book);
    memset(&g_book, 0, sizeof g_book);
    page_free(&g_layout);
    g_cover = false;
    g_open = false;
    g_mode = MODE_LIB;
}

static void open_book(const char *path)
{
    memset(&g_book, 0, sizeof g_book);
    g_mode = MODE_READ;
    g_msg = 0;
    if (epub_open(&g_book, path)) { g_msg = 1; g_open = false; return; }
    if (g_book.truncated) papp_log("reader: spine cut at %d documents", EPUB_MAX_SPINE);

    snprintf(g_path, sizeof g_path, "%s", path);
    {
        /* Gutenberg writes "Title / translator" into dc:title; the header wants the title */
        char *sep = strstr(g_book.title, " / ");
        int n = sep ? (int)(sep - g_book.title) : (int)strlen(g_book.title);
        if (n > (int)sizeof g_short - 1) n = (int)sizeof g_short - 1;
        snprintf(g_short, sizeof g_short, "%.*s", n, g_book.title);
    }

    int ch = -1, pg = 0, pgs = 0, font = g_font, rot = g_rot;
    int have = state_get(path, &ch, &pg, &pgs, &font, &rot);
    if (have) {
        /* a state line written by another version must not change the geometry out from under
         * the layout: keep only values this build understands */
        if (font >= 0 && font <= 2) g_font = font;
        if (rot == 0 || rot == 1 || rot == 3) g_rot = rot;
        if (ch < 0 || ch >= g_book.n_spine) ch = first_text_chapter();
    }

    load_chapter(have ? ch : first_text_chapter());
    if (have && g_open)
        g_page = pgs > 1 ? (pg * g_pages) / pgs : pg;   /* same fraction of a different layout */
    if (g_page >= g_pages) g_page = g_pages - 1;
    if (g_page < 0) g_page = 0;                     /* a corrupt state line */
}

static void draw_cover(int w, int top, int h)
{
    if (!g_book.cover_href[0]) return;
    char *jpg = NULL; size_t len = 0;
    if (epub_read(&g_book, g_book.cover_href, &jpg, &len)) return;

    uint16_t *px = NULL; int iw = 0, ih = 0, stride = 0;
    int rc = papp_img_decode(jpg, len, w, h, &px, &iw, &ih, &stride);
    if (rc) papp_log("reader: cover decode failed %d", rc);
    if (rc == 0) {
        rdr_blit((page_w() - iw) / 2, top + (h - ih) / 2, iw, ih, px, stride);
        free(px);
    }
    free(jpg);
}

/* Decodes one inline picture, keeping the last one: a page usually holds one, and redrawing the
 * same page must not read the file again. */
static void img_drop(void)
{
    free(g_img);
    g_img = NULL;
    g_img_href[0] = 0;
}

static const uint16_t *img_for(const char *href, int box_w, int box_h, int *w, int *h, int *stride)
{
    if (strcmp(g_img_href, href)) {                 /* once per picture, failed ones included */
        img_drop();
        char *jpg = NULL; size_t len = 0;
        if (epub_read(&g_book, href, &jpg, &len) == 0) {
            papp_img_decode(jpg, len, box_w, box_h, &g_img, &g_img_w, &g_img_h, &g_img_stride);
            free(jpg);
        }
        snprintf(g_img_href, sizeof g_img_href, "%s", href);
        if (g_img) papp_log("reader: drew %s at %dx%d", href, g_img_w, g_img_h);
        else       papp_log("reader: picture %s did not decode", href);
    }
    if (!g_img) return NULL;
    *w = g_img_w; *h = g_img_h; *stride = g_img_stride;
    return g_img;
}

static void draw_reader(void)
{
    if (g_msg) {
        static const char *const msg[] = { "", "Book could not be opened", "No chapters in this book",
                                           "Chapter could not be read", "Chapter could not be parsed" };
        rdr_text(ui_small, geo_x0(), 18, APP_NAME, -1, UI_C_DIM);
        rdr_fill(geo_x0(), geo_head(), geo_w(), 1, UI_C_BORDER);
        rdr_text_c(ui_med, page_w() / 2, page_h() / 2 - 16, msg[g_msg], UI_C_RED);
        return;
    }

    char status[32];
    snprintf(status, sizeof status, "%s%d / %d", (g_layout.truncated || g_book.truncated) ? "cut  " : "",
             g_page + 1, g_pages);
    int hh = ui_line_h(ui_small);
    rdr_text_fit(ui_small, geo_x0(), (geo_head() - hh) / 2 + 2,
                 g_short[0] ? g_short : g_title, page_w() - 2 * geo_x0() - 110, UI_C_DIM);
    rdr_text_r(ui_small, page_w() - geo_x0() - 26, (geo_head() - hh) / 2 + 2, status, UI_C_DIM);
    rdr_text(ui_small, page_w() - geo_x0() - 12, (geo_head() - hh) / 2 + 2, "x", -1, UI_C_FAINT);
    rdr_fill(geo_x0(), geo_head(), geo_w(), 1, UI_C_BORDER);

    if (g_cover) {
        draw_cover(geo_w(), geo_top(), geo_pageh());
    } else {
        int y0 = g_page * geo_pageh();
        for (int i = 0; i < g_layout.n; i++) {
            const pline_t *ln = &g_layout.line[i];
            if (ln->y >= y0 + geo_pageh()) continue;
            if (ln->y + (ln->img ? ln->img_h : page_leading(ln->font)) <= y0) continue;

            if (ln->img) {
                int iw = ln->img_w, ih = ln->img_h, is = 0;
                const uint16_t *px = img_for(ln->text, geo_w(), geo_pageh() / 2, &iw, &ih, &is);
                if (px)
                    rdr_blit(geo_x0() + ln->x + (ln->img_w - iw) / 2, geo_top() + (ln->y - y0),
                             iw, ih, px, is);
                continue;
            }

            uint8_t force = 0;
            if (ln->blk) {
                if (ln->blk->force_bold) force |= STY_BOLD;
                if (ln->blk->force_ital) force |= STY_ITAL;
            }
            if (ln->justify)
                rdr_text_just(ln->font, geo_x0() + ln->x, geo_top() + (ln->y - y0), ln->text,
                              ln->len, ln->blk ? ln->blk->style : NULL, ln->off, force,
                              UI_C_TEXT, ln->box_w);
            else
                rdr_text_run(ln->font, geo_x0() + ln->x, geo_top() + (ln->y - y0), ln->text, ln->len,
                             ln->blk ? ln->blk->style : NULL, ln->off, force, UI_C_TEXT);
        }
    }

    /* the hint follows the devices present: a touch user is not helped by a list of buttons */
    static const char *const size_name[] = { "small", "medium", "large" };
    char hint[160];
    if (g_mouse)
        snprintf(hint, sizeof hint, "click page   wheel page   right click library   -/= %s",
                 size_name[g_font]);
    else if (g_kbd)
        snprintf(hint, sizeof hint, "left/right page   pgup/pgdn chapter   -/= %s   esc library",
                 size_name[g_font]);
    else
        snprintf(hint, sizeof hint, "tap or swipe page   L/R page   L1/R1 chapter   L2/R2 %s   B library",
                 size_name[g_font]);
    rdr_fill(geo_x0(), geo_foot(), geo_w(), 1, UI_C_BORDER);
    rdr_text(ui_small, geo_x0(), geo_foot() + 8, hint, -1, UI_C_FAINT);
}

static void draw(papp_surface_t *s)
{
    ui_begin(s);
    int stride = 0;
    uint16_t *px = ui_pixels(&stride);
    rdr_begin(px, stride, g_rot);
    if (g_mode == MODE_LIB) draw_library();
    else draw_reader();
    draw_pointer();
    ui_end(s);
}

static void theme_apply(void) { ui_set_theme(g_theme ? &g_dark : &g_light); }

static void theme_build(void)
{
    g_dark = ui_theme;                     /* whatever the kit default is */
    g_light.bg     = UI_RGB(0xF7F3E8);     /* paper */
    g_light.panel  = UI_RGB(0xEFE8D8);
    g_light.raised = UI_RGB(0xE6DDCA);
    g_light.border = UI_RGB(0xCFC4AC);
    g_light.text   = UI_RGB(0x1C1A16);
    g_light.dim    = UI_RGB(0x55504A);
    g_light.faint  = UI_RGB(0x8A8277);
    g_light.blue   = UI_RGB(0x2A5C8A);
    g_light.green  = UI_RGB(0x2F6B46);
    g_light.orange = UI_RGB(0xA05A12);
    g_light.red    = UI_RGB(0xA02A2A);
    g_light.in     = UI_RGB(0xFFFFFF);
    g_light.out    = UI_RGB(0x2A2620);
}

static void theme_toggle(void)
{
    g_theme = !g_theme;
    theme_apply();
    state_put("*settings", 0, 0, 0, 0, g_theme);
}

static void set_font(int size)
{
    if (size < 0) size = 2;
    if (size > 2) size = 0;
    if (size == g_font) return;
    g_font = size;
    if (g_mode == MODE_READ && g_open) { relayout(1); state_save(); }
}

static void set_rotation(int rot)
{
    if (rot == g_rot) return;
    g_rot = rot;
    pane_drop();
    pane_load();
    if (g_mode == MODE_READ && g_open) { relayout(1); state_save(); }
}

static void turn(int delta)
{
    if (!g_open) return;
    int p = g_page + delta;
    if (p < 0) {
        if (g_chapter > 0) { load_chapter(g_chapter - 1); g_page = g_pages - 1; }
        return;
    }
    if (p >= g_pages) {
        if (g_chapter < g_book.n_spine - 1) load_chapter(g_chapter + 1);
        return;
    }
    g_page = p;
    state_save();
}

static void select_lib(int delta)
{
    if (!g_nview) return;
    g_sel = (g_sel + delta + g_nview) % g_nview;
    pane_load();
}

static void open_selected(void)
{
    const lib_entry_t *e = lib_shown(g_sel);
    if (e) open_book(e->path);
}

/* HID usages this reader answers to (USB HID Usage Tables, keyboard page). */
#define K_ENTER 0x28
#define K_ESCAPE 0x29
#define K_BACKSPACE 0x2A
#define K_SPACE 0x2C
#define K_MINUS 0x2D
#define K_EQUAL 0x2E
#define K_F 0x09
#define K_D 0x07
#define K_R 0x15
#define K_HOME 0x4A
#define K_PAGEUP 0x4B
#define K_END 0x4D
#define K_PAGEDOWN 0x4E
#define K_RIGHT 0x4F
#define K_LEFT 0x50
#define K_DOWN 0x51
#define K_UP 0x52


/* ── The actions, whatever produced them ───────────────────────────────── */

static void act_back(void)
{
    if (g_mode == MODE_LIB) {
        if (g_search) { g_search = 0; g_query[0] = 0; lib_refresh(); pane_load(); }
        return;
    }
    close_book();
}

static void act_activate(void)
{
    if (g_mode == MODE_LIB) open_selected();
}

static void act_move(int delta)
{
    if (g_mode == MODE_LIB) select_lib(delta);
    else turn(delta);
}

static void act_sort(int delta)
{
    if (g_mode != MODE_LIB) return;
    g_sort = (g_sort + (delta > 0 ? 1 : 2)) % 3;
    lib_refresh();
    pane_load();
}

static void act_chapter(int delta)
{
    int to = g_chapter + delta;                     /* past either end of the book: stay */
    if (g_mode == MODE_READ && g_open && to >= 0 && to < g_book.n_spine) load_chapter(to);
}

static void act_font(int delta) { set_font(g_font + delta); }

static void act_rotate(void) { set_rotation(g_rot == 0 ? 1 : (g_rot == 1 ? 3 : 0)); }

static void act_search(void)
{
    if (g_mode != MODE_LIB) return;
    g_search = !g_search;
    if (!g_search) g_query[0] = 0;
    lib_refresh();
    pane_load();
}

/* A character typed into the search box. */
static void search_type(int ch)
{
    if (!g_search) return;
    size_t n = strlen(g_query);
    if (ch == 8) {                                   /* backspace */
        if (n) g_query[n - 1] = 0;
    } else if (ch >= 32 && ch < 127 && n + 2 < sizeof g_query) {
        g_query[n] = (char)ch;
        g_query[n + 1] = 0;
    }
    lib_refresh();
    pane_load();
#ifdef KEY_DEBUG
    papp_log("search \"%s\" -> %d of %d", g_query, g_nview, lib_count());
#endif
}

/* ── Pad ───────────────────────────────────────────────────────────────── */

static void input_pad(void)
{
    static uint32_t prev;
    papp_gamepad_t gp = { 0 };
    if (!papp_input_gamepad(0, &gp)) { prev = 0; return; }
    uint32_t pressed = gp.buttons & ~prev;
    prev = gp.buttons;
    if (!pressed) return;

    if (pressed & (PAPP_BTN_START | PAPP_BTN_X)) { g_quit = true; return; }
    if (pressed & PAPP_BTN_Y) act_rotate();
    if (pressed & PAPP_BTN_B) { act_back(); return; }

    if (g_mode == MODE_LIB) {
        if (pressed & PAPP_BTN_UP)   act_move(-1);
        if (pressed & PAPP_BTN_DOWN) act_move(1);
        if (pressed & PAPP_BTN_A)    act_activate();
        if (pressed & PAPP_BTN_L1)   act_sort(-1);
        if (pressed & PAPP_BTN_R1)   act_sort(1);
        if (pressed & PAPP_BTN_SELECT) act_search();
    } else {
        if (pressed & PAPP_BTN_LEFT)  act_move(-1);
        if (pressed & PAPP_BTN_RIGHT) act_move(1);
        if (pressed & PAPP_BTN_L1)    act_chapter(-1);
        if (pressed & PAPP_BTN_R1)    act_chapter(1);
        if (pressed & PAPP_BTN_L3)    theme_toggle();
        if (pressed & PAPP_BTN_L2)    act_font(-1);
        if (pressed & PAPP_BTN_R2)    act_font(1);
    }
}

/* ── Keyboard ────────────────────────────────────────────────────────────
 * Key events carry both the HID usage and, for a US layout, the character. Navigation is by
 * usage; typing goes straight into the search box. */

static void input_keys(void)
{
    papp_input_event_t ev;
    while (papp_input_poll_event(&ev)) {
        if (ev.type == PAPP_EV_DEVICE_ADDED) { if (ev.device == 0xFF) g_kbd = true; continue; }
        if (ev.type == PAPP_EV_DEVICE_REMOVED) { if (ev.device == 0xFF) g_kbd = false; continue; }
        if (ev.type != PAPP_EV_KEY_DOWN) continue;
#ifdef KEY_DEBUG
        papp_log("key dev=%02X code=%02X text=%04X mods=%02X", ev.device, ev.code, ev.text, ev.mods);
#endif
        if (ev.device == 0xFF) g_kbd = true;

        if ((ev.mods & (PAPP_MOD_LCTRL | PAPP_MOD_RCTRL)) && (ev.code == K_F || ev.code == K_R)) {
            if (ev.code == K_F) act_search(); else act_rotate();
            continue;
        }

        switch (ev.code) {
        case K_RIGHT:  act_move(1); break;
        case K_LEFT:   act_move(-1); break;
        case K_DOWN:   act_move(1); break;
        case K_UP:     act_move(-1); break;
        case K_PAGEDOWN: act_chapter(1); break;
        case K_PAGEUP:   act_chapter(-1); break;
        case K_HOME:   if (g_mode == MODE_READ && g_open) { load_chapter(first_text_chapter()); } break;
        case K_END:    if (g_mode == MODE_READ && g_open) load_chapter(g_book.n_spine - 1); break;
        case K_ENTER:
        case K_SPACE:  act_activate(); break;
        case K_ESCAPE: act_back(); break;
        case K_BACKSPACE:
            if (g_search) search_type(8);
            else act_back();
            break;
        case K_MINUS:  act_font(-1); break;
        case K_EQUAL:  act_font(1); break;
        case K_D:      theme_toggle(); break;
        default:
            if (g_search && ev.text >= 32 && ev.text < 127) search_type(ev.text);
            else if (!g_search && ev.code == K_R) act_rotate();
            else if (!g_search && ev.code == K_F) act_search();
            break;
        }
    }
}

/* ── Mouse ────────────────────────────────────────────────────────────────
 * Counts are taken as pixels: the panel is 800x480 and a mouse reports about one count per pixel.
 * The pointer is drawn so that a mouse user can see where a click will land. */

static void input_mouse(void)
{
    papp_mouse_t m;
    g_mouse = papp_input_mouse(&m);
    if (!g_mouse) { g_ptr_x = -1; return; }

    if (g_ptr_x < 0) { g_ptr_x = page_w() / 2; g_ptr_y = page_h() / 2; }   /* first sight: centre */
    g_ptr_x += m.dx;
    g_ptr_y += m.dy;
    if (g_ptr_x < 0) g_ptr_x = 0;
    if (g_ptr_y < 0) g_ptr_y = 0;
    if (g_ptr_x >= page_w()) g_ptr_x = page_w() - 1;
    if (g_ptr_y >= page_h()) g_ptr_y = page_h() - 1;

    if (m.clicks & PAPP_MOUSE_RIGHT) { act_back(); return; }
    if (m.clicks & PAPP_MOUSE_LEFT) { tap(g_ptr_x, g_ptr_y); return; }

    if (m.wheel) {
        int step = m.wheel > 0 ? -1 : 1;                  /* + = away from the user = back, up */
        int n = m.wheel > 0 ? m.wheel : -m.wheel;
        if (n > 3) n = 3;
        for (int i = 0; i < n; i++) act_move(step);
    }
}

/* ── Touch ────────────────────────────────────────────────────────────────
 * A touch is judged when it lifts: a short still touch is a tap, a sideways drag turns the page,
 * a vertical drag moves through the list. Judging on release means a drag never fires a tap. */

typedef struct {
    uint8_t id;
    bool used, seen;
    int x0, y0, x1, y1;
} ttrack_t;

static ttrack_t g_track[4];

static void input_touch(papp_surface_t *s)
{
    papp_touch_point_t p[4];
    int n = papp_disp_touch(s, p, 4);
    if (n > 4) n = 4;

    for (int i = 0; i < 4; i++) g_track[i].seen = false;

    for (int i = 0; i < n; i++) {
        int u, v;
        rdr_unmap(p[i].x, p[i].y, &u, &v);
        ttrack_t *t = NULL;
        for (int k = 0; k < 4; k++) if (g_track[k].used && g_track[k].id == p[i].id) { t = &g_track[k]; break; }
        if (!t) {
            for (int k = 0; k < 4; k++) if (!g_track[k].used) { t = &g_track[k]; break; }
            if (!t) continue;
            t->used = true;
            t->id = p[i].id;
            t->x0 = u; t->y0 = v;
        }
        t->x1 = u; t->y1 = v;
        t->seen = true;
    }

    for (int k = 0; k < 4; k++) {
        ttrack_t *t = &g_track[k];
        if (!t->used || t->seen) continue;

        switch (gesture_classify(t->x1 - t->x0, t->y1 - t->y0)) {
        case GESTURE_TAP:   tap(t->x0, t->y0); break;
        case GESTURE_LEFT:  if (g_mode == MODE_READ) turn(1); break;
        case GESTURE_RIGHT: if (g_mode == MODE_READ) turn(-1); break;
        case GESTURE_UP:    if (g_mode == MODE_LIB) act_move(1); break;
        case GESTURE_DOWN:  if (g_mode == MODE_LIB) act_move(-1); break;
        default: break;
        }
        t->used = false;
    }
}

/* A tap in page coordinates: the mapping from the panel is done by rdr_unmap. */
static void tap(int u, int v)
{
    int w = page_w();
    if (g_mode == MODE_READ && v < geo_head() && u > w - 82 && u < w - 54) { theme_toggle(); return; }
    if (v < geo_head()) {
        if (u > w - 34) { g_quit = true; return; }
        if (g_mode == MODE_READ && u > w - geo_x0() - 120) { act_font(1); return; }
        return;
    }

    if (g_mode == MODE_LIB) {
        if (g_search && kb_tap(u, v)) return;
        int row = (v - lib_list_y()) / lib_row_h();
        int i = g_top + row;
        if (i >= 0 && i < g_nview) { g_sel = i; pane_load(); open_selected(); }
        return;
    }

    if (u < w / 3) turn(-1);
    else if (u > (w * 2) / 3) turn(1);
}

/* The pointer, drawn last so nothing covers it. */
static void draw_pointer(void)
{
    if (!g_mouse || g_ptr_x < 0) return;
    int x = g_ptr_x, y = g_ptr_y;
    rdr_fill(x, y, 2, 14, UI_C_TEXT);
    rdr_fill(x, y, 9, 2, UI_C_TEXT);
    rdr_fill(x + 2, y + 2, 5, 5, UI_C_OUT);
}

int main(int argc, char **argv)
{
    papp_surface_t *s = ui_open();
    if (!s) return 1;

    theme_build();
    int saved_theme = 1;
    if (state_get("*settings", NULL, NULL, NULL, NULL, &saved_theme))   /* state_get returns 1 when found */
        g_theme = saved_theme ? 1 : 0;
    theme_apply();
    papp_log("reader: theme %s", g_theme ? "dark" : "paper");

    lib_scan(BOOK_DIR);
    lib_refresh();
    pane_load();

#ifdef READER_SHOT_BOOK
    if (argc <= 1) { argc = 2; argv[1] = READER_SHOT_BOOK; }
#endif
    if (argc > 1) {
        open_book(argv[1]);
        if (argc > 2) { int ch = atoi(argv[2]); if (ch >= 0 && ch < g_book.n_spine) load_chapter(ch); }
        if (argc > 3) { int pg = atoi(argv[3]); if (pg >= 0 && pg < g_pages) g_page = pg; }
    }
#ifdef READER_SHOT_PAGE
    if (g_mode == MODE_READ && READER_SHOT_PAGE < g_pages) g_page = READER_SHOT_PAGE;
#endif
#ifdef READER_SHOT_COVER
    if (g_mode == MODE_READ) g_chapter = 0;
#endif
#ifdef READER_SHOT_LIB
    g_mode = MODE_LIB;
#endif
#ifdef READER_SHOT_SORT
    g_sort = READER_SHOT_SORT;
    lib_refresh();
    pane_load();
#endif
#ifdef READER_SHOT_KBD
    g_kbd = true;                     /* capture build: draw the keyboard-mode layout */
#endif
#ifdef READER_SHOT_SEARCH
    g_search = 1;
    snprintf(g_query, sizeof g_query, "%s", READER_SHOT_SEARCH);
    lib_refresh();
    pane_load();
#endif
#ifdef READER_SHOT_SEL
    g_sel = READER_SHOT_SEL;              /* which row the library screenshot shows selected */
    pane_load();
#endif
#ifdef READER_SHOT_ROT
    g_rot = READER_SHOT_ROT;
    if (g_open) relayout(1);
#endif
    if (argc > 4) set_font(atoi(argv[4]));

#ifdef READER_SHOT
    bool shot_done = false;
#endif
    while (!papp_exit_requested() && !g_quit) {
        if (papp_input_keyboard()) g_kbd = true;   /* attached now, or seen typing */
        input_pad();
        input_keys();
        input_mouse();
        input_touch(s);
        draw(s);

#ifdef READER_SHOT
        if (!shot_done) { shot_dump(); shot_done = true; }
        papp_delay_ms(50);          /* stay up: the capture is read while the app is still running */
#endif
    }

    close_book();
    lib_free();
    papp_disp_surface_destroy(s);
    return 0;
}
