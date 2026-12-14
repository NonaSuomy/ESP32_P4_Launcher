/*
 * page.c — block layout and pagination.
 *
 * The page is built from these rules:
 *   - a block picks a face and a leading by kind, so the page has one hierarchy instead of three
 *     arbitrary sizes: chapter title, section heading, body, verse, small print
 *   - the block's own fields (from the stylesheet) move the first-line indent, the alignment and
 *     the space above and below
 *   - text wraps greedily at spaces, measuring whole words with ui_utf8_w
 *   - a '\n' inside a block is a forced break, which is how poems keep their line ends
 *   - a picture block is reserved its own height
 *   - a heading never lands in the last quarter of a page: it moves to the next one
 *
 * Everything is measured in the kit's glyph table, so what is laid out is what gets drawn.
 */
#include <stdlib.h>
#include <string.h>

#include "page.h"
#include "papp/fonts/ui_fonts_serif.h"
#include "papp/img.h"
#include "papp/fonts/ui_fonts_latin1.h"
#include "papp/papp.h"

/* Leading per face. The kit's line height is the glyph box; a page needs air on top of that. */
int page_leading(const ui_font_t *f)
{
    if (f == ui_large) return 66;
    if (f == ui_med || f == UI_MED_L1) return 46;
    return 34;                                  /* the small faces */
}

typedef struct {
    const ui_font_t *font;
    int gap_before, gap_after;
    int indent;          /* first-line indent */
    int left, right;     /* extra margins inside the text column */
    int center;
} style_t;

/* Any byte over 0x7F means the text needs the Latin-1 face: the ASCII faces answer '?' for
 * curly quotes, dashes and accented letters, and books are full of all three. */
static bool needs_latin1(const char *t)
{
    for (const unsigned char *p = (const unsigned char *)t; *p; p++)
        if (*p >= 0x80) return true;
    return false;
}

/* One step down, keeping the hierarchy: 44 -> 26 -> 18. */
static const ui_font_t *step_down(const ui_font_t *f)
{
    if (f == ui_large) return ui_med;
    if (f == ui_med) return ui_small;
    return f;
}

/* The text is set in a serif: a book is not chrome. Three sizes, and Latin-1 twins for the
 * curly quotes and dashes that prose is full of. */
static const ui_font_t *read_face(int size)
{
    return size == 0 ? UI_READ_S : size == 2 ? UI_READ_L : UI_READ;
}

static const ui_font_t *font_for(blk_kind_t k, int size)
{
    switch (k) {
    case BLK_HEAD1: return size == 2 ? UI_READ_L : UI_READ_L;   /* 34 px is the h1 */
    case BLK_HEAD2:
    case BLK_HEAD3: return size == 0 ? UI_READ : UI_READ_L;
    default:        return read_face(size);
    }
}

static void style_for(const blk_t *b, style_t *s, int font_size)
{
    s->font = font_for(b->kind, font_size);
    s->indent = 0;
    s->left = 0;
    s->right = 0;
    s->center = 0;
    switch (b->kind) {
    case BLK_HEAD1: s->gap_before = 20; s->gap_after = 8;  s->center = 1; break;
    case BLK_HEAD2: s->gap_before = 14; s->gap_after = 6;  s->center = 1; break;
    case BLK_HEAD3: s->gap_before = 30; s->gap_after = 6;  break;
    case BLK_POEM:  s->gap_before = 16; s->gap_after = 6;  s->left = 56; s->right = 56; break;
    case BLK_QUOTE: s->gap_before = 14; s->gap_after = 6;  s->left = 48; s->right = 48; break;
    case BLK_SMALL: s->gap_before = 10; s->gap_after = 4;  break;
    default:        s->gap_before = 12; s->gap_after = 0;  s->indent = 28; break;
    }

    /* what the stylesheet said, where it said anything */
    if (b->indent >= 0) s->indent = b->indent;
    if (b->before >= 0) s->gap_before = b->before;
    if (b->after >= 0)  s->gap_after = b->after;
    if (b->align == 1) s->center = 1;               /* 2 = justify: placed from the left */

    /* The chosen size moves the body; headings and verse step with it, so the page keeps its
     * proportions instead of turning into one size everywhere. */
    if (b->size_step < 0) s->font = step_down(s->font);
    if (b->size_step > 0 && s->font == UI_READ) s->font = UI_READ_L;
}

/* Measures a UTF-8 byte range by copying it: ui_utf8_w takes a NUL-terminated string. */
static int width_of(const ui_font_t *f, const char *s, int n, char *scratch, int cap)
{
    if (n >= cap) n = cap - 1;
    memcpy(scratch, s, (size_t)n);
    scratch[n] = 0;
    return ui_utf8_w(f, scratch);
}

int page_line_cap(void) { return PAGE_MAX_LINES; }

void page_free(layout_t *out)
{
    free(out->line);
    out->line = NULL;
    out->n = out->cap = 0;
}

