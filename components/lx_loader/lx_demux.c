/*
 * lx_demux: media file reader for CODC v2. See lx_demux.h and papp_abi.h's demux_* calls.
 *
 * MP4 / MOV / M4A (ISO BMFF): the moov box is read whole into PSRAM (wherever it is in the file: phones and
 * PCs often write it after the mdat), each video / audio track's sample table (stsz, stsc + stco/co64, stts,
 * ctts, stss, the first elst entry) becomes one array of {offset, dts, size, composition offset}, then moov
 * is freed. Reading takes the selected track whose next sample is earliest in the file, so the file is read
 * front to back. Tags from udta/meta/ilst (title, artist, album, cover).
 *
 * MP3 and ADTS: one audio track, a packet per frame (found by its header; a damaged stretch is skipped by
 * looking for two headers in a row). MP3: ID3v2 tags (v2.2-2.4: TIT2 TPE1 TALB APIC) and ID3v1, the Xing /
 * Info / VBRI frame for the length and the seek table. ADTS: the length from the first frames' average size.
 *
 * Files up to 2 GB (newlib's off_t). Packets are read into a 64-byte aligned buffer, so a big one goes from
 * the card by DMA straight into it.
 */
#include "lx_demux.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lx_services.h"
#define BIG_ALLOC(n)  heap_caps_malloc((n), MALLOC_CAP_SPIRAM)
#define BIG_CALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM)
#define DMA_ALLOC(n)  heap_caps_aligned_alloc(64, (n), MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA)
#define BIG_FREE(p)   heap_caps_free(p)
#define FAST_IO(f)    lx_file_fast_io(f)
#define LOGW(...)     ESP_LOGW("lx_demux", __VA_ARGS__)
#else
#define BIG_ALLOC(n)  malloc(n)
#define BIG_CALLOC(n) calloc(1, (n))
#define DMA_ALLOC(n)  malloc(n)
#define BIG_FREE(p)   free(p)
#define FAST_IO(f)    NULL
#define LOGW(...)     (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
#endif

#define MAX_MOOV     (48u << 20)     /* a moov this big is damaged, or a film of many hours */
#define MAX_PACKET   (16u << 20)
#define RESYNC_MAX   (1u << 20)      /* MP3 / ADTS: bytes searched for the next frame */
#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

typedef struct {
    uint64_t off;
    int64_t  dts;                    /* track timescale */
    uint32_t size;
    int32_t  cto;                    /* composition offset */
} sample_t;

typedef struct {
    uint32_t  timescale;
    int64_t   edit;                  /* media time of the first edit: subtracted from every time */
    sample_t *s;
    uint32_t  n, next;
    uint32_t *keys;                  /* sorted sample indices (0-based); NULL = every sample is a keyframe */
    uint32_t  nkeys;
    uint8_t  *extra;
} trk_t;

struct lx_demux {
    FILE    *f;
    void    *iobuf;
    int64_t  fsize;
    uint8_t  format;
    int      ntrk;
    trk_t    t[PAPP_DEMUX_TRACKS];
    papp_demux_info_t info;
    uint8_t *buf;                    /* the packet handed out */
    size_t   cap;
    int64_t  cover_off;
    /* MP3 / ADTS */
    int64_t  data_start, data_end, pos;
    int64_t  sample_pos;             /* audio samples before the frame at pos */
    uint32_t rate;
    uint8_t  toc[100];
    bool     has_toc;
    uint32_t toc_bytes;
};

/* ── Little helpers ─────────────────────────────────────────────────────── */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) << 32 | rd32(p + 4); }

static size_t read_at(lx_demux_t *d, int64_t off, void *buf, size_t n)
{
    if (off < 0 || off >= d->fsize) return 0;
    if (fseek(d->f, (long)off, SEEK_SET) != 0) return 0;
    return fread(buf, 1, n, d->f);
}

static uint8_t *need_buf(lx_demux_t *d, size_t n)
{
    if (n <= d->cap) return d->buf;
    size_t cap = (n + 4095) & ~(size_t)4095;
    uint8_t *b = DMA_ALLOC(cap);
    if (!b) return NULL;
    BIG_FREE(d->buf);
    d->buf = b;
    d->cap = cap;
    return b;
}

static int64_t to_us(int64_t t, uint32_t scale) { return scale ? t * 1000000 / scale : 0; }

/* Appends a code point as UTF-8 */
static size_t put_utf8(char *o, size_t at, size_t cap, uint32_t c)
{
    char b[4];
    size_t n;
    if (c < 0x80) { b[0] = (char)c; n = 1; }
    else if (c < 0x800) { b[0] = (char)(0xC0 | c >> 6); b[1] = (char)(0x80 | (c & 0x3F)); n = 2; }
    else { b[0] = (char)(0xE0 | c >> 12); b[1] = (char)(0x80 | (c >> 6 & 0x3F)); b[2] = (char)(0x80 | (c & 0x3F)); n = 3; }
    if (at + n >= cap) return at;
    memcpy(o + at, b, n);
    return at + n;
}

/* Text into out (cap bytes, NUL-terminated): enc 0 = Latin-1, 1 = UTF-16 with a BOM, 2 = UTF-16BE, 3 = UTF-8 */
static void text_to_utf8(int enc, const uint8_t *p, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    if (enc == 3) {
        for (size_t i = 0; i < n && p[i] && o + 1 < cap; i++) out[o++] = (char)p[i];
    } else if (enc == 1 || enc == 2) {
        bool le = false;
        if (enc == 1 && n >= 2) {
            le = p[0] == 0xFF && p[1] == 0xFE;
            if ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF)) { p += 2; n -= 2; }
        }
        for (size_t i = 0; i + 1 < n; i += 2) {
            uint32_t c = le ? (uint32_t)(p[i] | p[i + 1] << 8) : rd16(p + i);
            if (!c) break;
            if (c >= 0xD800 && c < 0xE000) c = '?';        /* outside the BMP: rare in tags */
            o = put_utf8(out, o, cap, c);
        }
    } else {
        for (size_t i = 0; i < n && p[i]; i++) o = put_utf8(out, o, cap, p[i]);
    }
    out[o] = 0;
    while (o && out[o - 1] == ' ') out[--o] = 0;
}

