/*
 * codec_test: the CODC decoders on test media in /sd/codec_test (made by make_media.py, transcode.ps1 and
 * mp4_to_packets.py: see README in this folder): tone.mp3, tone.adts, tone.aac.pkt = 10 s of stereo
 * 44.1 kHz, 440 Hz in even seconds and 660 Hz in odd ones; test.h264 / test.h264.pkt = 10 s of 640x360
 * at 25 fps (a yellow square moving right on dark blue).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "papp/papp.h"
#include "dec_tests.h"

#define DIR "/sd/codec_test/"

static int *s_fails, *s_tests;

static void result(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void result(bool ok, const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    (*s_tests)++;
    if (!ok) (*s_fails)++;
    papp_log("%s %s\n", ok ? "ok  " : "FAIL", line);
}

static uint8_t *load(const char *name, size_t *len)
{
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = papp_alloc(n > 0 ? n : 1, PAPP_MEM_LARGE, 4);
    if (b && fread(b, 1, n, f) != (size_t)n) { papp_free(b); b = NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

/* .pkt files (mp4_to_packets.py) */
typedef struct { const uint8_t *data; uint32_t len; int64_t pts; uint8_t key; } pkt_t;
typedef struct { uint8_t *buf; size_t len, pos; uint32_t codec, timescale, extra_len; const uint8_t *extra; } pktf_t;

static bool pkt_open(pktf_t *p, const char *name)
{
    memset(p, 0, sizeof(*p));
    p->buf = load(name, &p->len);
    if (!p->buf || p->len < 16 || memcmp(p->buf, "PKT1", 4)) return false;
    memcpy(&p->codec, p->buf + 4, 4);
    memcpy(&p->timescale, p->buf + 8, 4);
    memcpy(&p->extra_len, p->buf + 12, 4);
    p->extra = p->buf + 16;
    p->pos = 16 + p->extra_len;
    return true;
}

static bool pkt_next(pktf_t *p, pkt_t *k)
{
    if (p->pos + 16 > p->len) return false;
    memcpy(&k->len, p->buf + p->pos, 4);
    memcpy(&k->pts, p->buf + p->pos + 4, 8);
    k->key = p->buf[p->pos + 12];
    k->data = p->buf + p->pos + 16;
    p->pos += 16 + k->len;
    return p->pos <= p->len;
}

/* -- Audio -- */

typedef struct {
    int64_t samples;
    uint32_t rate;
    int channels;
    int crossings[10];               /* sign changes of the left channel in each second */
    int16_t last;
    int64_t first_pts;
    int pts_count;
} audio_stats_t;

static void audio_feed(audio_stats_t *st, const int16_t *pcm, int n, const papp_dec_audio_t *info)
{
    if (!st->rate) { st->rate = info->rate; st->channels = info->channels; }
    if (info->pts != PAPP_PTS_NONE) { if (!st->pts_count) st->first_pts = info->pts; st->pts_count++; }
    for (int i = 0; i < n; i++) {
        int16_t v = pcm[i * info->channels];
        int sec = (int)((st->samples + i) / (info->rate ? info->rate : 44100));
        if (v > -1000 && v < 1000) continue;     /* hysteresis: only loud samples count */
        if (sec < 10 && st->last && (v > 0) != (st->last > 0)) st->crossings[sec]++;
        st->last = v;
    }
    st->samples += n;
}

static void audio_check(const char *name, const audio_stats_t *st, int64_t us)
{
    bool rate_ok = st->rate == 44100 && st->channels == 2;
    /* encoders add some silence at the start and the end: +- 0.1 s */
    bool len_ok = st->samples > 44100 * 99 / 10 && st->samples < 44100 * 103 / 10;
    bool tone_ok = true;
    for (int s = 1; s < 9; s++) {            /* 440 Hz = 880 crossings a second, 660 Hz = 1320 */
        int want = s & 1 ? 1320 : 880;
        if (st->crossings[s] < want * 95 / 100 || st->crossings[s] > want * 105 / 100) tone_ok = false;
    }
    result(rate_ok && len_ok && tone_ok, "%s: %lu Hz x%d, %.2f s, tone %d/%d Hz, decoded in %lld ms (%.1f%% of a core)",
           name, (unsigned long)st->rate, st->channels, st->samples / 44100.0, st->crossings[2] / 2,
           st->crossings[3] / 2, us / 1000, us / 100000.0);
}

static int16_t s_pcm[PAPP_DEC_AUDIO_MAX * 2];

