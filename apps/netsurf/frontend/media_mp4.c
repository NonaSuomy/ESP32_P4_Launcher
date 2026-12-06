/*
 * MP4 / M4A / MOV demuxer for the media player: finds the moov box (at the start or,
 * through a range request, after mdat), and builds the sample table (file offset,
 * size, key frame, presentation time) of the first H.264 video track and the first
 * AAC or MP3 audio track. Fragmented MP4 (moof) is not read.
 *
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <papp/papp.h>

#include "media.h"

#define MOOV_MAX (24u << 20)

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

/* a box inside [p, end): its type, payload and the next box; false at the end */
struct box {
    uint32_t type;
    const uint8_t *data;
    size_t len;
};

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static bool next_box(const uint8_t **p, const uint8_t *end, struct box *b)
{
    if (end - *p < 8)
        return false;
    uint64_t size = be32(*p);
    size_t hdr = 8;
    b->type = be32(*p + 4);
    if (size == 1) {
        if (end - *p < 16)
            return false;
        size = be64(*p + 8);
        hdr = 16;
    } else if (size == 0)
        size = end - *p;
    if (size < hdr || size > (uint64_t)(end - *p))
        return false;
    b->data = *p + hdr;
    b->len = size - hdr;
    *p += size;
    return true;
}

static bool find_box(const uint8_t *p, size_t len, uint32_t type, struct box *out)
{
    const uint8_t *end = p + len;
    while (next_box(&p, end, out))
        if (out->type == type)
            return true;
    return false;
}

/* blocking read with cancel */
static int rd(msrc_t *src, uint64_t off, void *buf, size_t n, volatile bool *cancel)
{
    size_t got = 0;
    while (got < n) {
        if (cancel && *cancel)
            return PAPP_E_EXIT;
        size_t k = n - got;
        if (k > (1u << 20))
            k = 1u << 20;
        int r = msrc_read(src, off + got, (uint8_t *)buf + got, k, 100);
        if (r == PAPP_E_TIMEOUT)
            continue;
        if (r < 0)
            return r;
        if (r == 0)
            break;
        got += r;
    }
    return (int)got;
}

/* esds: the decoder config's object type and the DecoderSpecificInfo */
static int esds_desc_len(const uint8_t **p, const uint8_t *end)
{
    int n = 0;
    for (int i = 0; i < 4 && *p < end; i++) {
        uint8_t c = *(*p)++;
        n = (n << 7) | (c & 0x7F);
        if (!(c & 0x80))
            break;
    }
    return n;
}

static void parse_esds(m4_track_t *t, const uint8_t *p, size_t len)
{
    const uint8_t *end = p + len;
    p += 4;                                       /* version, flags */
    while (p < end) {
        uint8_t tag = *p++;
        int l = esds_desc_len(&p, end);
        const uint8_t *body = p;
        if (l < 0 || body + l > end)
            return;
        if (tag == 0x03) {                        /* ES_Descriptor: into it */
            uint8_t flags = body[2];
            p = body + 3;
            if (flags & 0x80) p += 2;
            if (flags & 0x40) p += 1 + *p;
            if (flags & 0x20) p += 2;
            continue;
        }
        if (tag == 0x04 && l >= 13) {             /* DecoderConfigDescriptor */
            uint8_t ot = body[0];
            if (ot == 0x40 || ot == 0x66 || ot == 0x67 || ot == 0x68)
                t->codec = PAPP_CODEC_AAC;
            else if (ot == 0x69 || ot == 0x6B)
                t->codec = PAPP_CODEC_MP3;
            p = body + 13;
            continue;
        }
        if (tag == 0x05 && l > 0 && !t->extra) {  /* DecoderSpecificInfo */
            t->extra = malloc(l);
            if (t->extra) {
                memcpy(t->extra, body, l);
                t->extra_len = l;
            }
        }
        p = body + l;
    }
}

