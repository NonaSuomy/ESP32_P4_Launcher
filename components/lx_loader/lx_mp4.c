/*
 * lx_mp4: MP4 (ISO BMFF) writer for camera recordings. See lx_mp4.h.
 *
 * Every sample is its own chunk (stsc: one sample per chunk, stco / co64 = each sample's offset), so a
 * second (audio) track can interleave with the video in the one mdat without more bookkeeping.
 */
#include "lx_mp4.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "papp_abi.h"

static const char *TAG = "lx_mp4";

#define BLOCK        (64 * 1024)
#define NBLOCKS      24                  /* 1.5 MB: ~3 s of 4 Mbit/s video while the card is busy */
#define DATA_START   4096                /* mdat's payload: sector- and 64-byte aligned */
#define MDAT_HDR     (DATA_START - 16)   /* size = 1, "mdat", 64-bit size */
#define VIDEO_SCALE  90000
#define WRITER_STACK 6144

typedef struct {
    uint32_t *size;                      /* per sample */
    uint64_t *off;
    uint32_t *pts;                       /* in the track's timescale, from the first sample */
    uint32_t *keys;                      /* 1-based sample numbers of keyframes */
    uint32_t n, cap, nkeys, kcap;
} track_t;

struct lx_mp4 {
    FILE *f;
    int w, h;
    volatile int err;
    /* blocks */
    uint8_t *pool;
    QueueHandle_t free_q, full_q;        /* block indices; full_q: idx | len << 8, 0xFF = finish */
    SemaphoreHandle_t done;
    TaskHandle_t task;
    int64_t write_us, write_max_us;      /* the writer's time in fwrite */
    uint32_t writes;
    int cur;                             /* block being filled, -1 */
    uint32_t fill;
    uint64_t data;                       /* mdat payload bytes so far */
    /* video */
    track_t v;
    int64_t t0;
    uint8_t *sps, *pps;
    uint16_t sps_len, pps_len;
    /* audio */
    SemaphoreHandle_t mu;                /* the two tracks' producers */
    track_t a;
    int a_rate, a_ch;
    uint32_t a_bitrate, a_max;
    int64_t a_lead_us;                   /* the first audio frame after the first video frame */
};

/* ── writer task ───────────────────────────────────────────────────────── */

static void writer_task(void *arg)
{
    lx_mp4_t *m = arg;
    for (;;) {
        uint32_t msg;
        xQueueReceive(m->full_q, &msg, portMAX_DELAY);
        int idx = (int)(msg & 0xFF);
        if (idx == 0xFF) break;
        size_t len = msg >> 8;
        int64_t t0 = esp_timer_get_time();
        if (!m->err && fwrite(m->pool + (size_t)idx * BLOCK, 1, len, m->f) != len) {
            ESP_LOGE(TAG, "write failed (card full?)");
            m->err = PAPP_E_IO;
        }
        int64_t t = esp_timer_get_time() - t0;
        m->write_us += t;
        m->writes++;
        if (t > m->write_max_us) m->write_max_us = t;
        if (t > 300000) ESP_LOGW(TAG, "a %u-byte write took %lld ms", (unsigned)len, t / 1000);
        xQueueSend(m->free_q, &idx, portMAX_DELAY);
    }
    xSemaphoreGive(m->done);
    vTaskDelete(NULL);
}

static void push_block(lx_mp4_t *m, uint32_t len)
{
    uint32_t msg = (uint32_t)m->cur | len << 8;
    xQueueSend(m->full_q, &msg, portMAX_DELAY);
    m->cur = -1;
    m->fill = 0;
}

/* Room for len more bytes without waiting */
static bool room(lx_mp4_t *m, size_t len)
{
    size_t have = (size_t)uxQueueMessagesWaiting(m->free_q) * BLOCK;
    if (m->cur >= 0) have += BLOCK - m->fill;
    return have >= len;
}