/* Room for one more line: doubles the array, from 512 lines. 0 = no room (truncated set). */
static int room(layout_t *out)
{
    if (out->n < out->cap) return 1;
    if (out->cap >= PAGE_MAX_LINES) { out->truncated = 1; return 0; }
    int cap = out->cap ? out->cap * 2 : 512;
    if (cap > PAGE_MAX_LINES) cap = PAGE_MAX_LINES;
    pline_t *v = realloc(out->line, (size_t)cap * sizeof *v);
    if (!v) { out->truncated = 1; return 0; }
    out->line = v;
    out->cap = cap;
    return 1;
}

int page_layout(const doc_t *d, int w, int page_h, int font_size, layout_t *out)
{
    char scratch[512];
    int y = 0, first = 1;

    out->n = 0;
    out->truncated = 0;
    for (int b = 0; b < d->n; b++) {
        const blk_t *blk = &d->v[b];
        const char *t = blk->text;
        if (!t || !*t) continue;

        style_t st;
        style_for(blk, &st, font_size);
        const ui_font_t *f = st.font;
        if (needs_latin1(t)) {
            if (f == UI_READ_S) f = UI_READ_S_L1;
            else if (f == UI_READ_L) f = UI_READ_L_L1;
            else f = UI_READ_L1;
        }

        if (blk->kind == BLK_IMG) {              /* a picture keeps its own height */
            if (blk->img_w <= 0 || blk->img_h <= 0) continue;
            /* Reserve what the decoder will actually produce. TJpgDec halves, so the drawn size
             * is the source shifted down; only below 1/8 does img_downscale box-filter to the box,
             * and then the fit is exact. Reserving the fit when the decode returns 1/2 leaves a
             * hole under the picture. */
            int max_w = w, max_h = page_h / 2;
            int dw = 0, dh = 0;
            if (blk->img_png) papp_img_fit(blk->img_w, blk->img_h, max_w, max_h, &dw, &dh);
            else              papp_img_fit_step(blk->img_w, blk->img_h, max_w, max_h, &dw, &dh);
            if (!room(out)) return (y + page_h - 1) / page_h;
            if (!first) y += 12;
            first = 0;
            int at = y % page_h;
            if (at + dh > page_h && at > page_h / 4) y += page_h - at;
            pline_t *ln = &out->line[out->n++];
            memset(ln, 0, sizeof *ln);
            ln->text = t;
            ln->img = 1;
            ln->img_w = (int16_t)dw;
            ln->img_h = (int16_t)dh;
            ln->blk = blk;
            ln->x = (w - dw) / 2;
            ln->y = y;
            ln->font = f;
            y += dh + 12;
            papp_log("layout: picture page=%d y=%d h=%d", ln->y / page_h, ln->y, dh);
            continue;
        }

        bool heading = (blk->kind == BLK_HEAD1 || blk->kind == BLK_HEAD2 || blk->kind == BLK_HEAD3);
        int lead = page_leading(f);
        int max_w = w - st.left - st.right;

        /* Orphans: a heading that would start in the last quarter of a page starts the next one,
         * and a paragraph needs room for at least two lines. */
        int at = y % page_h;
        int need = lead * 2;
        if (!first && at > page_h - need && at + st.gap_before + need > page_h)
            y += page_h - at;

        if (blk->new_page && y > 0) y = ((y + page_h - 1) / page_h) * page_h;
        if (!first) y += st.gap_before;
        first = 0;

        int start_off = 0;
        int x = st.left + st.indent;
        int limit = max_w - st.indent;
        const char *p = t;

        while (*p) {
            if (!room(out)) return (y + page_h - 1) / page_h;

            const char *line_start = p;
            int line_w = 0;
            int width_now = limit;
            const char *q = p;
            const char *fitted = p;

            while (*q) {
                if (*q == '\n') break;
                const char *word = q;
                while (*q && *q != ' ' && *q != '\n') q++;
                int ww = width_of(f, word, (int)(q - word), scratch, sizeof scratch);
                int space_w = (line_w > 0) ? width_of(f, " ", 1, scratch, sizeof scratch) : 0;
                if (line_w > 0 && line_w + space_w + ww > width_now) break;
                line_w += space_w + ww;
                fitted = q;
                if (*q == ' ') q++;
            }

            pline_t *ln = &out->line[out->n++];
            ln->text = line_start;
            ln->len = (int)(fitted - line_start);
            ln->off = (int)(line_start - t);
            ln->x = st.center ? st.left + (max_w - line_w) / 2 : x;
            ln->y = y;
            ln->font = f;
            ln->blk = blk;
            ln->img = 0;
            ln->justify = 0;
            ln->box_w = (int16_t)width_now;                 /* an indented first line is shorter */

            while (ln->len > 0 && (ln->text[ln->len - 1] == ' ' || ln->text[ln->len - 1] == '\n'))
                ln->len--;

            /* a justified block fills every line but the one that ends it */
            if (blk->align == 2 && *fitted && *fitted != '\n')
                ln->justify = 1;

            y += lead;
            p = fitted;
            if (*p == '\n') p++;
            while (*p == ' ') p++;
            x = st.left;
            limit = max_w;
            (void)start_off;
            (void)heading;
        }
        y += st.gap_after;
    }
    return (y + page_h - 1) / page_h;
}