/* ── MP4 ────────────────────────────────────────────────────────────────── */

typedef struct { const uint8_t *p, *end; } cur_t;

/* The next box in [p, end): its type and body */
static bool box_next(cur_t *c, uint32_t *type, const uint8_t **body, size_t *len)
{
    if (c->end - c->p < 8) return false;
    uint64_t size = rd32(c->p);
    *type = rd32(c->p + 4);
    size_t hdr = 8;
    if (size == 1) {
        if (c->end - c->p < 16) return false;
        size = rd64(c->p + 8);
        hdr = 16;
    } else if (size == 0) {
        size = (uint64_t)(c->end - c->p);
    }
    if (size < hdr || size > (uint64_t)(c->end - c->p)) return false;
    *body = c->p + hdr;
    *len = (size_t)size - hdr;
    c->p += size;
    return true;
}

static bool box_find(const uint8_t *p, size_t len, uint32_t want, const uint8_t **body, size_t *blen)
{
    cur_t c = { p, p + len };
    uint32_t t;
    while (box_next(&c, &t, body, blen))
        if (t == want) return true;
    return false;
}

/* A path of nested boxes, e.g. "mdia", "minf", "stbl" */
static bool box_path(const uint8_t *p, size_t len, const uint32_t *path, int n, const uint8_t **body, size_t *blen)
{
    for (int i = 0; i < n; i++) {
        if (!box_find(p, len, path[i], body, blen)) return false;
        p = *body;
        len = *blen;
    }
    return true;
}

/* MPEG-4 descriptor length (1-4 bytes of 7 bits) */
static bool desc_len(const uint8_t **p, const uint8_t *end, uint32_t *len)
{
    *len = 0;
    for (int i = 0; i < 4; i++) {
        if (*p >= end) return false;
        uint8_t b = *(*p)++;
        *len = *len << 7 | (b & 0x7F);
        if (!(b & 0x80)) return true;
    }
    return true;
}

/* esds -> object type and the DecoderSpecificInfo (AudioSpecificConfig) */
static void parse_esds(const uint8_t *p, size_t len, uint8_t *oti, const uint8_t **dsi, uint32_t *dsi_len, uint32_t *br)
{
    const uint8_t *end = p + len;
    uint32_t l;
    p += 4;                                     /* version, flags */
    if (p >= end || *p++ != 0x03 || !desc_len(&p, end, &l)) return;
    if (end - p < 3) return;
    uint8_t flags = p[2];
    p += 3;
    if (flags & 0x80) p += 2;
    if (flags & 0x40) { if (p >= end) return; p += 1 + *p; }
    if (flags & 0x20) p += 2;
    if (p >= end || *p++ != 0x04 || !desc_len(&p, end, &l) || end - p < 13) return;
    *oti = p[0];
    *br = rd32(p + 9);
    p += 13;
    if (p < end && *p++ == 0x05 && desc_len(&p, end, &l) && l <= (uint32_t)(end - p)) {
        *dsi = p;
        *dsi_len = l;
    }
}

/* A child box anywhere below p (QuickTime puts mp4a's esds inside a 'wave' box) */
static bool box_deep(const uint8_t *p, size_t len, uint32_t want, const uint8_t **body, size_t *blen, int depth)
{
    cur_t c = { p, p + len };
    uint32_t t;
    const uint8_t *b;
    size_t bl;
    while (box_next(&c, &t, &b, &bl)) {
        if (t == want) { *body = b; *blen = bl; return true; }
        if (depth > 0 && t == FOURCC('w', 'a', 'v', 'e') && box_deep(b, bl, want, body, blen, depth - 1)) return true;
    }
    return false;
}

static uint32_t *u32_table(const uint8_t *b, size_t blen, size_t hdr, size_t entry, uint32_t *count)
{
    if (blen < hdr + 4) return NULL;
    uint32_t n = rd32(b + hdr);
    if ((uint64_t)n * entry > blen - hdr - 4) return NULL;
    *count = n;
    return (uint32_t *)(uintptr_t)(b + hdr + 4);          /* (read with rd32: may be unaligned) */
}

