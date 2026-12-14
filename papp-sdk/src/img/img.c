/*
 * img.c — the picture pipeline: one size read, one descale choice, two decoders.
 *
 * The size comes out of the SOF marker directly, so the choice of decoder is made before any
 * pixel work. That matters: handing a 463x700 picture to an engine that will refuse it costs a
 * round trip through the launcher, and books are full of sizes that are not multiples of 8.
 */
#include <stdlib.h>
#include <string.h>

#include "papp/img.h"
#include "img_priv.h"

/* Scans the marker chain for SOFn (baseline and progressive share the layout). */
int jpeg_size(const void *jpg, size_t len, int *w, int *h)
{
    const uint8_t *p = (const uint8_t *)jpg;
    size_t i = 0;
    if (len < 4 || p[0] != 0xFF || p[1] != 0xD8) return -1;   /* not SOI */
    i = 2;
    while (i + 9 < len) {
        if (p[i] != 0xFF) { i++; continue; }
        uint8_t m = p[i + 1];
        if (m == 0xFF) { i++; continue; }                     /* fill byte */
        if (m == 0xD9 || m == 0xDA) break;                    /* EOI or start of scan */
        size_t seg = ((size_t)p[i + 2] << 8) | p[i + 3];
        /* SOF0..SOF3, SOF5..SOF7, SOF9..SOF11, SOF13..SOF15, minus DHT(C4), JPG(C8), DAC(CC) */
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (i + 9 >= len) return -1;
            *h = (p[i + 5] << 8) | p[i + 6];
            *w = (p[i + 7] << 8) | p[i + 8];
            return (*w > 0 && *h > 0) ? 0 : -1;
        }
        if (seg < 2) return -1;
        i += 2 + seg;
    }
    return -1;
}

/* True when the bytes start with the PNG signature. */
static int is_png(const void *p, size_t len)
{
    const uint8_t *b = (const uint8_t *)p;
    return len > 8 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G';
}

/* Width and height of either format, without decoding: the SOF marker or the IHDR chunk. */
int papp_img_size(const void *data, size_t len, int *w, int *h)
{
    if (is_png(data, len)) return png_size(data, len, w, h);
    return jpeg_sw_info(data, len, w, h);
}

/* The size a picture decodes to: the source shifted down by as much as TJpgDec can do in one
 * step (1, 1/2, 1/4, 1/8), and only past that an exact fit. The layout reserves this, the
 * decoder produces it, so the two cannot disagree and leave a hole or an overlap. */
/* The exact fit, aspect kept: what a PNG can be filtered to. */
void papp_img_fit(int sw, int sh, int max_w, int max_h, int *dw, int *dh)
{
    int w = sw, h = sh;
    if (w > max_w) { h = (int)((long)sh * max_w / sw); w = max_w; }
    if (h > max_h) { w = (int)((long)sw * max_h / sh); h = max_h; }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *dw = w;
    *dh = h;
}

/* The stepped size: the same picture one, two or three halvings down, which is all TJpgDec can
 * do in one pass. */