static int drain_audio(const papp_if_codc_t *c, papp_dec_t *d, audio_stats_t *st, int64_t *us)
{
    for (;;) {
        papp_dec_audio_t info;
        int64_t t0 = papp_time_us();
        int n = c->receive_audio(d, s_pcm, PAPP_DEC_AUDIO_MAX, &info);
        *us += papp_time_us() - t0;
        if (n <= 0) return n;
        audio_feed(st, s_pcm, n, &info);
    }
}

/* A byte stream (MP3, ADTS) sent in pieces of odd sizes, as a file reader would */
static void audio_stream(const papp_if_codc_t *c, int codec, const char *file, const char *name)
{
    size_t len;
    uint8_t *b = load(file, &len);
    if (!b) { papp_log("SKIP %s: no %s\n", name, file); return; }
    papp_dec_cfg_t cfg = { .codec = codec };
    papp_dec_t *d = NULL;
    int r = c->open(&cfg, &d);
    if (r != PAPP_E_OK) { result(false, "%s: open %d", name, r); papp_free(b); return; }
    audio_stats_t st = { 0 };
    int64_t us = 0;
    static const int sizes[] = { 1000, 1, 4096, 333, 7000, 17 };
    size_t pos = 0;
    int k = 0, bad = 0;
    while (pos < len) {
        size_t n = sizes[k++ % 6];
        if (n > len - pos) n = len - pos;
        int64_t t0 = papp_time_us();
        r = c->send(d, b + pos, n, (int64_t)pos);
        us += papp_time_us() - t0;
        if (r == PAPP_E_LIMIT) {                  /* output waiting */
            if (drain_audio(c, d, &st, &us) < 0) bad++;
            continue;
        }
        if (r != PAPP_E_OK) bad++;
        pos += n;
        if (drain_audio(c, d, &st, &us) < 0) bad++;
    }
    c->send(d, NULL, 0, 0);
    r = drain_audio(c, d, &st, &us);
    c->close(d);
    papp_free(b);
    if (bad || r != PAPP_E_EOF) result(false, "%s: %d errors, end %d", name, bad, r);
    else audio_check(name, &st, us);
}

/* Raw AAC frames from an MP4 with the AudioSpecificConfig */
static void audio_packets(const papp_if_codc_t *c, const char *file, const char *name)
{
    pktf_t pf;
    if (!pkt_open(&pf, file)) { papp_log("SKIP %s: no %s\n", name, file); papp_free(pf.buf); return; }
    papp_dec_cfg_t cfg = { .codec = (uint8_t)pf.codec, .extra = pf.extra, .extra_len = pf.extra_len };
    papp_dec_t *d = NULL;
    int r = c->open(&cfg, &d);
    if (r != PAPP_E_OK) { result(false, "%s: open %d", name, r); papp_free(pf.buf); return; }
    audio_stats_t st = { 0 };
    int64_t us = 0;
    int bad = 0, pts_bad = 0;
    pkt_t k;
    while (pkt_next(&pf, &k)) {
        int64_t t0 = papp_time_us();
        r = c->send(d, k.data, k.len, k.pts);
        us += papp_time_us() - t0;
        if (r != PAPP_E_OK) { bad++; continue; }
        int before = st.pts_count;
        if (drain_audio(c, d, &st, &us) < 0) bad++;
        if (st.pts_count > before && st.pts_count == 1 && st.first_pts != k.pts) pts_bad++;
    }
    c->send(d, NULL, 0, 0);
    r = drain_audio(c, d, &st, &us);
    c->close(d);
    papp_free(pf.buf);
    if (bad || pts_bad || r != PAPP_E_EOF) result(false, "%s: %d errors, %d pts wrong, end %d", name, bad, pts_bad, r);
    else audio_check(name, &st, us);
}

/* -- Video -- */

typedef struct {
    int frames, keyframes, bad_size;
    int64_t last_pts;
    int pts_order_bad;
    int square_bad;                  /* frames whose yellow square is not where it should be */
    uint16_t w, h;
} video_stats_t;

/* The square (make_media.py): x = (k * 8) % 720 - 80 .. + 80, y 140..220, yellow on dark blue. Y of the
 * yellow ~ 175, of the blue ~ 30: look along line 180 for where it is bright. */