static int parse_trak(lx_demux_t *d, const uint8_t *trak, size_t tlen)
{
    static const uint32_t P_MDHD[] = { FOURCC('m','d','i','a'), FOURCC('m','d','h','d') };
    static const uint32_t P_HDLR[] = { FOURCC('m','d','i','a'), FOURCC('h','d','l','r') };
    static const uint32_t P_STBL[] = { FOURCC('m','d','i','a'), FOURCC('m','i','n','f'), FOURCC('s','t','b','l') };
    static const uint32_t P_ELST[] = { FOURCC('e','d','t','s'), FOURCC('e','l','s','t') };
    const uint8_t *b, *stbl;
    size_t bl, sl;

    if (!box_path(trak, tlen, P_HDLR, 2, &b, &bl) || bl < 12) return 0;
    uint32_t handler = rd32(b + 8);
    int type = handler == FOURCC('v','i','d','e') ? PAPP_TRACK_VIDEO : handler == FOURCC('s','o','u','n') ? PAPP_TRACK_AUDIO : 0;
    if (!type || d->ntrk == PAPP_DEMUX_TRACKS) return 0;
    if (!box_path(trak, tlen, P_MDHD, 2, &b, &bl) || bl < 24) return 0;
    uint32_t timescale;
    uint64_t mdur;
    if (b[0] == 1) { if (bl < 32) return 0; timescale = rd32(b + 20); mdur = rd64(b + 24); }
    else { timescale = rd32(b + 12); mdur = rd32(b + 16); }
    if (!timescale) return 0;
    if (!box_path(trak, tlen, P_STBL, 3, &stbl, &sl)) return 0;

    papp_demux_track_t *ti = &d->info.track[d->ntrk];
    trk_t *t = &d->t[d->ntrk];
    memset(ti, 0, sizeof(*ti));
    memset(t, 0, sizeof(*t));
    ti->type = (uint8_t)type;
    t->timescale = timescale;

    /* tkhd: rotation from the matrix */
    if (box_find(trak, tlen, FOURCC('t','k','h','d'), &b, &bl)) {
        size_t m = b[0] == 1 ? 52 : 40;
        if (bl >= m + 36) {
            int32_t a = (int32_t)rd32(b + m), bb = (int32_t)rd32(b + m + 4), c = (int32_t)rd32(b + m + 12);
            if (a == 0 && bb == 0x10000 && c == -0x10000) ti->rotation = 90;
            else if (a == -0x10000) ti->rotation = 180;
            else if (a == 0 && bb == -0x10000 && c == 0x10000) ti->rotation = 270;
        }
    }
    /* elst: the first edit that isn't empty (an empty one is a start delay: ignored) */
    if (box_path(trak, tlen, P_ELST, 2, &b, &bl) && bl >= 8) {
        uint32_t n = rd32(b + 4);
        size_t es = b[0] == 1 ? 20 : 12;
        for (uint32_t i = 0; i < n && 8 + (i + 1) * es <= bl; i++) {
            const uint8_t *e = b + 8 + i * es;
            int64_t mt = b[0] == 1 ? (int64_t)rd64(e + 8) : (int32_t)rd32(e + 4);
            if (mt >= 0) { t->edit = mt; break; }
        }
    }

    /* stsd: the first sample entry */
    if (!box_find(stbl, sl, FOURCC('s','t','s','d'), &b, &bl) || bl < 16) return 0;
    {
        cur_t c = { b + 8, b + bl };
        uint32_t fcc;
        const uint8_t *e;
        size_t el;
        if (!box_next(&c, &fcc, &e, &el)) return 0;
        for (int i = 0; i < 4; i++) ti->fourcc[i] = (char)(fcc >> (24 - 8 * i));
        const uint8_t *child;
        size_t cl;
        if (type == PAPP_TRACK_VIDEO && el >= 78) {
            ti->width = rd16(e + 24);
            ti->height = rd16(e + 26);
            if ((fcc == FOURCC('a','v','c','1') || fcc == FOURCC('a','v','c','3')) &&
                box_find(e + 78, el - 78, FOURCC('a','v','c','C'), &child, &cl) && cl) {
                ti->codec = PAPP_CODEC_H264;
                t->extra = BIG_ALLOC(cl);
                if (!t->extra) return PAPP_E_NOMEM;
                memcpy(t->extra, child, cl);
                ti->extra_len = (uint32_t)cl;
            }
        } else if (type == PAPP_TRACK_AUDIO && el >= 28) {
            uint16_t ver = rd16(e + 8);
            ti->channels = (uint8_t)rd16(e + 16);
            ti->rate = rd32(e + 24) >> 16;
            size_t kids = 28 + (ver == 1 ? 16 : ver == 2 ? 36 : 0);
            if (ver == 2 || !ti->rate) ti->rate = timescale;
            if (fcc == FOURCC('.','m','p','3') || fcc == FOURCC('m','p','3',' ')) ti->codec = PAPP_CODEC_MP3;
            if (fcc == FOURCC('m','p','4','a') && el > kids && box_deep(e + kids, el - kids, FOURCC('e','s','d','s'), &child, &cl, 2)) {
                uint8_t oti = 0;
                const uint8_t *dsi = NULL;
                uint32_t dl = 0, br = 0;
                parse_esds(child, cl, &oti, &dsi, &dl, &br);
                ti->bitrate = br;
                if (oti == 0x40 || (oti >= 0x66 && oti <= 0x68)) {
                    ti->codec = PAPP_CODEC_AAC;
                    if (dsi && dl) {
                        t->extra = BIG_ALLOC(dl);
                        if (!t->extra) return PAPP_E_NOMEM;
                        memcpy(t->extra, dsi, dl);
                        ti->extra_len = dl;
                    }
                } else if (oti == 0x69 || oti == 0x6B) {
                    ti->codec = PAPP_CODEC_MP3;
                }
            }
        }
        ti->extra = t->extra;
    }

    /* Sample tables */
    const uint8_t *sz, *sc, *co, *tt, *ct = NULL, *ss = NULL;
    size_t szl, scl, col, ttl, ctl = 0, ssl = 0;
    bool co64 = false;
    if (!box_find(stbl, sl, FOURCC('s','t','s','z'), &sz, &szl) || szl < 12) return 0;
    if (!box_find(stbl, sl, FOURCC('s','t','s','c'), &sc, &scl)) return 0;
    if (!box_find(stbl, sl, FOURCC('s','t','c','o'), &co, &col)) {
        if (!box_find(stbl, sl, FOURCC('c','o','6','4'), &co, &col)) return 0;
        co64 = true;
    }
    if (!box_find(stbl, sl, FOURCC('s','t','t','s'), &tt, &ttl)) return 0;
    box_find(stbl, sl, FOURCC('c','t','t','s'), &ct, &ctl);
    bool has_ss = box_find(stbl, sl, FOURCC('s','t','s','s'), &ss, &ssl);

    uint32_t fixed = rd32(sz + 4), n = rd32(sz + 8);
    if (!n || (!fixed && (uint64_t)n * 4 > szl - 12)) return 0;
    t->s = BIG_CALLOC((size_t)n * sizeof(sample_t));
    if (!t->s) return PAPP_E_NOMEM;
    t->n = n;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < n; i++) {
        t->s[i].size = fixed ? fixed : rd32(sz + 12 + 4 * i);
        bytes += t->s[i].size;
    }

    uint32_t nsc, nco;
    const uint8_t *scp = (const uint8_t *)u32_table(sc, scl, 4, 12, &nsc);
    const uint8_t *cop = (const uint8_t *)u32_table(co, col, 4, co64 ? 8 : 4, &nco);
    if (!scp || !cop || !nsc) return 0;
    uint32_t idx = 0;
    for (uint32_t i = 0; i < nsc && idx < n; i++) {
        uint32_t first = rd32(scp + 12 * i), per = rd32(scp + 12 * i + 4);
        uint32_t last = i + 1 < nsc ? rd32(scp + 12 * (i + 1)) : nco + 1;
        for (uint32_t ch = first; ch < last && ch <= nco && idx < n; ch++) {
            uint64_t off = co64 ? rd64(cop + 8 * (ch - 1)) : rd32(cop + 4 * (ch - 1));
            for (uint32_t k = 0; k < per && idx < n; k++) {
                t->s[idx].off = off;
                off += t->s[idx].size;
                idx++;
            }
        }
    }
    if (idx < n) t->n = n = idx;                /* a short table: keep what it describes */

    uint32_t ntt;
    const uint8_t *ttp = (const uint8_t *)u32_table(tt, ttl, 4, 8, &ntt);
    int64_t dts = 0;
    uint32_t delta = 0;
    idx = 0;
    for (uint32_t i = 0; ttp && i < ntt && idx < n; i++) {
        uint32_t cnt = rd32(ttp + 8 * i);
        delta = rd32(ttp + 8 * i + 4);
        for (uint32_t k = 0; k < cnt && idx < n; k++) { t->s[idx++].dts = dts; dts += delta; }
    }
    for (; idx < n; idx++) { t->s[idx].dts = dts; dts += delta; }
    if (ct) {
        uint32_t nct;
        const uint8_t *ctp = (const uint8_t *)u32_table(ct, ctl, 4, 8, &nct);
        idx = 0;
        for (uint32_t i = 0; ctp && i < nct && idx < n; i++) {
            uint32_t cnt = rd32(ctp + 8 * i);
            int32_t off = (int32_t)rd32(ctp + 8 * i + 4);
            for (uint32_t k = 0; k < cnt && idx < n; k++) t->s[idx++].cto = off;
        }
    }
    if (has_ss) {
        uint32_t nk;
        const uint8_t *kp = (const uint8_t *)u32_table(ss, ssl, 4, 4, &nk);
        if (kp && nk) {
            t->keys = BIG_ALLOC((size_t)nk * 4);
            if (!t->keys) return PAPP_E_NOMEM;
            for (uint32_t i = 0; i < nk; i++) {
                uint32_t k = rd32(kp + 4 * i);
                t->keys[t->nkeys++] = k ? k - 1 : 0;
            }
        }
    }

    int64_t dur = mdur ? (int64_t)mdur : dts;
    ti->duration_us = to_us(dur, timescale);
    ti->packets = n;
    if (ti->duration_us > 0) {
        if (!ti->bitrate) ti->bitrate = (uint32_t)(bytes * 8 * 1000000 / (uint64_t)ti->duration_us);
        if (type == PAPP_TRACK_VIDEO) ti->fps_x1000 = (uint32_t)((uint64_t)n * 1000000000ull / (uint64_t)ti->duration_us);
    }
    d->ntrk++;
    return 0;
}