void papp_img_fit_step(int sw, int sh, int max_w, int max_h, int *dw, int *dh)
{
    int shift = 0;
    while (shift < 3 && ((sw >> shift) > max_w || (sh >> shift) > max_h)) shift++;
    int w = (sw + (1 << shift) - 1) >> shift;
    int h = (sh + (1 << shift) - 1) >> shift;
    if (w > max_w || h > max_h) {
        w = max_w;
        h = (int)((long)sh * max_w / sw);
        if (h > max_h) { h = max_h; w = (int)((long)sw * max_h / sh); }
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *dw = w;
    *dh = h;
}

static int img_jpeg(const void *jpg, size_t len, int max_w, int max_h,
                    uint16_t **out, int *w, int *h, int *stride)
{
    if (is_png(jpg, len)) {
        uint16_t *px = NULL; int pw = 0, ph = 0;
        if (png_decode(jpg, len, &px, &pw, &ph) != 0) return -2;
        if (pw <= max_w && ph <= max_h) {
            *out = px; *w = pw; *h = ph; *stride = pw;
            return 0;
        }
        /* too big for the box: average it down to the size the layout reserved */
        int fw = 0, fh = 0;
        papp_img_fit(pw, ph, max_w, max_h, &fw, &fh);
        long dw = fw, dh = fh;
        uint16_t *small = malloc((size_t)dw * (size_t)dh * 2);
        if (!small) { free(px); return -4; }
        for (long y = 0; y < dh; y++) {
            long y0 = y * ph / dh, y1 = (y + 1) * ph / dh; if (y1 <= y0) y1 = y0 + 1;
            for (long x = 0; x < dw; x++) {
                long x0 = x * pw / dw, x1 = (x + 1) * pw / dw; if (x1 <= x0) x1 = x0 + 1;
                unsigned r = 0, g = 0, b = 0, n = 0;
                for (long j = y0; j < y1; j++)
                    for (long i = x0; i < x1; i++) {
                        uint16_t v = px[j * pw + i];
                        r += (v >> 11) & 31; g += (v >> 5) & 63; b += v & 31; n++;
                    }
                if (!n) n = 1;
                small[y * dw + x] = (uint16_t)(((r / n) << 11) | ((g / n) << 5) | (b / n));
            }
        }
        free(px);
        *out = small; *w = (int)dw; *h = (int)dh; *stride = (int)dw;
        return 0;
    }

    int full_w = 0, full_h = 0;
    if (jpeg_sw_info(jpg, len, &full_w, &full_h) != 0) return -1;

    /* Descaling halves each axis; stop as soon as the picture fits. */
    int shift = 0;
    while (shift < 3 && ((full_w >> shift) > max_w || (full_h >> shift) > max_h)) shift++;

    int dw = (full_w + (1 << shift) - 1) >> shift;
    int dh = (full_h + (1 << shift) - 1) >> shift;
    if (dw > max_w || dh > max_h) return -3;             /* even 1/8 is too big for the box */

    uint16_t *px = malloc((size_t)dw * (size_t)dh * 2);
    if (!px) return -4;
    int got_w = 0, got_h = 0;
    int rc = jpeg_decode_sw(jpg, len, px, dw, shift, &got_w, &got_h);
    if (rc != 0) { free(px); return -2; }
    *out = px; *w = got_w; *h = got_h; *stride = dw;
    return 0;
}

/* Box filter: averages factor x factor blocks of src into dst. */
static void shrink(const uint16_t *src, int sw, int sh, int ss,
                   uint16_t *dst, int dw, int dh, int ds)
{
    for (int y = 0; y < dh; y++) {
        int y0 = y * sh / dh, y1 = (y + 1) * sh / dh;
        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > sh) y1 = sh;
        for (int x = 0; x < dw; x++) {
            int x0 = x * sw / dw, x1 = (x + 1) * sw / dw;
            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > sw) x1 = sw;
            unsigned r = 0, g = 0, b = 0, n = 0;
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++) {
                    uint16_t v = src[j * ss + i];
                    r += (v >> 11) & 31; g += (v >> 5) & 63; b += v & 31; n++;
                }
            if (!n) n = 1;
            dst[y * ds + x] = (uint16_t)(((r / n) << 11) | ((g / n) << 5) | (b / n));
        }
    }
}

/* For boxes smaller than 1/8 of the source: decode at 1/8, then average down. TJpgDec stops at
 * 1/8, so a 1736x2992 cover has no single step that reaches 64x92. */
static int img_downscale(const void *jpg, size_t len, int max_w, int max_h,
                  uint16_t **out, int *w, int *h, int *stride)
{
    int rc = img_jpeg(jpg, len, max_w, max_h, out, w, h, stride);
    if (rc != -3) return rc;

    int fw = 0, fh = 0;
    if (jpeg_sw_info(jpg, len, &fw, &fh) != 0) return -1;
    int sw = (fw + 7) >> 3, sh = (fh + 7) >> 3;
    uint16_t *mid = malloc((size_t)sw * (size_t)sh * 2);
    if (!mid) return -4;
    int mw = 0, mh = 0;
    if (jpeg_decode_sw(jpg, len, mid, sw, 3, &mw, &mh) != 0) { free(mid); return -2; }

    int dw = 0, dh = 0;
    papp_img_fit_step(mw, mh, max_w, max_h, &dw, &dh);

    uint16_t *px = malloc((size_t)dw * (size_t)dh * 2);
    if (!px) { free(mid); return -4; }
    shrink(mid, mw, mh, sw, px, dw, dh, dw);
    free(mid);
    *out = px; *w = dw; *h = dh; *stride = dw;
    return 0;
}

/* The kit's one entry point: PNG, JPEG, or a JPEG too big for 1/8. */
int papp_img_decode(const void *data, size_t len, int max_w, int max_h,
                    uint16_t **out, int *w, int *h, int *stride)
{
    return img_downscale(data, len, max_w, max_h, out, w, h, stride);
}
