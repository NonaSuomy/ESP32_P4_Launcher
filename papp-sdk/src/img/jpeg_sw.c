/*
 * jpeg_sw.c — tjpgd behind a two-call interface: ask how big, then decode.
 *
 * tjpgd wants a memory pool for its Huffman tables and MCU buffers, and it reads its input
 * through a callback in JD_SZBUF chunks. Both are wired to a plain memory buffer here, so the
 * caller only deals with bytes in and pixels out.
 */
#include <string.h>

#include "img_priv.h"
#include "vendor/tjpgd.h"

/* tjpgd's pool: Huffman tables (a few hundred bytes), four quantization tables, and the MCU
 * buffer for the widest subsampled MCU. 16 KB is generous for baseline files and small enough
 * to sit in internal RAM for the life of a decode. */
#define POOL_BYTES (16 * 1024)

typedef struct {
    const uint8_t *data;
    size_t len, pos;
    uint16_t *out;
    int stride;
} src_t;

static unsigned int in_func(JDEC *jd, uint8_t *buf, unsigned int n)
{
    src_t *s = (src_t *)jd->device;
    if (!s) return 0;
    size_t avail = s->len - s->pos;
    if (n > avail) n = (unsigned int)avail;
    if (buf) {
        memcpy(buf, s->data + s->pos, n);
        s->pos += n;
    } else {
        s->pos += n;                 /* skip */
    }
    return n;
}

static int out_func(JDEC *jd, void *bitmap, JRECT *rect)
{
    src_t *s = (src_t *)jd->device;
    if (!s || !s->out) return 0;
    const uint16_t *src = (const uint16_t *)bitmap;
    int w = rect->right - rect->left + 1;
    for (int y = rect->top; y <= rect->bottom; y++) {
        uint16_t *dst = s->out + (size_t)y * s->stride + rect->left;
        memcpy(dst, src, (size_t)w * sizeof *dst);
        src += w;
    }
    return 1;
}

static int prepare(JDEC *jd, const void *jpg, size_t len, src_t *s, uint16_t *out, int stride)
{
    static uint8_t pool[POOL_BYTES];
    /* R0.01d's jd_prepare leaves width/height/qtid/msx/msy alone: a stream without SOF0 would
     * run on stack garbage (qttbl[qtid] out of bounds, a size other than jpeg_sw_info's) */
    memset(jd, 0, sizeof *jd);
    s->data = (const uint8_t *)jpg;
    s->len = len;
    s->pos = 0;
    s->out = out;
    s->stride = stride;
    return jd_prepare(jd, in_func, pool, sizeof pool, s);
}

int jpeg_sw_info(const void *jpg, size_t len, int *w, int *h)
{
    JDEC jd;
    src_t s;
    int r = prepare(&jd, jpg, len, &s, NULL, 0);
    if (r != JDR_OK) return -r;
    if (w) *w = jd.width;
    if (h) *h = jd.height;
    return 0;
}

int jpeg_decode_sw(const void *jpg, size_t len, uint16_t *out, int stride_px, int scale_shift,
                   int *w, int *h)
{
    JDEC jd;
    src_t s;
    int r = prepare(&jd, jpg, len, &s, out, stride_px);
    if (r != JDR_OK) return -r;
    if (s.stride == 0) s.stride = jd.width;   /* caller left it to us: the picture's own width */
    if (scale_shift < 0) scale_shift = 0;
    if (scale_shift > 3) scale_shift = 3;
    r = jd_decomp(&jd, out_func, (uint8_t)scale_shift);
    if (r != JDR_OK) return -r;
    /* jd.width/height stay at the full size; the scaled size is what the output callback saw. */
    int div = 1 << jd.scale;
    if (w) *w = (jd.width + div - 1) / div;
    if (h) *h = (jd.height + div - 1) / div;
    return 0;
}