static void put(lx_mp4_t *m, const void *p, size_t len)
{
    const uint8_t *s = p;
    while (len) {
        if (m->cur < 0) {
            int idx;
            if (xQueueReceive(m->free_q, &idx, 0) != pdTRUE) return;   /* room() said there is */
            m->cur = idx;
            m->fill = 0;
        }
        size_t n = BLOCK - m->fill;
        if (n > len) n = len;
        memcpy(m->pool + (size_t)m->cur * BLOCK + m->fill, s, n);
        m->fill += n;
        m->data += n;
        s += n;
        len -= n;
        if (m->fill == BLOCK) push_block(m, BLOCK);
    }
}

/* ── open ──────────────────────────────────────────────────────────────── */

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void free_mp4(lx_mp4_t *m)
{
    if (m->free_q) vQueueDelete(m->free_q);
    if (m->full_q) vQueueDelete(m->full_q);
    if (m->done) vSemaphoreDelete(m->done);
    if (m->mu) vSemaphoreDelete(m->mu);
    heap_caps_free(m->pool);
    track_t *t[2] = { &m->v, &m->a };
    for (int i = 0; i < 2; i++) {
        free(t[i]->size);
        free(t[i]->off);
        free(t[i]->pts);
        free(t[i]->keys);
    }
    free(m->sps);
    free(m->pps);
    heap_caps_free(m);
}