static void ilst_text(const uint8_t *b, size_t bl, char *out, size_t cap)
{
    const uint8_t *v;
    size_t vl;
    if (out[0] || !box_find(b, bl, FOURCC('d','a','t','a'), &v, &vl) || vl < 8) return;
    text_to_utf8(3, v + 8, vl - 8, out, cap);
}

static void parse_meta(lx_demux_t *d, const uint8_t *moov, size_t ml, int64_t moov_off)
{
    const uint8_t *u, *m, *il;
    size_t ul, mlen, ill;
    if (!box_find(moov, ml, FOURCC('u','d','t','a'), &u, &ul) || !box_find(u, ul, FOURCC('m','e','t','a'), &m, &mlen))
        return;
    /* ISO meta is a full box (4 bytes of version and flags), QuickTime's is not */
    if (mlen >= 4 && rd32(m) == 0) { m += 4; mlen -= 4; }
    if (!box_find(m, mlen, FOURCC('i','l','s','t'), &il, &ill)) return;
    cur_t c = { il, il + ill };
    uint32_t t;
    const uint8_t *b;
    size_t bl;
    while (box_next(&c, &t, &b, &bl)) {
        if (t == FOURCC(0xA9,'n','a','m')) ilst_text(b, bl, d->info.title, sizeof(d->info.title));
        else if (t == FOURCC(0xA9,'A','R','T') || t == FOURCC('a','A','R','T')) ilst_text(b, bl, d->info.artist, sizeof(d->info.artist));
        else if (t == FOURCC(0xA9,'a','l','b')) ilst_text(b, bl, d->info.album, sizeof(d->info.album));
        else if (t == FOURCC('c','o','v','r') && !d->info.cover_len) {
            const uint8_t *v;
            size_t vl;
            if (box_find(b, bl, FOURCC('d','a','t','a'), &v, &vl) && vl > 8) {
                d->cover_off = moov_off + (v + 8 - moov);
                d->info.cover_len = (uint32_t)(vl - 8);
                d->info.cover_png = rd32(v) == 14 || (vl > 12 && v[8] == 0x89 && v[9] == 'P');
            }
        }
    }
}