static void parse_stsd(m4_track_t *t, const uint8_t *p, size_t len)
{
    if (len < 8)
        return;
    const uint8_t *end = p + len;
    p += 8;                                       /* version, flags, entry count */
    struct box e;
    if (!next_box(&p, end, &e))
        return;
    const uint8_t *d = e.data;
    if ((e.type == FOURCC('a', 'v', 'c', '1') || e.type == FOURCC('a', 'v', 'c', '3')) && e.len >= 78) {
        t->w = be16(d + 24);
        t->h = be16(d + 26);
        struct box c;
        if (find_box(d + 78, e.len - 78, FOURCC('a', 'v', 'c', 'C'), &c)) {
            t->extra = malloc(c.len);
            if (t->extra) {
                memcpy(t->extra, c.data, c.len);
                t->extra_len = c.len;
                t->codec = PAPP_CODEC_H264;
            }
        }
    } else if ((e.type == FOURCC('m', 'p', '4', 'a') || e.type == FOURCC('.', 'm', 'p', '3')) && e.len >= 28) {
        uint16_t ver = be16(d + 8);
        size_t skip = 28 + (ver == 1 ? 16 : ver == 2 ? 36 : 0);
        if (e.type == FOURCC('.', 'm', 'p', '3'))
            t->codec = PAPP_CODEC_MP3;
        struct box c;
        if (skip < e.len && find_box(d + skip, e.len - skip, FOURCC('e', 's', 'd', 's'), &c))
            parse_esds(t, c.data, c.len);
        else if (skip < e.len) {
            /* QuickTime: esds inside a wave box */
            struct box w;
            if (find_box(d + skip, e.len - skip, FOURCC('w', 'a', 'v', 'e'), &w) &&
                find_box(w.data, w.len, FOURCC('e', 's', 'd', 's'), &c))
                parse_esds(t, c.data, c.len);
        }
    }
}