static void video_feed(video_stats_t *st, const papp_dec_frame_t *f, int k)
{
    if (!st->frames) { st->w = f->w; st->h = f->h; }
    if (f->w != 640 || f->h != 360) st->bad_size++;
    st->frames++;
    if (f->keyframe) st->keyframes++;
    if (st->frames > 1 && f->pts <= st->last_pts) st->pts_order_bad++;
    st->last_pts = f->pts;
    int x0 = (k * 8) % 720 - 80, x1 = x0 + 80;
    const uint8_t *row = f->y + (size_t)180 * f->stride_y;
    int wrong = 0;
    for (int x = 4; x < 636; x += 8) {
        bool inside = x > x0 + 4 && x < x1 - 4, outside = x < x0 - 4 || x > x1 + 4;
        if ((inside && row[x] < 120) || (outside && row[x] > 80)) wrong++;
    }
    if (wrong > 2) st->square_bad++;
}


static int drain_video(const papp_if_codc_t *c, papp_dec_t *d, video_stats_t *st, int64_t *us,
                       int64_t ts_per_frame, papp_surface_t *s)
{
    for (;;) {
        papp_dec_frame_t f;
        int64_t t0 = papp_time_us();
        int r = c->receive_frame(d, &f);
        *us += papp_time_us() - t0;
        if (r != 1) return r;
        video_feed(st, &f, (int)(f.pts / ts_per_frame));
        if (s && (st->frames % 25) == 0) {
            papp_yuv_t y = { .y = f.y, .u = f.u, .v = f.v, .w = f.w, .h = f.h, .stride_y = f.stride_y,
                             .stride_uv = f.stride_uv, .dx = 80, .dy = 60, .flags = f.yuv_flags };
            if (papp_disp_blit_yuv(s, &y) == PAPP_E_OK) papp_disp_present(s);
        }
    }
}

static void video_check(const char *name, const video_stats_t *st, int64_t us, int frames)
{
    bool ok = st->frames == frames && !st->bad_size && !st->pts_order_bad && st->square_bad <= frames / 50 &&
              st->keyframes >= 1;
    result(ok, "%s: %d frames (%d key) %ux%u, %d misplaced, %d out of order, %lld ms = %.1f fps",
           name, st->frames, st->keyframes, st->w, st->h, st->square_bad, st->pts_order_bad, us / 1000,
           us ? st->frames * 1e6 / us : 0.0);
}

static void video_packets(const papp_if_codc_t *c, const char *file, int cores, papp_surface_t *s)
{
    char name[48];
    snprintf(name, sizeof(name), "h264 mp4 packets, %d core%s", cores, cores == 1 ? "" : "s");
    pktf_t pf;
    if (!pkt_open(&pf, file)) { papp_log("SKIP %s: no %s\n", name, file); papp_free(pf.buf); return; }
    papp_dec_cfg_t cfg = { .codec = PAPP_CODEC_H264, .cores = (uint8_t)cores, .prio = PAPP_PRIO_NORMAL,
                           .extra = pf.extra, .extra_len = pf.extra_len };
    papp_dec_t *d = NULL;
    int64_t t0 = papp_time_us();
    int r = c->open(&cfg, &d);
    int64_t open_us = papp_time_us() - t0;
    if (r != PAPP_E_OK) { result(false, "%s: open %d", name, r); papp_free(pf.buf); return; }
    papp_log("     %s: open %lld ms\n", name, open_us / 1000);
    video_stats_t st = { 0 };
    int64_t us = 0;
    int bad = 0, n = 0;
    pkt_t k;
    int64_t tpf = pf.timescale / 25;
    while (pkt_next(&pf, &k)) {
        n++;
        for (;;) {
            t0 = papp_time_us();
            r = c->send(d, k.data, k.len, k.pts);
            us += papp_time_us() - t0;
            if (r != PAPP_E_LIMIT) break;
            if (drain_video(c, d, &st, &us, tpf, s) < 0) { bad++; break; }
        }
        if (r != PAPP_E_OK) bad++;
        if (drain_video(c, d, &st, &us, tpf, s) < 0) bad++;
    }
    c->send(d, NULL, 0, 0);
    r = drain_video(c, d, &st, &us, tpf, s);
    c->close(d);
    papp_free(pf.buf);
    if (bad || r != PAPP_E_EOF) result(false, "%s: %d errors, end %d, %d frames", name, bad, r, st.frames);
    else video_check(name, &st, us, n);
}

