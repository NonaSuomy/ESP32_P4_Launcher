/*
 * img.h — the kit's picture decoding.
 *
 * JPEG through TJpgDec (integer, no floating point, halves on the fly) and PNG through a decoder
 * of our own (8-bit channels, colour types 0/2/3/4/6, palettes at depths 1..8, no interlacing).
 * Both hand back RGB565, which is what a surface holds, so an app decodes straight into something
 * it can blit.
 *
 * A picture is sized in two steps: papp_img_size reads only the header (an app can lay a page out
 * before decoding anything), and papp_img_fit says what a decode inside a box will produce, so the
 * space reserved and the picture drawn cannot disagree.
 *
 *   int w, h;
 *   if (papp_img_size(jpg, len, &w, &h) == 0) { ... }
 *   uint16_t *px; int dw, dh, stride;
 *   if (papp_img_decode(jpg, len, 672, 188, &px, &dw, &dh, &stride) == 0) { blit(px, dw, dh); free(px); }
 *
 * Decoded pictures are malloc'd (PSRAM with --libc) and belong to the caller.
 */
#ifndef PAPP_IMG_H
#define PAPP_IMG_H

#include <stddef.h>
#include <stdint.h>

/* 0 and the picture's size on success; negative when the data is neither JPEG nor PNG. */
int  papp_img_size(const void *data, size_t len, int *w, int *h);

/* The exact fit inside the box, aspect kept: what a PNG is filtered to. */
void papp_img_fit(int sw, int sh, int max_w, int max_h, int *dw, int *dh);

/* The stepped fit a JPEG can manage: one, two or three halvings, then an exact fit past 1/8. */
void papp_img_fit_step(int sw, int sh, int max_w, int max_h, int *dw, int *dh);

/* Decodes inside the box. *out is malloc'd, *stride is in pixels. 0 on success. */
int  papp_img_decode(const void *data, size_t len, int max_w, int max_h,
                     uint16_t **out, int *w, int *h, int *stride);

#endif
