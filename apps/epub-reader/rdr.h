/*
 * rdr.h — draw in page coordinates, onto a surface that may be rotated.
 *
 * The launcher does not rotate surfaces, so a portrait page has to be drawn rotated into the
 * 800x480 surface. Rather than render somewhere else and copy, every primitive here takes page
 * coordinates (u, v) and maps them once:
 *
 *   rotation 0   (u, v)                 landscape, page == surface
 *   rotation 1   (799 - v, u)           page turned 90 degrees clockwise
 *   rotation 3   (v, 479 - u)           page turned 90 degrees counter-clockwise
 *
 * A 480x800 page maps exactly onto the 800x480 surface in either rotated case, so text keeps its
 * pixel size and the panel is filled. Landscape is the identity, so one code path draws both.
 */
#ifndef RDR_H
#define RDR_H

#include <stdint.h>
#include "papp/ui.h"

void rdr_begin(uint16_t *px, int stride, int rotation);
int  rdr_w(void);                 /* page width in page coordinates  */
int  rdr_h(void);                 /* page height                     */

void rdr_fill(int u, int v, int w, int h, uint16_t c);
void rdr_text(const ui_font_t *f, int u, int v, const char *s, int n, uint16_t c);

/* Draws a run whose characters carry style bits (STY_BOLD, STY_ITAL from doc.h). styles may be
 * NULL, in which case st_off is ignored and force applies to the whole run. */
void rdr_text_run(const ui_font_t *f, int u, int v, const char *s, int n,
                  const uint8_t *styles, int st_off, uint8_t force, uint16_t c);
void rdr_text_c(const ui_font_t *f, int cu, int v, const char *s, uint16_t c);

/* The same run, justified into box_w: the slack after the last word is shared between the gaps,
 * by at most 3 px each, which is what makes a paragraph read as a block rather than as ragged
 * lines. Falls back to the plain run when there is nothing to share. */
void rdr_text_just(const ui_font_t *f, int u, int v, const char *s, int n,
                   const uint8_t *styles, int st_off, uint8_t force, uint16_t c, int box_w);
void rdr_text_r(const ui_font_t *f, int right_u, int v, const char *s, uint16_t c);
int  rdr_text_w(const ui_font_t *f, const char *s);
/* Draws s clipped to max_w, ending in an ellipsis when it does not fit. */
void rdr_text_fit(const ui_font_t *f, int u, int v, const char *s, int max_w, uint16_t c);
void rdr_blit(int u, int v, int w, int h, const uint16_t *px, int stride);

/* surface coordinates back to page coordinates, for touch */
void rdr_unmap(int x, int y, int *u, int *v);

#endif