/* Annex B, in pieces of any size (pts = byte offset: only their order is checked, and B-frames reorder) */
static void video_annexb(const papp_if_codc_t *c, const char *file, papp_surface_t *s)
{
    const char *name = "h264 annex b stream, 2 cores";
    size_t len;
    uint8_t *b = load(file, &len);
    if (!b) { papp_log("SKIP %s: no %s\n", name, file); return; }
    papp_dec_cfg_t cfg = { .codec = PAPP_CODEC_H264, .cores = 2 };
    papp_dec_t *d = NULL;
    int r = c->open(&cfg, &d);
    if (r != PAPP_E_OK) { result(false, "%s: open %d", name, r); papp_free(b); return; }
    int frames = 0, bad = 0;
    size_t pos = 0;
    int64_t us = 0;
    while (pos < len) {
        size_t n = len - pos < 5000 ? len - pos : 5000;
        r = c->send(d, b + pos, n, 0);
        if (r == PAPP_E_LIMIT) {
            papp_dec_frame_t f;
            while (c->receive_frame(d, &f) == 1) frames++;
            continue;
        }
        if (r != PAPP_E_OK) bad++;
        pos += n;
        papp_dec_frame_t f;
        int64_t t0 = papp_time_us();
        while (c->receive_frame(d, &f) == 1) frames++;
        us += papp_time_us() - t0;
    }
    c->send(d, NULL, 0, 0);
    papp_dec_frame_t f;
    while ((r = c->receive_frame(d, &f)) == 1) frames++;
    c->close(d);
    papp_free(b);
    result(!bad && r == PAPP_E_EOF && frames == 250, "%s: %d frames, %d errors, end %d", name, frames, bad, r);
}

/* The test module apps/codecs/dummy in h264.papp's place: one grey 64x32 frame per packet */
static bool dummy_module(const papp_if_codc_t *c)
{
    papp_dec_cfg_t cfg = { .codec = PAPP_CODEC_H264 };
    papp_dec_t *d = NULL;
    int64_t t0 = papp_time_us();
    int r = c->open(&cfg, &d);
    papp_codec_info_t ci;
    c->codec_info(PAPP_CODEC_H264, &ci);
    if (strncmp(ci.name, "dummy", 5)) {
        if (d) c->close(d);
        return false;
    }
    if (r != PAPP_E_OK) { result(false, "dummy module: open %d", r); return true; }
    papp_log("     dummy module loaded and opened in %lld ms\n",(papp_time_us() - t0) / 1000);
    int good = 0, limit_ok = 0;
    for (int i = 0; i < 5; i++) {
        uint8_t v = (uint8_t)(50 + i * 30);
        if (c->send(d, &v, 1, 1000 + i) != PAPP_E_OK) break;
        if (c->send(d, &v, 1, 1000 + i) == PAPP_E_LIMIT) limit_ok++;
        papp_dec_frame_t f;
        if (c->receive_frame(d, &f) == 1 && f.w == 64 && f.h == 32 && f.y[100] == v && f.pts == 1000 + i) good++;
        if (c->receive_frame(d, &f) != 0) good--;
    }
    c->send(d, NULL, 0, 0);
    papp_dec_frame_t f;
    r = c->receive_frame(d, &f);
    int16_t pcm[16];
    int ra = c->receive_audio(d, pcm, 8, NULL);
    c->close(d);
    result(good == 5 && limit_ok == 5 && r == PAPP_E_EOF && ra == PAPP_E_ARG,
           "dummy module: %d/5 frames, %d/5 LIMIT, end %d, audio on video %d", good, limit_ok, r, ra);
    /* several decoders of one module, and the slot limit */
    papp_dec_t *ds[9];
    int opened = 0;
    for (int i = 0; i < 9; i++) if (c->open(&cfg, &ds[i]) == PAPP_E_OK) opened++; else ds[i] = NULL;
    for (int i = 0; i < 9; i++) if (ds[i]) c->close(ds[i]);
    result(opened == 8, "dummy module: %d decoders open at once (8 allowed)", opened);
    return true;
}

/* -- Demuxer (CODC v2) -- */

/* Every packet of the tracks of one kind against a .pkt made from the same file on the PC
 * (mp4_to_packets.py): same bytes, keyframes, and pts (up to a constant: the PC tool ignores edit lists) */