/* one trak: kind, codec and the sample table; mvhd_scale for the edit list */
static bool parse_trak(m4_track_t *t, const uint8_t *p, size_t len, uint32_t mvhd_scale)
{
    struct box mdia, b, minf, stbl;
    int64_t edit_shift = 0;                       /* added to every pts, track timescale */
    int64_t empty = 0, media_time = 0;           /* movie timescale / track timescale */

    memset(t, 0, sizeof *t);
    if (!find_box(p, len, FOURCC('m', 'd', 'i', 'a'), &mdia))
        return false;
    if (find_box(mdia.data, mdia.len, FOURCC('h', 'd', 'l', 'r'), &b) && b.len >= 12) {
        uint32_t h = be32(b.data + 8);
        t->kind = h == FOURCC('v', 'i', 'd', 'e') ? M4_VIDEO : h == FOURCC('s', 'o', 'u', 'n') ? M4_AUDIO : M4_NONE;
    }
    if (t->kind == M4_NONE)
        return false;
    if (find_box(mdia.data, mdia.len, FOURCC('m', 'd', 'h', 'd'), &b) && b.len >= 24) {
        t->timescale = b.data[0] == 1 ? be32(b.data + 20) : be32(b.data + 12);
        uint64_t dur = b.data[0] == 1 ? be64(b.data + 24) : be32(b.data + 16);
        if (t->timescale)
            t->duration = (double)dur / t->timescale;
    }
    if (!t->timescale)
        return false;
    /* edit list: a first empty edit delays the track, media_time skips its start */
    struct box edts, elst;
    if (find_box(p, len, FOURCC('e', 'd', 't', 's'), &edts) &&
        find_box(edts.data, edts.len, FOURCC('e', 'l', 's', 't'), &elst) && elst.len >= 8) {
        uint8_t v = elst.data[0];
        uint32_t n = be32(elst.data + 4);
        const uint8_t *e = elst.data + 8;
        size_t esz = v == 1 ? 20 : 12;
        for (uint32_t i = 0; i < n && (size_t)(e - elst.data) + esz <= elst.len; i++, e += esz) {
            int64_t seg = v == 1 ? (int64_t)be64(e) : be32(e);
            int64_t mt = v == 1 ? (int64_t)be64(e + 8) : (int32_t)be32(e + 4);
            if (mt == -1) {
                empty += seg;
                continue;
            }
            media_time = mt;
            break;
        }
        if (mvhd_scale)
            edit_shift = empty * t->timescale / mvhd_scale;
        edit_shift -= media_time;
    }

    if (!find_box(mdia.data, mdia.len, FOURCC('m', 'i', 'n', 'f'), &minf) ||
        !find_box(minf.data, minf.len, FOURCC('s', 't', 'b', 'l'), &stbl))
        return false;
    struct box stsd, stts, ctts, stsc, stsz, stco, stss;
    bool has_ctts = find_box(stbl.data, stbl.len, FOURCC('c', 't', 't', 's'), &ctts);
    bool has_stss = find_box(stbl.data, stbl.len, FOURCC('s', 't', 's', 's'), &stss);
    bool co64 = false;
    if (!find_box(stbl.data, stbl.len, FOURCC('s', 't', 's', 'd'), &stsd) ||
        !find_box(stbl.data, stbl.len, FOURCC('s', 't', 't', 's'), &stts) ||
        !find_box(stbl.data, stbl.len, FOURCC('s', 't', 's', 'c'), &stsc) ||
        !find_box(stbl.data, stbl.len, FOURCC('s', 't', 's', 'z'), &stsz))
        return false;
    if (!find_box(stbl.data, stbl.len, FOURCC('s', 't', 'c', 'o'), &stco)) {
        if (!find_box(stbl.data, stbl.len, FOURCC('c', 'o', '6', '4'), &stco))
            return false;
        co64 = true;
    }
    parse_stsd(t, stsd.data, stsd.len);
    if (!t->codec)
        return false;

    if (stsz.len < 12)
        return false;
    uint32_t fixed = be32(stsz.data + 4), n = be32(stsz.data + 8);
    if (n == 0 || n > 4000000 || (!fixed && stsz.len < 12 + (size_t)n * 4))
        return false;
    t->s = malloc((size_t)n * sizeof(m4_sample_t));
    if (!t->s)
        return false;
    t->n = n;
    for (uint32_t i = 0; i < n; i++) {
        t->s[i].size = fixed ? fixed : be32(stsz.data + 12 + i * 4);
        t->s[i].key = !has_stss;
    }
    /* offsets: chunks (stco) x samples per chunk (stsc) */
    uint32_t nchunks = be32(stco.data + 4), nsc = be32(stsc.data + 4);
    if (stco.len < 8 + (size_t)nchunks * (co64 ? 8 : 4) || stsc.len < 8 + (size_t)nsc * 12)
        return false;
    uint32_t si = 0;
    for (uint32_t e = 0; e < nsc && si < n; e++) {
        uint32_t first = be32(stsc.data + 8 + e * 12), per = be32(stsc.data + 8 + e * 12 + 4);
        uint32_t last = e + 1 < nsc ? be32(stsc.data + 8 + (e + 1) * 12) : nchunks + 1;
        for (uint32_t c = first; c < last && c <= nchunks && si < n; c++) {
            uint64_t off = co64 ? be64(stco.data + 8 + (c - 1) * 8) : be32(stco.data + 8 + (c - 1) * 4);
            for (uint32_t k = 0; k < per && si < n; k++) {
                t->s[si].off = off;
                off += t->s[si].size;
                si++;
            }
        }
    }
    if (si < n)
        t->n = n = si;
    /* times: stts deltas, ctts offsets */
    uint32_t ns = be32(stts.data + 4);
    int64_t dts = 0;
    si = 0;
    for (uint32_t e = 0; e < ns && 8 + (size_t)e * 8 + 8 <= stts.len; e++) {
        uint32_t cnt = be32(stts.data + 8 + e * 8), delta = be32(stts.data + 12 + e * 8);
        for (uint32_t k = 0; k < cnt && si < n; k++, si++) {
            t->s[si].pts = dts;
            dts += delta;
        }
    }
    for (; si < n; si++)
        t->s[si].pts = dts;
    if (has_ctts && ctts.len >= 8) {
        uint32_t nc = be32(ctts.data + 4);
        si = 0;
        for (uint32_t e = 0; e < nc && 8 + (size_t)e * 8 + 8 <= ctts.len; e++) {
            uint32_t cnt = be32(ctts.data + 8 + e * 8);
            int32_t o = (int32_t)be32(ctts.data + 12 + e * 8);
            for (uint32_t k = 0; k < cnt && si < n; k++, si++)
                t->s[si].pts += o;
        }
    }
    for (si = 0; si < n; si++)
        t->s[si].pts += edit_shift;
    if (has_stss && stss.len >= 8) {
        uint32_t nk = be32(stss.data + 4);
        for (uint32_t e = 0; e < nk && 8 + (size_t)e * 4 + 4 <= stss.len; e++) {
            uint32_t k = be32(stss.data + 8 + e * 4);
            if (k >= 1 && k <= n)
                t->s[k - 1].key = 1;
        }
    }
    if (t->duration <= 0)
        t->duration = (double)dts / t->timescale;
    return true;
}

