/*
 * doc.h — an XHTML chapter as a list of styled blocks.
 *
 * The reading order of a block is its kind; the CSS only adjusts it. A <style> block is read for
 * the handful of declarations books actually use — font-weight, font-style, text-align,
 * text-indent, margin — and applied as defaults to the blocks whose tag and class match.
 *
 * Per-character style is kept in a byte array beside the text: bit 0 bold, bit 1 italic. A line
 * that changes style in the middle is drawn in pieces, so <i> inside a paragraph works.
 */
#ifndef DOC_H
#define DOC_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    BLK_BODY,      /* ordinary paragraph: indent, left                             */
    BLK_HEAD1,     /* h1                                                           */
    BLK_HEAD2,     /* h2                                                           */
    BLK_HEAD3,     /* h3..h6                                                       */
    BLK_POEM,      /* no indent, narrower column                                   */
    BLK_QUOTE,
    BLK_SMALL,     /* front/back matter                                            */
    BLK_IMG        /* a picture: text holds the href, the caller fills img_w/img_h */
} blk_kind_t;

#define STY_BOLD 1u
#define STY_ITAL 2u

typedef struct {
    blk_kind_t kind;
    char *text;          /* UTF-8; '\n' is a forced break (poem <br/>). For BLK_IMG: the href. */
    uint8_t *style;      /* one byte per character of text, or NULL when the block is uniform */
    int  style_n;
    uint8_t align;       /* 0 left, 1 centre, 2 justified                       */
    uint8_t force_bold;  /* from the stylesheet, applied to the whole block     */
    uint8_t force_ital;
    int16_t indent;      /* first-line indent, px; -1 = the kind's default      */
    int16_t before, after;   /* space above and below, px; -1 = the kind's default */
    int16_t img_w, img_h;    /* BLK_IMG: the size to draw at, filled by the caller */
    uint8_t img_png;         /* BLK_IMG: a PNG, which can be filtered to the exact fit */
    uint8_t new_page;        /* page-break-before: start on a fresh page             */
    int8_t size_step;        /* font-size: from the sheet, -1 or +1 face steps       */
} blk_t;

typedef struct {
    blk_t *v;
    int n, cap;
} doc_t;

/* Parses one XHTML document. Returns 0, or negative when out of memory. */
int  doc_parse(const char *xhtml, size_t len, doc_t *d);
void doc_free(doc_t *d);

/* UTF-8 for one HTML entity starting at '&' (including '&'), for callers that need it directly;
 * returns the bytes written (0 if this is not an entity this code knows). */
int  doc_entity(const char *s, char *out, size_t cap);

#endif