static void demux_vs_pkt(const papp_if_codc_t *c, const char *file, const char *ref, int type, const char *name)
{
    pktf_t pf;
    if (!pkt_open(&pf, ref)) { papp_log("SKIP %s: no %s\n", name, ref); papp_free(pf.buf); return; }
    papp_demux_t *dm;
    papp_demux_info_t in;
    int r = c->demux_open(file, &dm, &in);
    if (r != PAPP_E_OK) { result(false, "%s: open %s: %d", name, file, r); papp_free(pf.buf); return; }
    int tr = type == PAPP_TRACK_VIDEO ? in.video : in.audio;
    if (tr < 0) { result(false, "%s: no track", name); c->demux_close(dm); papp_free(pf.buf); return; }
    const papp_demux_track_t *t = &in.track[tr];
    bool extra_ok = t->extra_len == pf.extra_len && !memcmp(t->extra, pf.extra, pf.extra_len);
    papp_demux_packet_t pk;
    pkt_t k;
    int n = 0, bad_data = 0, bad_key = 0, bad_pts = 0, missing = 0, keys = 0;
    int64_t diff = 0;
    int64_t t0 = papp_time_us(), bytes = 0;
    while ((r = c->demux_read(dm, 1u << tr, &pk)) == 1) {
        if (!pkt_next(&pf, &k)) { missing++; continue; }
        int64_t ref_us = k.pts * 1000000 / pf.timescale;
        if (!n) diff = pk.pts - ref_us;
        if (pk.len != k.len || memcmp(pk.data, k.data, k.len)) bad_data++;
        if (!pk.keyframe != !k.key) bad_key++;
        if (pk.pts - ref_us - diff > 1 || pk.pts - ref_us - diff < -1) bad_pts++;
        keys += pk.keyframe;
        bytes += pk.len;
        n++;
    }
    int64_t us = papp_time_us() - t0;
    bool all = !pkt_next(&pf, &k);
    result(r == PAPP_E_EOF && all && !missing && !bad_data && !bad_key && !bad_pts && extra_ok,
           "%s: %.4s %ux%u %u Hz x%u, %d packets (%d key), %.2f s, %u kbit/s, pts offset %lld us; "
           "%d data / %d key / %d pts differ, extra %s; read %.1f MB/s",
           name, t->fourcc, t->width, t->height, (unsigned)t->rate, t->channels, n, keys,
           t->duration_us / 1e6, (unsigned)(t->bitrate / 1000), diff, bad_data, bad_key, bad_pts,
           extra_ok ? "same" : "differs", us ? bytes / (double)us : 0.0);
    c->demux_close(dm);
    papp_free(pf.buf);
}

/* A whole audio file through the demuxer into its decoder: the 10 s tone */
static void demux_audio(const papp_if_codc_t *c, const char *file, int format, const char *name)
{
    papp_demux_t *dm;
    papp_demux_info_t in;
    int r = c->demux_open(file, &dm, &in);
    if (r != PAPP_E_OK) { papp_log("SKIP %s: open %s: %d\n", name, file, r); return; }
    if (in.format != format || in.audio < 0) {
        result(false, "%s: format %d, audio track %d", name, in.format, in.audio);
        c->demux_close(dm);
        return;
    }
    const papp_demux_track_t *t = &in.track[in.audio];
    papp_dec_cfg_t cfg = { .codec = t->codec, .extra = t->extra, .extra_len = t->extra_len };
    papp_dec_t *d = NULL;
    r = c->open(&cfg, &d);
    if (r != PAPP_E_OK) { result(false, "%s: decoder open %d", name, r); c->demux_close(dm); return; }
    audio_stats_t st = { 0 };
    int64_t us = 0, last_pts = -1;
    int bad = 0, order = 0, n = 0;
    papp_demux_packet_t pk;
    while ((r = c->demux_read(dm, 0, &pk)) == 1) {
        n++;
        if (pk.pts < last_pts) order++;
        last_pts = pk.pts;
        int s;
        while ((s = c->send(d, pk.data, pk.len, pk.pts)) == PAPP_E_LIMIT) drain_audio(c, d, &st, &us);
        if (s != PAPP_E_OK) bad++;
        if (drain_audio(c, d, &st, &us) < 0) bad++;
    }
    c->send(d, NULL, 0, 0);
    int e = drain_audio(c, d, &st, &us);
    c->close(d);
    /* the length the demuxer reports vs what decoded */
    int64_t got = st.samples * 1000000 / (st.rate ? st.rate : 1);
    int64_t err = t->duration_us - got;
    bool dur_ok = err < 150000 && err > -150000;
    papp_log("     %s: %.4s, %u packets, says %.3f s, decoded %.3f s, last pts %.3f s, tags \"%s\" / \"%s\"\n",
             name, t->fourcc, n, t->duration_us / 1e6, got / 1e6, last_pts / 1e6, in.title, in.artist);
    if (bad || order || r != PAPP_E_EOF || e != PAPP_E_EOF || !dur_ok)
        result(false, "%s: %d errors, %d out of order, end %d/%d, length off by %lld ms", name, bad, order, r, e, err / 1000);
    else
        audio_check(name, &st, us);

    /* seek to 5 s: lands near it */
    int64_t landed = -1;
    r = c->demux_seek(dm, 5000000, &landed);
    int rr = c->demux_read(dm, 0, &pk);
    result(r == PAPP_E_OK && rr == 1 && landed > 4800000 && landed <= 5000000 && pk.pts == landed,
           "%s: seek to 5 s landed at %.3f s, next packet at %.3f s", name, landed / 1e6, rr == 1 ? pk.pts / 1e6 : -1.0);
    c->demux_close(dm);
}