static int open_mp4(lx_demux_t *d)
{
    int64_t pos = 0, moov_off = -1;
    uint64_t moov_len = 0;
    while (pos + 8 <= d->fsize) {
        uint8_t h[16];
        if (read_at(d, pos, h, 16) < 8) break;
        uint64_t size = rd32(h);
        uint32_t type = rd32(h + 4);
        size_t hdr = 8;
        if (size == 1) { size = rd64(h + 8); hdr = 16; }
        else if (size == 0) size = (uint64_t)(d->fsize - pos);
        if (size < hdr) break;
        if (type == FOURCC('m','o','o','v')) { moov_off = pos + (int64_t)hdr; moov_len = size - hdr; break; }
        pos += (int64_t)size;
    }
    if (moov_off < 0) {
        LOGW("no moov box (fragmented or incomplete MP4)");
        return PAPP_E_UNSUPPORTED;
    }
    if (moov_len > MAX_MOOV || moov_off + (int64_t)moov_len > d->fsize) return PAPP_E_IO;
    uint8_t *moov = BIG_ALLOC((size_t)moov_len);
    if (!moov) return PAPP_E_NOMEM;
    if (read_at(d, moov_off, moov, (size_t)moov_len) != moov_len) { BIG_FREE(moov); return PAPP_E_IO; }

    int err = 0;
    cur_t c = { moov, moov + moov_len };
    uint32_t t;
    const uint8_t *b;
    size_t bl;
    while (!err && box_next(&c, &t, &b, &bl))
        if (t == FOURCC('t','r','a','k')) err = parse_trak(d, b, bl);
    if (!err) parse_meta(d, moov, (size_t)moov_len, moov_off);
    BIG_FREE(moov);
    if (err) return err;
    if (!d->ntrk) return PAPP_E_UNSUPPORTED;
    d->format = PAPP_DEMUX_MP4;
    return 0;
}

/* ── MP3 / ADTS ─────────────────────────────────────────────────────────── */

typedef struct { int len, rate, channels, samples, kbps; } frame_t;

static bool mp3_frame(const uint8_t *h, frame_t *f)
{
    static const uint16_t br1[16] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };
    static const uint16_t br2[16] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 };
    static const uint16_t sr[3] = { 44100, 48000, 32000 };
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return false;
    int ver = h[1] >> 3 & 3, layer = h[1] >> 1 & 3, bri = h[2] >> 4, sri = h[2] >> 2 & 3;
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) return false;   /* layer III, not free format */
    f->kbps = ver == 3 ? br1[bri] : br2[bri];
    f->rate = sr[sri] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
    f->samples = ver == 3 ? 1152 : 576;
    f->len = f->samples / 8 * f->kbps * 1000 / f->rate + (h[2] >> 1 & 1);
    f->channels = (h[3] >> 6) == 3 ? 1 : 2;
    return true;
}