lx_mp4_t *lx_mp4_open(const char *path, int w, int h, int *err)
{
    *err = PAPP_E_NOMEM;
    lx_mp4_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    if (!m) return NULL;
    m->w = w;
    m->h = h;
    m->cur = -1;
    m->t0 = -1;
    m->pool = heap_caps_aligned_alloc(64, (size_t)NBLOCKS * BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    m->free_q = xQueueCreate(NBLOCKS, sizeof(int));
    m->full_q = xQueueCreate(NBLOCKS + 1, sizeof(uint32_t));
    m->done = xSemaphoreCreateBinary();
    m->mu = xSemaphoreCreateMutex();
    if (!m->pool || !m->free_q || !m->full_q || !m->done || !m->mu) goto fail;
    for (int i = 0; i < NBLOCKS; i++) xQueueSend(m->free_q, &i, 0);

    m->f = fopen(path, "wb");
    if (!m->f) {
        ESP_LOGE(TAG, "%s: can't create (errno %d)", path, errno);
        *err = PAPP_E_IO;
        goto fail;
    }
    setvbuf(m->f, NULL, _IONBF, 0);       /* straight from the aligned blocks to the card */
    /* ftyp, free, the mdat header (its size is set at close) in the first 4 KB, written from block 0 */
    uint8_t *h0 = m->pool;
    memset(h0, 0, DATA_START);
    static const uint8_t ftyp[32] = { 0, 0, 0, 32, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0,
                                      'i', 's', 'o', 'm', 'i', 's', 'o', '2', 'a', 'v', 'c', '1', 'm', 'p', '4', '1' };
    memcpy(h0, ftyp, sizeof(ftyp));
    be32(h0 + 32, MDAT_HDR - 32);
    memcpy(h0 + 36, "free", 4);
    be32(h0 + MDAT_HDR, 1);
    memcpy(h0 + MDAT_HDR + 4, "mdat", 4);
    if (fwrite(h0, 1, DATA_START, m->f) != DATA_START) {
        ESP_LOGE(TAG, "%s: header write failed (errno %d)", path, errno);
        *err = PAPP_E_IO;
        goto fail;
    }
    if (xTaskCreatePinnedToCore(writer_task, "lx_mp4", WRITER_STACK, m, 4, &m->task, tskNO_AFFINITY) != pdPASS) goto fail;
    *err = PAPP_E_OK;
    return m;
fail:
    if (m->f) {
        fclose(m->f);
        remove(path);
    }
    free_mp4(m);
    return NULL;
}

/* ── samples ───────────────────────────────────────────────────────────── */

static bool grow32(uint32_t **a, uint32_t *cap, uint32_t need)
{
    if (need <= *cap) return true;
    uint32_t nc = *cap ? *cap * 2 : 1024;
    while (nc < need) nc *= 2;
    void *p = heap_caps_realloc(*a, (size_t)nc * 4, MALLOC_CAP_SPIRAM);
    if (!p) return false;
    *a = p;
    *cap = nc;
    return true;
}

static bool add_sample(track_t *t, uint32_t size, uint64_t off, uint32_t pts, bool key)
{
    if (t->n == t->cap) {
        uint32_t nc = t->cap ? t->cap * 2 : 1024;
        void *a = heap_caps_realloc(t->size, (size_t)nc * 4, MALLOC_CAP_SPIRAM);
        if (!a) return false;
        t->size = a;
        a = heap_caps_realloc(t->pts, (size_t)nc * 4, MALLOC_CAP_SPIRAM);
        if (!a) return false;
        t->pts = a;
        a = heap_caps_realloc(t->off, (size_t)nc * 8, MALLOC_CAP_SPIRAM);
        if (!a) return false;
        t->off = a;
        t->cap = nc;
    }
    if (key) {
        if (!grow32(&t->keys, &t->kcap, t->nkeys + 1)) return false;
        t->keys[t->nkeys++] = t->n + 1;
    }
    t->size[t->n] = size;
    t->off[t->n] = off;
    t->pts[t->n] = pts;
    t->n++;
    return true;
}

/* The next NAL unit at or after *pos: its payload (start code and trailing zeros left out) */
static bool next_nal(const uint8_t *b, size_t len, size_t *pos, const uint8_t **nal, size_t *nal_len)
{
    size_t i = *pos;
    while (i + 3 <= len && !(b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1)) i++;
    if (i + 3 > len) return false;
    size_t s = i + 3, e = s;
    while (e + 3 <= len && !(b[e] == 0 && b[e + 1] == 0 && b[e + 2] == 1)) e++;
    if (e + 3 > len) e = len;
    *pos = e;
    while (e > s && b[e - 1] == 0) e--;
    *nal = b + s;
    *nal_len = e - s;
    return e > s;
}

static void keep(uint8_t **dst, uint16_t *dst_len, const uint8_t *src, size_t len)
{
    if (*dst || len > 512) return;
    *dst = malloc(len);
    if (*dst) {
        memcpy(*dst, src, len);
        *dst_len = (uint16_t)len;
    }
}

int lx_mp4_video(lx_mp4_t *m, const uint8_t *b, size_t len, int64_t time_us, bool key)
{
    if (m->err) return LX_MP4_ERR;
    if (m->t0 < 0 && !key) return LX_MP4_FULL;          /* the file starts with a keyframe */
    size_t total = 0, pos = 0, nl;
    const uint8_t *nal;
    while (next_nal(b, len, &pos, &nal, &nl)) {
        int type = nal[0] & 0x1F;
        if (type == 7) keep(&m->sps, &m->sps_len, nal, nl);
        else if (type == 8) keep(&m->pps, &m->pps_len, nal, nl);
        else if (type != 9) total += 4 + nl;
    }
    if (!total) return LX_MP4_OK;
    xSemaphoreTake(m->mu, portMAX_DELAY);
    if (!room(m, total)) {
        xSemaphoreGive(m->mu);
        return LX_MP4_FULL;
    }
    if (m->t0 < 0) m->t0 = time_us;
    uint32_t pts = (uint32_t)((time_us - m->t0) * 9 / 100);
    if (!add_sample(&m->v, (uint32_t)total, DATA_START + m->data, pts, key)) {
        m->err = PAPP_E_NOMEM;
        xSemaphoreGive(m->mu);
        return LX_MP4_ERR;
    }
    pos = 0;
    while (next_nal(b, len, &pos, &nal, &nl)) {
        int type = nal[0] & 0x1F;
        if (type == 7 || type == 8 || type == 9) continue;
        uint8_t l[4];
        be32(l, (uint32_t)nl);
        put(m, l, 4);
        put(m, nal, nl);
    }
    xSemaphoreGive(m->mu);
    return LX_MP4_OK;
}

int lx_mp4_audio_init(lx_mp4_t *m, int rate, int channels, uint32_t bitrate)
{
    if (rate <= 0 || rate > 65535 || channels < 1 || channels > 2) return PAPP_E_ARG;
    m->a_rate = rate;
    m->a_ch = channels;
    m->a_bitrate = bitrate;
    return PAPP_E_OK;
}

int lx_mp4_audio(lx_mp4_t *m, const uint8_t *aac, size_t len, int64_t time_us)
{
    if (m->err) return LX_MP4_ERR;
    if (!m->a_rate || !len) return LX_MP4_OK;
    xSemaphoreTake(m->mu, portMAX_DELAY);
    int r = LX_MP4_OK;
    if (m->t0 < 0 || (m->a.n == 0 && time_us < m->t0) || !room(m, len)) r = LX_MP4_FULL;
    else {
        if (m->a.n == 0) m->a_lead_us = time_us - m->t0;
        if (!add_sample(&m->a, (uint32_t)len, DATA_START + m->data, m->a.n * 1024, false)) {
            m->err = PAPP_E_NOMEM;
            r = LX_MP4_ERR;
        } else {
            put(m, aac, len);
            if (len > m->a_max) m->a_max = (uint32_t)len;
        }
    }
    xSemaphoreGive(m->mu);
    return r;
}

uint32_t lx_mp4_audio_frames(const lx_mp4_t *m) { return m->a.n; }

int lx_mp4_error(const lx_mp4_t *m) { return m->err; }
uint64_t lx_mp4_bytes(const lx_mp4_t *m) { return DATA_START + m->data; }
uint32_t lx_mp4_frames(const lx_mp4_t *m) { return m->v.n; }
uint32_t lx_mp4_ms(const lx_mp4_t *m)
{
    return m->v.n ? m->v.pts[m->v.n - 1] / (VIDEO_SCALE / 1000) : 0;
}

/* ── moov ──────────────────────────────────────────────────────────────── */

typedef struct {
    uint8_t *p;
    size_t n, cap;
    size_t stack[12];
    int depth;
    bool fail;
} buf_t;

static void need(buf_t *b, size_t n)
{
    if (b->n + n <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2 : 64 * 1024;
    while (nc < b->n + n) nc *= 2;
    uint8_t *p = heap_caps_aligned_alloc(64, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!p) {
        b->fail = true;
        return;
    }
    if (b->p) memcpy(p, b->p, b->n);
    heap_caps_free(b->p);
    b->p = p;
    b->cap = nc;
}
static void u8(buf_t *b, uint8_t v) { need(b, 1); if (!b->fail) b->p[b->n++] = v; }
static void u16(buf_t *b, uint16_t v) { u8(b, v >> 8); u8(b, v); }
static void u32(buf_t *b, uint32_t v) { u16(b, v >> 16); u16(b, v); }
static void u64(buf_t *b, uint64_t v) { u32(b, v >> 32); u32(b, (uint32_t)v); }
static void bytes(buf_t *b, const void *p, size_t n)
{
    need(b, n);
    if (!b->fail) { memcpy(b->p + b->n, p, n); b->n += n; }
}
static void zeros(buf_t *b, size_t n) { while (n--) u8(b, 0); }
static void open_box(buf_t *b, const char *type)
{
    b->stack[b->depth++] = b->n;
    u32(b, 0);
    bytes(b, type, 4);
}
static void full_box(buf_t *b, const char *type, uint8_t ver, uint32_t flags)
{
    open_box(b, type);
    u32(b, (uint32_t)ver << 24 | flags);
}
static void close_box(buf_t *b)
{
    size_t at = b->stack[--b->depth];
    if (!b->fail) be32(b->p + at, (uint32_t)(b->n - at));
}
static void matrix(buf_t *b)
{
    static const uint32_t m[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000 };
    for (int i = 0; i < 9; i++) u32(b, m[i]);
}

static uint32_t delta(const track_t *t, uint32_t i)
{
    if (i + 1 < t->n) return t->pts[i + 1] - t->pts[i];
    return t->n > 1 ? (t->pts[t->n - 1] - t->pts[0]) / (t->n - 1) : VIDEO_SCALE / 30;
}

/* stts / stss / stsc / stsz / stco: every sample its own chunk */
static void sample_tables(buf_t *b, const track_t *t, bool co64)
{
    full_box(b, "stts", 0, 0);
    size_t count_at = b->n;
    u32(b, 0);
    uint32_t runs = 0;
    for (uint32_t i = 0; i < t->n;) {
        uint32_t d = delta(t, i), j = i + 1;
        while (j < t->n && delta(t, j) == d) j++;
        u32(b, j - i); u32(b, d);
        runs++;
        i = j;
    }
    if (!b->fail) be32(b->p + count_at, runs);
    close_box(b);
    if (t->nkeys) {                      /* none = every sample is a sync sample (audio) */
        full_box(b, "stss", 0, 0);
        u32(b, t->nkeys);
        for (uint32_t i = 0; i < t->nkeys; i++) u32(b, t->keys[i]);
        close_box(b);
    }
    full_box(b, "stsc", 0, 0);
    u32(b, 1); u32(b, 1); u32(b, 1); u32(b, 1);
    close_box(b);
    full_box(b, "stsz", 0, 0);
    u32(b, 0); u32(b, t->n);
    for (uint32_t i = 0; i < t->n; i++) u32(b, t->size[i]);
    close_box(b);
    full_box(b, co64 ? "co64" : "stco", 0, 0);
    u32(b, t->n);
    for (uint32_t i = 0; i < t->n; i++) {
        if (co64) u64(b, t->off[i]);
        else u32(b, (uint32_t)t->off[i]);
    }
    close_box(b);
}

static void dinf(buf_t *b)
{
    open_box(b, "dinf");
    full_box(b, "dref", 0, 0);
    u32(b, 1);
    full_box(b, "url ", 0, 1);
    close_box(b);
    close_box(b);
    close_box(b);
}

/* An MPEG-4 descriptor header (the lengths here are all < 128) */
static void desc(buf_t *b, uint8_t tag, uint8_t len) { u8(b, tag); u8(b, len); }

static void audio_trak(buf_t *b, lx_mp4_t *m, uint32_t lead_ms, uint32_t dur_ms, uint32_t dur, bool co64)
{
    static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    int fi = 3;
    for (int i = 0; i < 13; i++) if (rates[i] == m->a_rate) fi = i;
    open_box(b, "trak");
    full_box(b, "tkhd", 0, 3);
    u32(b, 0); u32(b, 0); u32(b, 2); u32(b, 0); u32(b, lead_ms + dur_ms);
    zeros(b, 8); u16(b, 0); u16(b, 1); u16(b, 0x0100); u16(b, 0);
    matrix(b);
    u32(b, 0); u32(b, 0);
    close_box(b);
    if (lead_ms) {                       /* nothing for lead_ms, then the track from its start */
        open_box(b, "edts");
        full_box(b, "elst", 0, 0);
        u32(b, 2);
        u32(b, lead_ms); u32(b, 0xFFFFFFFF); u32(b, 0x00010000);
        u32(b, dur_ms); u32(b, 0); u32(b, 0x00010000);
        close_box(b);
        close_box(b);
    }
    open_box(b, "mdia");
    full_box(b, "mdhd", 0, 0);
    u32(b, 0); u32(b, 0); u32(b, (uint32_t)m->a_rate); u32(b, dur); u16(b, 0x55C4); u16(b, 0);
    close_box(b);
    full_box(b, "hdlr", 0, 0);
    u32(b, 0); bytes(b, "soun", 4); zeros(b, 12); bytes(b, "SoundHandler", 13);
    close_box(b);
    open_box(b, "minf");
    full_box(b, "smhd", 0, 0);
    u32(b, 0);
    close_box(b);
    dinf(b);
    open_box(b, "stbl");
    full_box(b, "stsd", 0, 0);
    u32(b, 1);
    open_box(b, "mp4a");
    zeros(b, 6); u16(b, 1); zeros(b, 8);
    u16(b, (uint16_t)m->a_ch); u16(b, 16); u16(b, 0); u16(b, 0);
    u32(b, (uint32_t)m->a_rate << 16);
    full_box(b, "esds", 0, 0);
    desc(b, 0x03, 25);                   /* ES_Descriptor: id 0, no flags */
    u16(b, 0); u8(b, 0);
    desc(b, 0x04, 17);                   /* DecoderConfigDescriptor: MPEG-4 audio, audio stream */
    u8(b, 0x40); u8(b, 0x15);
    u8(b, (uint8_t)(m->a_max >> 16)); u16(b, (uint16_t)m->a_max);
    u32(b, m->a_bitrate); u32(b, m->a_bitrate);
    desc(b, 0x05, 2);                    /* AudioSpecificConfig: AAC-LC, rate index, channels */
    u16(b, (uint16_t)(2 << 11 | fi << 7 | m->a_ch << 3));
    desc(b, 0x06, 1);                    /* SLConfigDescriptor */
    u8(b, 2);
    close_box(b);   /* esds */
    close_box(b);   /* mp4a */
    close_box(b);   /* stsd */
    sample_tables(b, &m->a, co64);
    close_box(b);   /* stbl */
    close_box(b);   /* minf */
    close_box(b);   /* mdia */
    close_box(b);   /* trak */
}

static void video_trak(buf_t *b, lx_mp4_t *m, uint32_t dur_ms, uint32_t dur, bool co64)
{
    track_t *t = &m->v;
    open_box(b, "trak");
    full_box(b, "tkhd", 0, 3);
    u32(b, 0); u32(b, 0); u32(b, 1); u32(b, 0); u32(b, dur_ms);
    zeros(b, 8); u16(b, 0); u16(b, 0); u16(b, 0); u16(b, 0);
    matrix(b);
    u32(b, (uint32_t)m->w << 16); u32(b, (uint32_t)m->h << 16);
    close_box(b);
    open_box(b, "mdia");
    full_box(b, "mdhd", 0, 0);
    u32(b, 0); u32(b, 0); u32(b, VIDEO_SCALE); u32(b, dur); u16(b, 0x55C4); u16(b, 0);
    close_box(b);
    full_box(b, "hdlr", 0, 0);
    u32(b, 0); bytes(b, "vide", 4); zeros(b, 12); bytes(b, "VideoHandler", 13);
    close_box(b);
    open_box(b, "minf");
    full_box(b, "vmhd", 0, 1);
    zeros(b, 8);
    close_box(b);
    dinf(b);
    open_box(b, "stbl");
    full_box(b, "stsd", 0, 0);
    u32(b, 1);
    open_box(b, "avc1");
    zeros(b, 6); u16(b, 1); zeros(b, 16);
    u16(b, (uint16_t)m->w); u16(b, (uint16_t)m->h);
    u32(b, 0x00480000); u32(b, 0x00480000); u32(b, 0); u16(b, 1);
    zeros(b, 32); u16(b, 0x18); u16(b, 0xFFFF);
    open_box(b, "avcC");
    u8(b, 1);
    u8(b, m->sps_len > 3 ? m->sps[1] : 66);
    u8(b, m->sps_len > 3 ? m->sps[2] : 0);
    u8(b, m->sps_len > 3 ? m->sps[3] : 31);
    u8(b, 0xFF);
    u8(b, 0xE1);
    u16(b, m->sps_len); bytes(b, m->sps, m->sps_len);
    u8(b, 1);
    u16(b, m->pps_len); bytes(b, m->pps, m->pps_len);
    close_box(b);
    close_box(b);
    close_box(b);
    sample_tables(b, t, co64);
    close_box(b);   /* stbl */
    close_box(b);   /* minf */
    close_box(b);   /* mdia */
    close_box(b);   /* trak */
}

int lx_mp4_close(lx_mp4_t *m)
{
    if (!m) return PAPP_E_ARG;
    /* the last block, padded with zeros to 4 KB: moov then starts on a sector too */
    uint32_t pad = (uint32_t)((DATA_START - (m->data % DATA_START)) % DATA_START);
    if (pad && m->cur < 0 && room(m, pad)) {
        int idx;
        xQueueReceive(m->free_q, &idx, portMAX_DELAY);
        m->cur = idx;
        m->fill = 0;
    }
    if (m->cur >= 0) {
        if (pad <= BLOCK - m->fill) {
            memset(m->pool + (size_t)m->cur * BLOCK + m->fill, 0, pad);
            m->fill += pad;
            m->data += pad;
        }
        push_block(m, m->fill);
    }
    uint32_t fin = 0xFF;
    xQueueSend(m->full_q, &fin, portMAX_DELAY);
    xSemaphoreTake(m->done, portMAX_DELAY);

    int r = m->err;
    uint64_t end = DATA_START + m->data;
    if (!r && m->v.n && m->sps && m->pps) {
        uint8_t sz[8];
        be32(sz, (uint32_t)((end - MDAT_HDR) >> 32));
        be32(sz + 4, (uint32_t)(end - MDAT_HDR));
        if (fseek(m->f, MDAT_HDR + 8, SEEK_SET) != 0 || fwrite(sz, 1, 8, m->f) != 8 || fseek(m->f, 0, SEEK_END) != 0)
            r = PAPP_E_IO;
        uint32_t dur = m->v.pts[m->v.n - 1] - m->v.pts[0] + delta(&m->v, m->v.n - 1);
        uint32_t dur_ms = (uint32_t)((uint64_t)dur * 1000 / VIDEO_SCALE);
        uint32_t a_dur = m->a.n * 1024, a_ms = 0, lead_ms = 0, total_ms = dur_ms;
        if (m->a.n) {
            a_ms = (uint32_t)((uint64_t)a_dur * 1000 / m->a_rate);
            lead_ms = m->a_lead_us > 0 ? (uint32_t)(m->a_lead_us / 1000) : 0;
            if (lead_ms + a_ms > total_ms) total_ms = lead_ms + a_ms;
        }
        buf_t b = { 0 };
        open_box(&b, "moov");
        full_box(&b, "mvhd", 0, 0);
        u32(&b, 0); u32(&b, 0); u32(&b, 1000); u32(&b, total_ms);
        u32(&b, 0x00010000); u16(&b, 0x0100); zeros(&b, 10);
        matrix(&b);
        zeros(&b, 24);
        u32(&b, m->a.n ? 3 : 2);
        close_box(&b);
        video_trak(&b, m, dur_ms, dur, end > 0xFFFFFFFFull);
        if (m->a.n) audio_trak(&b, m, lead_ms, a_ms, a_dur, end > 0xFFFFFFFFull);
        close_box(&b);
        if (b.fail) r = PAPP_E_NOMEM;
        else if (!r && fwrite(b.p, 1, b.n, m->f) != b.n) r = PAPP_E_IO;
        heap_caps_free(b.p);
        ESP_LOGI(TAG, "closed: %u frames, %u ms, %u AAC frames from %u ms, %llu bytes; %u writes, %lld ms writing (longest %lld ms)",
                 (unsigned)m->v.n, (unsigned)dur_ms, (unsigned)m->a.n, (unsigned)lead_ms, (unsigned long long)(end + b.n), (unsigned)m->writes,
                 m->write_us / 1000, m->write_max_us / 1000);
    } else if (!r) {
        ESP_LOGW(TAG, "closed with no video");
    }
    if (fclose(m->f) != 0 && !r) r = PAPP_E_IO;
    free_mp4(m);
    return r;
}
