/*
 * img_priv.h — inside the kit's image code: each format's header reader and decoder.
 * Apps use papp/img.h.
 */
#ifndef PAPP_IMG_PRIV_H
#define PAPP_IMG_PRIV_H

#include <stddef.h>
#include <stdint.h>

int png_size(const void *png, size_t len, int *w, int *h);
int png_decode(const void *png, size_t len, uint16_t **out, int *w, int *h);

int jpeg_sw_info(const void *jpg, size_t len, int *w, int *h);
/* Decodes into out, one row every stride_px pixels, scaled down by 2^scale_shift (0..3). */
int jpeg_decode_sw(const void *jpg, size_t len, uint16_t *out, int stride_px, int scale_shift,
                   int *w, int *h);

#endif