static bool adts_frame(const uint8_t *h, frame_t *f)
{
    static const uint32_t sr[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    if (h[0] != 0xFF || (h[1] & 0xF6) != 0xF0) return false;
    int sfi = h[2] >> 2 & 0xF;
    if (sfi >= 13) return false;
    f->rate = (int)sr[sfi];
    f->channels = (h[2] & 1) << 2 | h[3] >> 6;
    f->len = (h[3] & 3) << 11 | h[4] << 3 | h[5] >> 5;
    f->samples = 1024 * ((h[6] & 3) + 1);
    f->kbps = 0;
    return f->len >= 7;
}

static bool frame_at(lx_demux_t *d, const uint8_t *h, frame_t *f)
{
    return d->format == PAPP_DEMUX_MP3 ? mp3_frame(h, f) : adts_frame(h, f);
}

/* From pos on, the first offset with a frame whose next frame also checks out (or that ends the data) */
static int64_t resync(lx_demux_t *d, int64_t pos)
{
    uint8_t *w = need_buf(d, 4096 + 16);
    if (!w) return -1;
    for (int64_t base = pos; base < d->data_end && base - pos < RESYNC_MAX; base += 4096) {
        size_t n = read_at(d, base, w, 4096 + 16);
        for (size_t i = 0; i + 10 <= n; i++) {
            frame_t f, g;
            if (!frame_at(d, w + i, &f)) continue;
            int64_t at = base + (int64_t)i, next = at + f.len;
            if (next >= d->data_end) return at;
            uint8_t h[10];
            if (read_at(d, next, h, 10) == 10 && frame_at(d, h, &g) && g.rate == f.rate) return at;
            read_at(d, base, w, 4096 + 16);           /* (the probe moved the file position; refill) */
        }
    }
    return -1;
}

/* ID3v2 at the start: tags, and where the audio begins */
static int64_t parse_id3v2(lx_demux_t *d)
{
    uint8_t h[10];
    if (read_at(d, 0, h, 10) != 10 || memcmp(h, "ID3", 3) != 0) return 0;
    int ver = h[3];
    uint32_t size = (uint32_t)(h[6] & 0x7F) << 21 | (h[7] & 0x7F) << 14 | (h[8] & 0x7F) << 7 | (h[9] & 0x7F);
    int64_t end = 10 + (int64_t)size + (h[5] & 0x10 ? 10 : 0);
    bool unsync = h[5] & 0x80;
    int64_t p = 10;
    if (h[5] & 0x40) {                          /* extended header */
        uint8_t e[4];
        if (read_at(d, p, e, 4) != 4) return end;
        uint32_t es = ver == 4 ? (uint32_t)(e[0] & 0x7F) << 21 | (e[1] & 0x7F) << 14 | (e[2] & 0x7F) << 7 | (e[3] & 0x7F)
                               : rd32(e) + 4;
        p += es;
    }
    int hl = ver == 2 ? 6 : 10;
    uint8_t *tmp = BIG_ALLOC(1024);
    if (!tmp) return end;
    while (p + hl <= 10 + (int64_t)size) {
        uint8_t fh[10];
        if (read_at(d, p, fh, (size_t)hl) != (size_t)hl || !fh[0]) break;
        uint32_t fl = ver == 2 ? (uint32_t)fh[3] << 16 | fh[4] << 8 | fh[5]
                    : ver == 4 ? (uint32_t)(fh[4] & 0x7F) << 21 | (fh[5] & 0x7F) << 14 | (fh[6] & 0x7F) << 7 | (fh[7] & 0x7F)
                    : rd32(fh + 4);
        int64_t body = p + hl;
        p = body + fl;
        if (p > 10 + (int64_t)size || !fl) break;
        char id[5] = { (char)fh[0], (char)fh[1], (char)fh[2], ver == 2 ? 0 : (char)fh[3], 0 };
        char *dst = NULL;
        size_t cap = 0;
        if (!strcmp(id, "TIT2") || !strcmp(id, "TT2")) { dst = d->info.title; cap = sizeof(d->info.title); }
        else if (!strcmp(id, "TPE1") || !strcmp(id, "TP1")) { dst = d->info.artist; cap = sizeof(d->info.artist); }
        else if (!strcmp(id, "TALB") || !strcmp(id, "TAL")) { dst = d->info.album; cap = sizeof(d->info.album); }
        if (dst && !dst[0]) {
            size_t n = read_at(d, body, tmp, fl < 1024 ? fl : 1024);
            if (n > 1) text_to_utf8(tmp[0], tmp + 1, n - 1, dst, cap);
        } else if ((!strcmp(id, "APIC") || !strcmp(id, "PIC")) && !d->info.cover_len && !unsync) {
            size_t n = read_at(d, body, tmp, fl < 1024 ? fl : 1024);
            if (n < 4) continue;
            int enc = tmp[0];
            size_t i = 1;
            if (ver == 2) i += 3;                   /* "JPG" / "PNG" */
            else { while (i < n && tmp[i]) i++; i++; }
            i++;                                    /* picture type */
            if (enc == 1 || enc == 2) { while (i + 1 < n && (tmp[i] || tmp[i + 1])) i += 2; i += 2; }
            else { while (i < n && tmp[i]) i++; i++; }
            if (i < n && i < fl) {
                d->cover_off = body + (int64_t)i;
                d->info.cover_len = fl - (uint32_t)i;
                d->info.cover_png = tmp[i] == 0x89;
            }
        }
    }
    BIG_FREE(tmp);
    return end;
}

static void parse_id3v1(lx_demux_t *d)
{
    uint8_t t[128];
    if (d->data_end < 128 || read_at(d, d->data_end - 128, t, 128) != 128 || memcmp(t, "TAG", 3) != 0) return;
    d->data_end -= 128;
    if (!d->info.title[0]) text_to_utf8(0, t + 3, 30, d->info.title, sizeof(d->info.title));
    if (!d->info.artist[0]) text_to_utf8(0, t + 33, 30, d->info.artist, sizeof(d->info.artist));
    if (!d->info.album[0]) text_to_utf8(0, t + 63, 30, d->info.album, sizeof(d->info.album));
}

static int open_stream(lx_demux_t *d)
{
    int64_t start = parse_id3v2(d);
    d->data_end = d->fsize;
    uint8_t h[10];
    frame_t f;
    if (read_at(d, start, h, 10) != 10) return PAPP_E_UNSUPPORTED;
    if (mp3_frame(h, &f)) d->format = PAPP_DEMUX_MP3;
    else if (adts_frame(h, &f)) d->format = PAPP_DEMUX_ADTS;
    else {
        /* junk before the first frame: look a little further, MP3 first */
        d->data_end = d->fsize;
        d->format = PAPP_DEMUX_MP3;
        int64_t at = resync(d, start);
        if (at < 0 || at - start > 65536) {
            d->format = PAPP_DEMUX_ADTS;
            at = resync(d, start);
            if (at < 0 || at - start > 65536) return PAPP_E_UNSUPPORTED;
        }
        start = at;
        if (read_at(d, start, h, 10) != 10 || !frame_at(d, h, &f)) return PAPP_E_UNSUPPORTED;
    }
    parse_id3v1(d);
    d->data_start = start;
    d->rate = (uint32_t)f.rate;

    papp_demux_track_t *ti = &d->info.track[0];
    ti->type = PAPP_TRACK_AUDIO;
    ti->rate = (uint32_t)f.rate;
    ti->channels = (uint8_t)f.channels;
    int64_t bytes = d->data_end - start;
    if (d->format == PAPP_DEMUX_MP3) {
        ti->codec = PAPP_CODEC_MP3;
        memcpy(ti->fourcc, "mp3 ", 4);
        /* Xing / Info / VBRI in the first frame: the length and a seek table; that frame is no audio */
        uint8_t x[200];
        size_t n = read_at(d, start, x, sizeof(x));
        int ver = h[1] >> 3 & 3;
        size_t xo = 4 + (ver == 3 ? (f.channels == 1 ? 17 : 32) : (f.channels == 1 ? 9 : 17));
        uint32_t frames = 0;
        if (xo + 8 <= n && (!memcmp(x + xo, "Xing", 4) || !memcmp(x + xo, "Info", 4))) {
            uint32_t flags = rd32(x + xo + 4);
            size_t q = xo + 8;
            if ((flags & 1) && q + 4 <= n) { frames = rd32(x + q); q += 4; }
            if ((flags & 2) && q + 4 <= n) { d->toc_bytes = rd32(x + q); q += 4; }
            if ((flags & 4) && q + 100 <= n && d->toc_bytes) { memcpy(d->toc, x + q, 100); d->has_toc = true; }
            d->data_start += f.len;
        } else if (36 + 18 <= n && !memcmp(x + 36, "VBRI", 4)) {
            frames = rd32(x + 36 + 14);
            d->data_start += f.len;
        }
        if (frames) {
            ti->packets = frames;
            ti->duration_us = (int64_t)frames * f.samples * 1000000 / f.rate;
            if (ti->duration_us) ti->bitrate = (uint32_t)(bytes * 8 * 1000000 / ti->duration_us);
        } else {
            ti->bitrate = (uint32_t)f.kbps * 1000;
            ti->duration_us = bytes * 8 * 1000000 / ti->bitrate;
        }
    } else {
        ti->codec = PAPP_CODEC_AAC;
        memcpy(ti->fourcc, "adts", 4);
        /* the length from the average of the first frames */
        int64_t p = start, sum = 0;
        int cnt = 0;
        while (cnt < 64 && p < d->data_end) {
            uint8_t g[10];
            frame_t ff;
            if (read_at(d, p, g, 10) != 10 || !adts_frame(g, &ff)) break;
            sum += ff.len;
            p += ff.len;
            cnt++;
        }
        if (cnt) {
            double frames = (double)bytes * cnt / (double)sum;
            ti->duration_us = (int64_t)(frames * f.samples * 1000000.0 / f.rate);
            if (ti->duration_us) ti->bitrate = (uint32_t)(bytes * 8 * 1000000 / ti->duration_us);
        }
    }
    d->pos = d->data_start;
    d->ntrk = 1;
    return 0;
}

static int read_stream(lx_demux_t *d, papp_demux_packet_t *pkt)
{
    for (;;) {
        if (d->pos + 4 > d->data_end) return PAPP_E_EOF;
        uint8_t h[10];
        frame_t f;
        if (read_at(d, d->pos, h, 10) < 7 || !frame_at(d, h, &f) || d->pos + f.len > d->data_end) {
            if (d->pos + 10 >= d->data_end) return PAPP_E_EOF;
            int64_t at = resync(d, d->pos + 1);
            if (at < 0) return PAPP_E_EOF;
            d->pos = at;
            continue;
        }
        uint8_t *b = need_buf(d, (size_t)f.len);
        if (!b) return PAPP_E_NOMEM;
        if (read_at(d, d->pos, b, (size_t)f.len) != (size_t)f.len) return PAPP_E_IO;
        pkt->data = b;
        pkt->len = (uint32_t)f.len;
        pkt->track = 0;
        pkt->keyframe = 1;
        pkt->pts = pkt->dts = d->sample_pos * 1000000 / (f.rate ? f.rate : 1);
        d->sample_pos += f.samples;
        d->pos += f.len;
        return 1;
    }
}

static int seek_stream(lx_demux_t *d, int64_t us, int64_t *landed)
{
    papp_demux_track_t *ti = &d->info.track[0];
    if (us <= 0 || ti->duration_us <= 0) {
        d->pos = d->data_start;
        d->sample_pos = 0;
        if (landed) *landed = 0;
        return 0;
    }
    if (us > ti->duration_us) us = ti->duration_us;
    int64_t bytes = d->data_end - d->data_start, at;
    double pct = (double)us * 100.0 / (double)ti->duration_us;
    if (d->has_toc) {
        int i = pct >= 99.0 ? 99 : (int)pct;
        double a = d->toc[i], b = i < 99 ? d->toc[i + 1] : 256.0;
        at = d->data_start + (int64_t)((a + (b - a) * (pct - i)) / 256.0 * d->toc_bytes);
    } else {
        at = d->data_start + (int64_t)(pct / 100.0 * (double)bytes);
    }
    int64_t s = resync(d, at);
    if (s < 0) { d->pos = d->data_end; return 0; }
    d->pos = s;
    uint8_t h[10];
    frame_t f;
    int spf = read_at(d, s, h, 10) == 10 && frame_at(d, h, &f) ? f.samples : 1152;
    d->sample_pos = (us * d->rate / 1000000) / spf * spf;
    if (landed) *landed = d->sample_pos * 1000000 / (d->rate ? d->rate : 1);
    return 0;
}

/* ── MP4 reading and seeking ────────────────────────────────────────────── */

static int64_t dts_us(const trk_t *t, uint32_t i) { return to_us(t->s[i].dts - t->edit, t->timescale); }
static int64_t pts_us(const trk_t *t, uint32_t i) { return to_us(t->s[i].dts + t->s[i].cto - t->edit, t->timescale); }

static bool is_key(const trk_t *t, uint32_t i)
{
    if (!t->keys) return true;
    uint32_t lo = 0, hi = t->nkeys;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (t->keys[m] < i) lo = m + 1; else hi = m; }
    return lo < t->nkeys && t->keys[lo] == i;
}