/* Seeking an MP4: lands on a video keyframe at or before the time, audio follows from there */
static void demux_seek_mp4(const papp_if_codc_t *c, const char *file, const char *name)
{
    papp_demux_t *dm;
    papp_demux_info_t in;
    if (c->demux_open(file, &dm, &in) != PAPP_E_OK) { papp_log("SKIP %s: no %s\n", name, file); return; }
    static const int64_t at[] = { 5000000, 1000, 9000000, 0, 999000000, 3333333 };
    for (int i = 0; i < 6; i++) {
        int64_t landed = -1;
        int r = c->demux_seek(dm, at[i], &landed);
        papp_demux_packet_t pk;
        int64_t vpts = -1, apts = -1;
        bool vkey = false;
        for (int k = 0; k < 40 && (vpts < 0 || (in.audio >= 0 && apts < 0)); k++) {
            if (c->demux_read(dm, 0, &pk) != 1) break;
            if (pk.track == in.video && vpts < 0) { vpts = pk.pts; vkey = pk.keyframe; }
            if (pk.track == in.audio && apts < 0) apts = pk.dts;
        }
        int64_t target = at[i] > in.duration_us ? in.duration_us : at[i];
        bool ok = r == PAPP_E_OK && landed <= target + 1 && landed >= 0;
        if (vpts >= 0) ok = ok && vkey && vpts == landed;
        if (apts >= 0) ok = ok && apts <= landed + 100000 && apts >= landed - 100000;
        result(ok, "%s: seek %.3f s -> landed %.3f s, video %.3f s (%s), audio %.3f s", name, at[i] / 1e6,
               landed / 1e6, vpts / 1e6, vkey ? "key" : "not key", apts / 1e6);
    }
    c->demux_close(dm);
}

/* A player's path: one demuxer feeding both decoders (H.264 on 2 cores + the audio one), packets in file
 * order. Every video packet gives one picture of the track's size, pictures come out in pts order, the audio
 * decodes to the track's length; then a seek + flush starts again on the keyframe it landed on */
typedef struct {
    int frames, keys, bad_size, order;
    int64_t last_pts, first_pts;
    uint16_t w, h;
} play_stats_t;

static int play_drain(const papp_if_codc_t *c, papp_dec_t *d, play_stats_t *st, const papp_demux_track_t *t,
                      papp_surface_t *s)
{
    papp_dec_frame_t f;
    int r;
    while ((r = c->receive_frame(d, &f)) == 1) {
        if (!st->frames) { st->w = f.w; st->h = f.h; st->first_pts = f.pts; }
        else if (f.pts <= st->last_pts) st->order++;
        if (f.w != t->width || f.h != t->height) st->bad_size++;
        st->last_pts = f.pts;
        st->keys += f.keyframe;
        st->frames++;
        if (s && (st->frames % 25) == 1) {
            papp_yuv_t y = { .y = f.y, .u = f.u, .v = f.v, .w = f.w, .h = f.h, .stride_y = f.stride_y,
                             .stride_uv = f.stride_uv, .dx = 0, .dy = 0, .flags = f.yuv_flags };
            if (papp_disp_blit_yuv(s, &y) == PAPP_E_OK) papp_disp_present(s);
        }
    }
    return r;
}

static int play_send(const papp_if_codc_t *c, papp_dec_t *d, const papp_demux_packet_t *pk, play_stats_t *st,
                     const papp_demux_track_t *t, papp_surface_t *s)
{
    int r;
    while ((r = c->send(d, pk->data, pk->len, pk->pts)) == PAPP_E_LIMIT)
        if (play_drain(c, d, st, t, s) < 0) return -1;
    if (r != PAPP_E_OK) return -1;
    return play_drain(c, d, st, t, s) < 0 ? -1 : 0;
}

