/*
 * page.h — lay a parsed chapter out into lines, then cut those lines into pages.
 *
 * The kit's ui_flow_layout() takes one font for the whole text. A book mixes an h2 in 44 px with
 * body text in 26 px and poems in 18 px, so the wrap is done here: per block, greedy at spaces,
 * with the first-line indent only where the kind wants one.
 *
 * Widths come from the kit (ui_utf8_w), so the layout matches what drawing will produce — the same
 * glyph table, the same advances. Lines carry absolute y; a page is a slice of that list, which
 * means a paragraph can run across a page break without special cases.
 */
#ifndef PAGE_H
#define PAGE_H

#include <stdint.h>
#include "doc.h"
#include "papp/ui.h"

/* The line array grows with the chapter (PSRAM); this only stops a broken file from taking
 * all of it: 100000 lines is about 3.6 MB and a few thousand pages. */
#ifndef PAGE_MAX_LINES
#define PAGE_MAX_LINES 100000
#endif

typedef struct {
    const char *text;        /* into the block's text, not owned           */
    int len;                 /* bytes                                     */
    int off;                 /* byte offset of the line in the block text  */
    int x, y;                /* absolute, inside the content box          */
    const ui_font_t *font;
    const blk_t *blk;        /* for style flags and alignment              */
    uint8_t img;             /* 1: text is the picture's href              */
    uint8_t justify;         /* stretch the word gaps to the column        */
    int16_t box_w;           /* the column width a justified line fills     */
    int16_t img_w, img_h;
} pline_t;

typedef struct {
    pline_t *line;        /* n used, cap allocated (realloc'd by page_layout, page_free frees) */
    int n, cap;
    int truncated;        /* 1 when the chapter needed more than PAGE_MAX_LINES, or memory ran out */
} layout_t;

/* font_size: 0 small, 1 medium, 2 large — the body face; the rest steps with it.
 * A heading that would land in the last quarter of a page is moved to the next one.
 * Returns the page count for a box w wide and page_h tall. */
int page_layout(const doc_t *d, int w, int page_h, int font_size, layout_t *out);

/* Most lines a layout will hold, so a caller can report a truncated layout. */
int page_line_cap(void);

/* Frees the line array; the layout can be reused. */
void page_free(layout_t *out);

/* Line height a face is drawn with, leading included. */
int page_leading(const ui_font_t *f);

#endif
