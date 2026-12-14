/*
 * png.c — PNG in, RGB565 out, for the pictures inside books.
 *
 * Not a general PNG implementation: 8 bits per channel, no interlacing, colour types 0 (grey),
 * 2 (RGB), 3 (palette), 4 (grey + alpha) and 6 (RGBA). That covers what publishers and Project
 * Gutenberg actually put in an EPUB; anything else is refused rather than drawn wrongly.
 *
 * The filter types are the whole of the format's arithmetic: each scanline is filtered against
 * the one above it and against its own left neighbour, and the reverse is done here.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "papp/img.h"
#include "img_priv.h"
#include "miniz.h"

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int png_size(const void *png, size_t len, int *w, int *h)
{
    const uint8_t *p = (const uint8_t *)png;
    if (len < 33) return -1;
    if (p[0] != 0x89 || p[1] != 'P' || p[2] != 'N' || p[3] != 'G') return -1;
    if (memcmp(p + 12, "IHDR", 4)) return -1;
    uint32_t W = be32(p + 16), H = be32(p + 20);
    if (!W || !H || W > 4096 || H > 4096) return -1;
    *w = (int)W;
    *h = (int)H;
    return 0;
}

/* ── Unfiltering ────────────────────────────────────────────────────────── */

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

/* Each row is one filter byte plus `stride` bytes of samples, so the pitch is stride + 1. */
static int unfilter(uint8_t *rows, int h, int stride, int bpp)
{
    size_t pitch = (size_t)stride + 1;
    for (int y = 0; y < h; y++) {
        uint8_t *cur = rows + (size_t)y * pitch;
        uint8_t *prev = y ? cur - pitch : NULL;
        int ft = cur[0];
        uint8_t *d = cur + 1;

        for (int i = 0; i < stride; i++) {
            int a = i >= bpp ? d[i - bpp] : 0;
            int b = prev ? prev[1 + i] : 0;
            int c = (prev && i >= bpp) ? prev[1 + i - bpp] : 0;
            switch (ft) {
            case 0: break;
            case 1: d[i] = (uint8_t)(d[i] + a); break;
            case 2: d[i] = (uint8_t)(d[i] + b); break;
            case 3: d[i] = (uint8_t)(d[i] + ((a + b) >> 1)); break;
            case 4: d[i] = (uint8_t)(d[i] + paeth(a, b, c)); break;
            default: return -1;
            }
        }
    }
    return 0;
}

/* ── Decode ─────────────────────────────────────────────────────────────── */

int png_decode(const void *png, size_t len, uint16_t **out, int *ow, int *oh)
{
    const uint8_t *p = (const uint8_t *)png;
    if (png_size(png, len, ow, oh) != 0) return -1;

    uint32_t W = (uint32_t)*ow, H = (uint32_t)*oh;
    int depth = p[24], ctype = p[25], interlace = p[28];
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8) return -2;   /* 16-bit is not in books */
    if (interlace != 0) return -2;
    if (ctype != 0 && ctype != 2 && ctype != 3 && ctype != 4 && ctype != 6) return -2;
    if (depth < 8 && ctype != 0 && ctype != 3) return -2;                  /* packed samples are grey/palette */

    int channels = (ctype == 0) ? 1 : (ctype == 2) ? 3 : (ctype == 3) ? 1 : (ctype == 4) ? 2 : 4;
    int stride = (int)(((long)W * channels * depth + 7) / 8);
    int bpp = channels * depth / 8;                 /* bytes per pixel, 1 when packed */
    if (bpp < 1) bpp = 1;

    uint8_t palette[256][3];
    int npal = 0;

    /* one pass over the chunks: the image data is gathered into a buffer of its own */
    size_t idat_cap = 0, idat_len = 0;
    uint8_t *idat = NULL;
    size_t at = 8;
    while (at + 12 <= len) {
        uint32_t clen = be32(p + at);
        const uint8_t *type = p + at + 4;
        const uint8_t *data = p + at + 8;
        if (clen > len - at - 12) break;          /* at + 12 + clen would wrap a 32-bit size_t */

        if (!memcmp(type, "PLTE", 4)) {
            npal = (int)(clen / 3);
            if (npal > 256) npal = 256;
            memcpy(palette, data, (size_t)npal * 3);
        } else if (!memcmp(type, "IDAT", 4)) {
            if (idat_len + clen > idat_cap) {
                size_t cap = idat_cap ? idat_cap : 65536;
                while (cap < idat_len + clen) cap *= 2;
                uint8_t *q = realloc(idat, cap);
                if (!q) { free(idat); return -5; }
                idat = q;
                idat_cap = cap;
            }
            memcpy(idat + idat_len, data, clen);
            idat_len += clen;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + clen;
    }
    if (!idat) return -2;

    size_t raw_len = (size_t)H * ((size_t)stride + 1);
    uint8_t *raw = malloc(raw_len);
    if (!raw) { free(idat); return -5; }
    size_t got = tinfl_decompress_mem_to_mem(raw, raw_len, idat, idat_len, TINFL_FLAG_PARSE_ZLIB_HEADER);
#ifdef PNG_DEBUG
    fprintf(stderr, "debug: w=%u h=%u ctype=%d depth=%d stride=%d idat=%zu raw_len=%zu got=%zu\n",
            (unsigned)W, (unsigned)H, ctype, depth, stride, idat_len, raw_len, got);
#endif
    free(idat);
    if (got != raw_len) { free(raw); return -3; }

    if (unfilter(raw, (int)H, stride, bpp) != 0) { free(raw); return -3; }

    uint16_t *px = malloc((size_t)W * H * 2);
    if (!px) { free(raw); return -5; }

    int per_byte = 8 / depth;                       /* 1 for depth 8, 2 for 4, 8 for 1 */
    int mask = (1 << depth) - 1;

    for (uint32_t y = 0; y < H; y++) {
        const uint8_t *row = raw + (size_t)y * ((size_t)stride + 1) + 1;
        uint16_t *o = px + (size_t)y * W;
        for (uint32_t x = 0; x < W; x++) {
            int r, g, b;
            if (depth < 8) {
                int byte = row[x / (uint32_t)per_byte];
                int shift = (per_byte - 1 - (int)(x % (uint32_t)per_byte)) * depth;
                int v = (byte >> shift) & mask;
                if (ctype == 3) {
                    int i = v < npal ? v : 0;
                    r = palette[i][0]; g = palette[i][1]; b = palette[i][2];
                } else {
                    r = g = b = v * 255 / mask;
                }
            } else if (ctype == 0) { r = g = b = row[x]; }
            else if (ctype == 4) { r = g = b = row[x * 2]; }
            else if (ctype == 3) {
                int i = row[x];
                if (i >= npal) i = 0;
                r = palette[i][0]; g = palette[i][1]; b = palette[i][2];
            } else {
                const uint8_t *s = row + (size_t)x * channels;
                r = s[0]; g = s[1]; b = s[2];
            }
            o[x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    free(raw);
    *out = px;
    return 0;
}