static void demux_play(const papp_if_codc_t *c, const char *file, const char *name, papp_surface_t *s)
{
    papp_demux_t *dm;
    papp_demux_info_t in;
    int r = c->demux_open(file, &dm, &in);
    if (r != PAPP_E_OK) { papp_log("SKIP %s: open %s: %d\n", name, file, r); return; }
    if (in.video < 0) { result(false, "%s: no video track", name); c->demux_close(dm); return; }
    const papp_demux_track_t *vt = &in.track[in.video], *at = in.audio >= 0 ? &in.track[in.audio] : NULL;
    papp_dec_cfg_t vc = { .codec = vt->codec, .cores = 2, .prio = PAPP_PRIO_NORMAL, .extra = vt->extra,
                          .extra_len = vt->extra_len };
    papp_dec_t *vd = NULL, *ad = NULL;
    if ((r = c->open(&vc, &vd)) != PAPP_E_OK) { result(false, "%s: video decoder %d", name, r); c->demux_close(dm); return; }
    if (at) {
        papp_dec_cfg_t ac = { .codec = at->codec, .extra = at->extra, .extra_len = at->extra_len };
        if ((r = c->open(&ac, &ad)) != PAPP_E_OK) { result(false, "%s: audio decoder %d", name, r); goto out; }
    }
    papp_surface_t *surf = NULL;
    if (s) {
        papp_disp_info_t di;
        papp_disp_info(&di);
        if (vt->width <= di.width && vt->height <= di.height) surf = s;   /* drawn at 0,0, no scaling here */
    }
    play_stats_t st = { 0 };
    audio_stats_t as = { 0 };
    int64_t aus = 0;
    int bad = 0, vpk = 0;
    papp_demux_packet_t pk;
    int64_t t0 = papp_time_us();
    while ((r = c->demux_read(dm, 0, &pk)) == 1) {
        if (pk.track == in.video) { vpk++; if (play_send(c, vd, &pk, &st, vt, surf) < 0) bad++; }
        else if (ad && pk.track == in.audio) {
            int a;
            while ((a = c->send(ad, pk.data, pk.len, pk.pts)) == PAPP_E_LIMIT) drain_audio(c, ad, &as, &aus);
            if (a != PAPP_E_OK || drain_audio(c, ad, &as, &aus) < 0) bad++;
        }
    }
    c->send(vd, NULL, 0, 0);
    int ve = play_drain(c, vd, &st, vt, surf);
    int ae = PAPP_E_EOF;
    if (ad) { c->send(ad, NULL, 0, 0); ae = drain_audio(c, ad, &as, &aus); }
    int64_t us = papp_time_us() - t0;
    int64_t alen = as.rate ? as.samples * 1000000 / as.rate : 0;
    bool audio_ok = !at || (alen - at->duration_us < 150000 && at->duration_us - alen < 150000);
    result(r == PAPP_E_EOF && ve == PAPP_E_EOF && ae == PAPP_E_EOF && !bad && st.frames == vpk &&
           st.frames == (int)vt->packets && !st.bad_size && !st.order && st.keys >= 1 && audio_ok,
           "%s: %d of %d frames (%d key) %ux%u, %d wrong size, %d out of order, audio %.2f of %.2f s, "
           "%d errors; %.2f s of video in %.2f s = %.1f fps (%.2f fps in the file)",
           name, st.frames, (int)vt->packets, st.keys, st.w, st.h, st.bad_size, st.order, alen / 1e6,
           at ? at->duration_us / 1e6 : 0.0, bad, vt->duration_us / 1e6, us / 1e6,
           us ? st.frames * 1e6 / us : 0.0, vt->fps_x1000 / 1000.0);

    /* seek to the middle: flush, the first picture is the keyframe it landed on */
    int64_t landed = -1;
    r = c->demux_seek(dm, in.duration_us / 2, &landed);
    c->flush(vd);
    if (ad) c->flush(ad);
    play_stats_t s2 = { 0 };
    int n = 0;
    while (!s2.frames && n < 60 && c->demux_read(dm, 1u << in.video, &pk) == 1) {
        n++;
        if (play_send(c, vd, &pk, &s2, vt, NULL) < 0) bad++;
    }
    result(r == PAPP_E_OK && s2.frames && s2.first_pts == landed && s2.keys == 1 && !bad,
           "%s: seek to %.2f s, landed %.3f s, first picture %.3f s (%s) after %d packets", name,
           in.duration_us / 2e6, landed / 1e6, s2.frames ? s2.first_pts / 1e6 : -1.0, s2.keys ? "key" : "not key", n);
out:
    if (ad) c->close(ad);
    c->close(vd);
    c->demux_close(dm);
}