static uint32_t default_mask(const lx_demux_t *d)
{
    uint32_t m = 0;
    if (d->info.video >= 0) m |= 1u << d->info.video;
    if (d->info.audio >= 0) m |= 1u << d->info.audio;
    return m;
}

static int read_mp4(lx_demux_t *d, uint32_t mask, papp_demux_packet_t *pkt)
{
    if (!mask) mask = default_mask(d);
    int best = -1;
    uint64_t best_off = UINT64_MAX;
    for (int i = 0; i < d->ntrk; i++) {
        trk_t *t = &d->t[i];
        if (!(mask >> i & 1) || t->next >= t->n) continue;
        if (t->s[t->next].off < best_off) { best_off = t->s[t->next].off; best = i; }
    }
    if (best < 0) return PAPP_E_EOF;
    trk_t *t = &d->t[best];
    uint32_t i = t->next++;
    uint32_t size = t->s[i].size;
    if (size > MAX_PACKET) return PAPP_E_IO;
    uint8_t *b = need_buf(d, size ? size : 1);
    if (!b) return PAPP_E_NOMEM;
    if (size && read_at(d, (int64_t)t->s[i].off, b, size) != size) return PAPP_E_IO;
    pkt->data = b;
    pkt->len = size;
    pkt->track = (uint8_t)best;
    pkt->keyframe = is_key(t, i);
    pkt->dts = dts_us(t, i);
    pkt->pts = pts_us(t, i);
    return 1;
}