int m4_open(msrc_t *src, m4_file_t *f, char *err, size_t errlen, volatile bool *cancel)
{
    uint8_t hdr[16];
    uint64_t off = 0, size = msrc_size(src);
    uint8_t *moov = NULL;
    uint64_t moov_len = 0;

    memset(f, 0, sizeof *f);
    /* top-level boxes up to moov */
    for (int boxes = 0; boxes < 64; boxes++) {
        int r = rd(src, off, hdr, 16, cancel);
        if (r < 8) {
            snprintf(err, errlen, r < 0 && r != PAPP_E_EXIT ? "Could not read the file" : "No index (moov) in the file");
            return r < 0 ? r : PAPP_E_ARG;
        }
        uint64_t bs = be32(hdr), h = 8;
        uint32_t type = be32(hdr + 4);
        if (bs == 1) {
            bs = be64(hdr + 8);
            h = 16;
        } else if (bs == 0)
            bs = size ? size - off : 0;
        if (bs < h) {
            snprintf(err, errlen, "Not an MP4 file");
            return PAPP_E_ARG;
        }
        if (type == FOURCC('m', 'o', 'o', 'v')) {
            moov_len = bs - h;
            if (moov_len > MOOV_MAX) {
                snprintf(err, errlen, "The video's index is too big");
                return PAPP_E_NOMEM;
            }
            moov = malloc(moov_len);
            if (!moov) {
                snprintf(err, errlen, "Out of memory");
                return PAPP_E_NOMEM;
            }
            r = rd(src, off + h, moov, moov_len, cancel);
            if (r != (int)moov_len) {
                free(moov);
                snprintf(err, errlen, r == PAPP_E_UNSUPPORTED ?
                         "The index is at the end and the server can't seek" : "Could not read the index");
                return r < 0 ? r : PAPP_E_IO;
            }
            break;
        }
        if (type == FOURCC('m', 'o', 'o', 'f')) {
            snprintf(err, errlen, "Fragmented MP4 (streaming format) is not supported");
            return PAPP_E_UNSUPPORTED;
        }
        off += bs;
        if (size && off >= size) {
            snprintf(err, errlen, "No index (moov) in the file");
            return PAPP_E_ARG;
        }
    }
    if (!moov) {
        snprintf(err, errlen, "No index (moov) in the file");
        return PAPP_E_ARG;
    }

    struct box mvhd;
    uint32_t mscale = 0;
    if (find_box(moov, moov_len, FOURCC('m', 'v', 'h', 'd'), &mvhd) && mvhd.len >= 20) {
        mscale = mvhd.data[0] == 1 ? be32(mvhd.data + 20) : be32(mvhd.data + 12);
        uint64_t d = mvhd.data[0] == 1 ? be64(mvhd.data + 24) : be32(mvhd.data + 16);
        if (mscale)
            f->duration = (double)d / mscale;
    }
    const uint8_t *p = moov, *end = moov + moov_len;
    struct box b;
    bool saw_video = false, saw_audio = false;
    while (next_box(&p, end, &b)) {
        if (b.type != FOURCC('t', 'r', 'a', 'k'))
            continue;
        m4_track_t t;
        bool ok = parse_trak(&t, b.data, b.len, mscale);
        if (t.kind == M4_VIDEO)
            saw_video = true;
        if (t.kind == M4_AUDIO)
            saw_audio = true;
        m4_track_t *dst = t.kind == M4_VIDEO ? &f->video : t.kind == M4_AUDIO ? &f->audio : NULL;
        if (ok && dst && !dst->s) {
            *dst = t;
        } else {
            free(t.s);
            free(t.extra);
        }
    }
    free(moov);
    if (!f->video.s && !f->audio.s) {
        snprintf(err, errlen, saw_video ? "The video isn't H.264" :
                 saw_audio ? "The sound isn't AAC or MP3" : "No video or sound in the file");
        return PAPP_E_UNSUPPORTED;
    }
    if (f->duration <= 0)
        f->duration = f->video.s ? f->video.duration : f->audio.duration;
    return 0;
}

void m4_free(m4_file_t *f)
{
    free(f->video.s);
    free(f->video.extra);
    free(f->audio.s);
    free(f->audio.extra);
    memset(f, 0, sizeof *f);
}

uint32_t m4_find(const m4_track_t *t, double secs, bool key)
{
    int64_t ts = (int64_t)(secs * t->timescale);
    uint32_t best = 0;
    /* pts aren't in decode order with B frames; key frames are close enough to it */
    for (uint32_t i = 0; i < t->n; i++) {
        if (key && !t->s[i].key)
            continue;
        if (t->s[i].pts <= ts)
            best = i;
        else if (key || t->s[i].pts > ts + t->timescale)
            break;
    }
    return best;
}