static void demux_errors(const papp_if_codc_t *c)
{
    papp_demux_t *dm[5];
    papp_demux_info_t in;
    result(c->demux_open(DIR "no_such_file.mp4", &dm[0], &in) == PAPP_E_ARG, "demux open of a missing file");
    result(c->demux_open(DIR "test.h264.pkt", &dm[0], &in) == PAPP_E_UNSUPPORTED, "demux open of a non-media file");
    int opened = 0, r = 0;
    for (int i = 0; i < 5; i++) {
        r = c->demux_open(DIR "tone.mp3", &dm[i], &in);
        if (r == PAPP_E_OK) opened++;
        else break;
    }
    result(opened == 4 && r == PAPP_E_LIMIT, "demux: 4 open, the 5th refused (%d)", r);
    for (int i = 0; i < opened; i++) c->demux_close(dm[i]);
    /* one left open on purpose: teardown closes it */
    c->demux_open(DIR "tone.mp3", &dm[0], &in);
}

static void demux_tests(const papp_if_codc_t *c)
{
    if (c->hdr.version < 2 || c->hdr.size < sizeof(papp_if_codc_t)) {
        papp_log("SKIP demux: this launcher has CODC v%d\n", c->hdr.version);
        return;
    }
    demux_errors(c);
    demux_vs_pkt(c, DIR "test.mp4", DIR "test.h264.pkt", PAPP_TRACK_VIDEO, "demux mp4 video (moov at the end)");
    demux_vs_pkt(c, DIR "test.mp4", DIR "test.aac.pkt", PAPP_TRACK_AUDIO, "demux mp4 audio");
    demux_vs_pkt(c, DIR "cam.mp4", DIR "cam.h264.pkt", PAPP_TRACK_VIDEO, "demux camera mp4 video");
    demux_audio(c, DIR "tone.m4a", PAPP_DEMUX_MP4, "demux m4a");
    demux_audio(c, DIR "tone.mp3", PAPP_DEMUX_MP3, "demux mp3");
    demux_audio(c, DIR "tone.adts", PAPP_DEMUX_ADTS, "demux adts");
    demux_seek_mp4(c, DIR "test.mp4", "demux seek mp4");
}

void dec_tests(const papp_if_codc_t *c, papp_surface_t *s, int *fails, int *tests)
{
    s_fails = fails;
    s_tests = tests;
    papp_codec_info_t ci;
    static const char *names[] = { "", "", "h264", "mp3", "aac" };
    for (int k = PAPP_CODEC_H264; k <= PAPP_CODEC_AAC; k++) {
        if (c->codec_info(k, &ci) != PAPP_E_OK) { result(false, "codec_info %s", names[k]); continue; }
        papp_log("     %s: %s%s%s, %s, max cores %d\n", names[k], ci.available ? "available" : "not available",
                 ci.hardware ? ", hardware" : "", ci.module ? ", module" : "", ci.name, ci.max_cores);
    }
    result(c->codec_info(1, &ci) == PAPP_E_ARG && c->codec_info(99, &ci) == PAPP_E_ARG, "codec_info of unknown codecs");
    papp_dec_cfg_t bad = { .codec = 99 };
    papp_dec_t *d;
    result(c->open(&bad, &d) == PAPP_E_UNSUPPORTED, "open of an unknown codec");

    audio_stream(c, PAPP_CODEC_MP3, DIR "tone.mp3", "mp3 stream");
    audio_stream(c, PAPP_CODEC_AAC, DIR "tone.adts", "aac adts stream");
    audio_packets(c, DIR "tone.aac.pkt", "aac mp4 packets");
    demux_tests(c);

    if (c->codec_info(PAPP_CODEC_H264, &ci) == PAPP_E_OK && ci.available) {
        if (dummy_module(c)) return;
        video_packets(c, DIR "test.h264.pkt", 1, NULL);
        video_packets(c, DIR "test.h264.pkt", 2, s);
        video_annexb(c, DIR "test.h264", NULL);
        if (c->hdr.version >= 2 && c->hdr.size >= sizeof(papp_if_codc_t)) {
            demux_play(c, DIR "test.mp4", "demux play mp4", s);
            demux_play(c, DIR "cam.mp4", "demux play camera mp4", s);
        }
    } else {
        papp_log("SKIP h264: no codec module (/sd/launcher/codecs/h264.papp)\n");
    }
}