/* Last sample with dts at or before us (0 if none) */
static uint32_t find_dts(const trk_t *t, int64_t us)
{
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (dts_us(t, m) <= us) lo = m + 1; else hi = m; }
    return lo ? lo - 1 : 0;
}

static int seek_mp4(lx_demux_t *d, int64_t us, int64_t *landed)
{
    int ref = d->info.video >= 0 ? d->info.video : d->info.audio >= 0 ? d->info.audio : 0;
    trk_t *r = &d->t[ref];
    uint32_t i = find_dts(r, us < 0 ? 0 : us);
    if (r->keys) {
        uint32_t lo = 0, hi = r->nkeys;
        while (lo < hi) { uint32_t m = (lo + hi) / 2; if (r->keys[m] <= i) lo = m + 1; else hi = m; }
        i = lo ? r->keys[lo - 1] : (r->nkeys ? r->keys[0] : 0);
    }
    if (i >= r->n) i = r->n ? r->n - 1 : 0;
    r->next = i;
    int64_t at = r->n ? pts_us(r, i) : 0;
    if (at < 0) at = 0;
    for (int k = 0; k < d->ntrk; k++)
        if (k != ref && d->t[k].n) d->t[k].next = find_dts(&d->t[k], at);
    if (landed) *landed = at;
    return 0;
}

/* ── Public ─────────────────────────────────────────────────────────────── */

void lx_demux_close(lx_demux_t *d)
{
    if (!d) return;
    if (d->f) fclose(d->f);
    BIG_FREE(d->iobuf);
    for (int i = 0; i < PAPP_DEMUX_TRACKS; i++) {
        BIG_FREE(d->t[i].s);
        BIG_FREE(d->t[i].keys);
        BIG_FREE(d->t[i].extra);
    }
    BIG_FREE(d->buf);
    BIG_FREE(d);
}

int lx_demux_open(const char *path, lx_demux_t **out, papp_demux_info_t *info)
{
    *out = NULL;
    lx_demux_t *d = BIG_CALLOC(sizeof(*d));
    if (!d) return PAPP_E_NOMEM;
    d->f = fopen(path, "rb");
    if (!d->f) { BIG_FREE(d); return PAPP_E_ARG; }
    d->iobuf = FAST_IO(d->f);
    fseek(d->f, 0, SEEK_END);
    d->fsize = ftell(d->f);
    d->info.video = d->info.audio = -1;

    uint8_t h[12];
    int err = PAPP_E_UNSUPPORTED;
    if (read_at(d, 0, h, 12) == 12) {
        uint32_t t = rd32(h + 4);
        if (t == FOURCC('f','t','y','p') || t == FOURCC('m','o','o','v') || t == FOURCC('m','d','a','t') ||
            t == FOURCC('w','i','d','e') || t == FOURCC('f','r','e','e') || t == FOURCC('s','k','i','p') ||
            t == FOURCC('p','n','o','t'))
            err = open_mp4(d);
        else
            err = open_stream(d);
    }
    if (err) { lx_demux_close(d); return err; }

    d->info.format = d->format;
    d->info.ntracks = (uint8_t)d->ntrk;
    for (int i = 0; i < d->ntrk; i++) {
        papp_demux_track_t *ti = &d->info.track[i];
        if (ti->duration_us > d->info.duration_us) d->info.duration_us = ti->duration_us;
        if (!ti->codec) continue;
        if (ti->type == PAPP_TRACK_VIDEO && d->info.video < 0) d->info.video = (int8_t)i;
        if (ti->type == PAPP_TRACK_AUDIO && d->info.audio < 0) d->info.audio = (int8_t)i;
    }
    if (info) *info = d->info;
    *out = d;
    return 0;
}

int lx_demux_read(lx_demux_t *d, uint32_t tracks, papp_demux_packet_t *pkt)
{
    memset(pkt, 0, sizeof(*pkt));
    return d->format == PAPP_DEMUX_MP4 ? read_mp4(d, tracks, pkt) : read_stream(d, pkt);
}

int lx_demux_seek(lx_demux_t *d, int64_t us, int64_t *landed)
{
    return d->format == PAPP_DEMUX_MP4 ? seek_mp4(d, us, landed) : seek_stream(d, us, landed);
}

int lx_demux_cover(lx_demux_t *d, void *buf, size_t len)
{
    if (!d->info.cover_len) return 0;
    if (len < d->info.cover_len) return PAPP_E_LIMIT;
    return read_at(d, d->cover_off, buf, d->info.cover_len) == d->info.cover_len ? (int)d->info.cover_len : PAPP_E_IO;
}
