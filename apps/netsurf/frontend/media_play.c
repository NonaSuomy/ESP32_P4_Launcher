/*
 * Full-screen media player for NetSurf: MP4 (H.264 video, AAC or MP3 sound), M4A, MP3
 * and AAC (ADTS) from an http(s) URL.
 *
 * Packets are read in file order (an MP4's tracks are interleaved) from the streaming
 * source (media_net.c) and handed to the launcher's decoders (CODC: H.264 is the codec
 * module, MP3/AAC are built in). Sound goes into a FIFO that keeps the AUDI stream fed;
 * the clock is the sound the mixer has played (or the wall clock without sound), and a
 * decoded picture is scaled into the browser's surface (an app has one) with blit_yuv
 * when its time comes. A picture that is
 * late is not drawn (decoding goes on: every frame is needed for the next ones).
 *
 * Controls: tap = controls on/off; with the controls shown: tap = pause/play, the bar =
 * seek, the X box = close. Pad: A = pause/play, B = close, left/right = -/+10 s,
 * L1/R1 = -/+60 s. Keyboard: Space, Escape, arrows.
 *
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <papp/papp.h>

#include "utils/errors.h"
#include "utils/nsurl.h"
#include <libnsfb.h>
#include <libnsfb_event.h>

#include "netsurf/plotters.h"
#include "netsurf/plot_style.h"
#include "framebuffer/gui.h"
#include "framebuffer/fbtk.h"
#include "framebuffer/framebuffer.h"
#include "framebuffer/font.h"
#include "framebuffer/schedule.h"

#include "fetch_papp.h"
#include "media.h"

extern fbtk_widget_t *fbtk;
papp_surface_t *nsfb_papp_surface(void);
void nsfb_papp_input_reset(void);

#define US 1000000.0
#define FIFO_SECS 4
#define UI_MS 3500

enum { A_NONE, A_TOGGLE, A_CLOSE, A_SEEK_REL, A_SEEK_TO, A_UI };

struct player {
    const papp_if_codc_t *codc;
    msrc_t *src;
    volatile bool cancel;

    /* container */
    bool mp4;
    m4_file_t f;
    uint32_t vi, ai;                    /* next sample of each track */
    int raw_codec;                      /* MP3 / ADTS stream: PAPP_CODEC_* */
    uint64_t raw_start, raw_off, raw_sent;
    double raw_bps;                     /* bytes per second, estimated as it plays */
    double raw_secs;                    /* sound decoded since raw_start */
    double duration;

    /* decoders */
    papp_dec_t *vdec, *adec;
    bool veof_sent, aeof_sent, vdone, adone;
    uint8_t *pkt;
    size_t pktcap;
    bool pending;                       /* a video packet the decoder refused (LIMIT) */
    int vsent;                          /* video packets since the last picture */
    uint32_t pending_len;
    int64_t pending_pts;

    /* picture */
    papp_surface_t *surf;               /* the browser's (an app has one surface) */
    int sw, sh;
    uint16_t scale;
    int dx, dy, vw, vh;                 /* where the scaled video lies */
    bool ui_drawn, cleared;
    bool have_frame;
    papp_dec_frame_t fr;
    double fr_t, shown_t;
    bool shown_any;
    papp_dec_frame_t last;              /* for redraws while paused (decoder memory: valid while
                                           nothing is received) */
    bool have_last;

    /* sound */
    papp_audio_stream_t *aout;
    uint32_t arate;
    int ach;
    int16_t *pcm;
    int16_t *fifo;
    size_t fcap, fhead, fcount;         /* frames */
    double fifo_t;                      /* time of the FIFO's first frame (s), < 0 unknown */
    uint64_t played0;                   /* stream's played_frames when the clock started */
    double abase;                       /* time of the first frame after played0 */
    bool abase_set;

    /* clock */
    bool started, paused;
    int64_t wall0;
    double wall_base;
    double seek_to;                     /* < 0: none */

    /* controls */
    int64_t ui_until;
    bool touching;
    int tx, ty;
    int64_t wait_since;
    char msg[96];
    char title[96];                     /* the file's name, on the sound-only screen */
    /* the presenter thread: blits + presents a picture while the decoder makes the next one */
    papp_thread_t *pth;
    papp_sem_t *pgo, *pdone;
    volatile bool pquit;
    bool pbusy;
    papp_dec_frame_t pfr;
    uint8_t *apkt;                      /* audio read while a video packet waits (PAPP_E_LIMIT) */
    size_t apktcap;
    char note[96];                      /* why there is no picture */
};

/* ── screens on the browser's surface (connecting, errors) ── */

static void screen_text(const char *line1, const char *line2)
{
    struct redraw_context ctx = { .interactive = true, .background_images = true, .plot = &fb_plotters };
    papp_disp_info_t di;
    papp_disp_info(&di);
    int w = fbtk_get_width(fbtk), h = fbtk_get_height(fbtk);
    struct rect r = { 0, 0, w, h };
    plot_style_t bg = { .fill_type = PLOT_OP_TYPE_SOLID, .fill_colour = 0x181818 };
    ctx.plot->clip(&ctx, &r);
    ctx.plot->rectangle(&ctx, &bg, &r);
    for (int i = 0; i < 2; i++) {
        const char *s = i ? line2 : line1;
        if (!s || !*s)
            continue;
        plot_font_style_t fs = {
            .family = PLOT_FONT_FAMILY_SANS_SERIF, .size = (i ? 14 : 20) * PLOT_STYLE_SCALE,
            .weight = i ? 400 : 700, .flags = FONTF_NONE, .background = 0x181818,
            .foreground = i ? 0xB0B0B0 : 0xFFFFFF,
        };
        int tw = 0;
        size_t n = strlen(s);
        fb_font_width(&fs, s, n, &tw);
        if (tw > w - 40) {                      /* long URL: show its end */
            while (n > 4 && tw > w - 40) {
                s++;
                n--;
                fb_font_width(&fs, s, n, &tw);
            }
        }
        ctx.plot->text(&ctx, &fs, (w - tw) / 2, h / 2 + (i ? 30 : -10), s, n);
    }
    papp_disp_present(nsfb_papp_surface());
}

/* an error: shown until a press or 6 s */
static void screen_error(const char *what, const char *why)
{
    screen_text(what, why);
    papp_input_event_t ev;
    while (papp_input_poll_event(&ev)) {}
    int64_t until = papp_time_us() + 6000000;
    papp_touch_point_t pt[1];
    bool touched = papp_disp_touch(nsfb_papp_surface(), pt, 1) > 0;
    while (papp_time_us() < until && !papp_exit_requested()) {
        bool t = papp_disp_touch(nsfb_papp_surface(), pt, 1) > 0;
        if (t && !touched)
            break;
        touched = t;
        bool key = false;
        while (papp_input_poll_event(&ev))
            if (ev.type == PAPP_EV_KEY_DOWN || ev.type == PAPP_EV_BUTTON_DOWN)
                key = true;
        if (key)
            break;
        papp_delay_ms(20);
    }
}

/* ── small drawing on the player surface (CPU, RGB565) ── */

static const uint8_t digits[13][5] = {     /* 3x5: 0-9 : / space */
    { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 }, { 5, 5, 7, 1, 1 },
    { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 1, 1 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
    { 0, 2, 0, 2, 0 }, { 1, 1, 2, 4, 4 }, { 0, 0, 0, 0, 0 },
};

static void px_rect(uint16_t *px, int stride, int sw, int sh, int x0, int y0, int x1, int y1, uint16_t c)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > sw) x1 = sw;
    if (y1 > sh) y1 = sh;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            px[y * stride + x] = c;
}

static int px_text(uint16_t *px, int stride, int sw, int sh, int x, int y, int sc, const char *s, uint16_t c)
{
    for (; *s; s++) {
        int g = *s >= '0' && *s <= '9' ? *s - '0' : *s == ':' ? 10 : *s == '/' ? 11 : 12;
        for (int r = 0; r < 5; r++)
            for (int k = 0; k < 3; k++)
                if (digits[g][r] & (4 >> k))
                    px_rect(px, stride, sw, sh, x + k * sc, y + r * sc, x + (k + 1) * sc, y + (r + 1) * sc, c);
        x += 4 * sc;
    }
    return x;
}

static void fmt_time(char *out, size_t n, double s)
{
    int t = s < 0 ? 0 : (int)s;
    if (t >= 3600)
        snprintf(out, n, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else
        snprintf(out, n, "%d:%02d", t / 60, t % 60);
}

static double clock_now(struct player *p);

/* controls on top of the picture: bar, times, pause sign, close box */
static void draw_ui(struct player *p, uint16_t *px, int stride)
{
    int sw = p->sw, sh = p->sh;
    int u = sh / 60 > 1 ? sh / 60 : 1;                /* unit: ~1/60 of the height */
    int bar_y = sh - 8 * u, bar_h = 2 * u;
    double t = p->shown_any || !p->f.video.s ? clock_now(p) : 0;
    double d = p->duration > 0 ? p->duration : 0;
    int x0 = 4 * u, x1 = sw - 4 * u;
    px_rect(px, stride, sw, sh, 0, sh - 18 * u, sw, sh, 0x0000);
    px_rect(px, stride, sw, sh, x0, bar_y, x1, bar_y + bar_h, 0x4208);
    if (d > 0) {
        /* downloaded part, then played part */
        uint64_t size = msrc_size(p->src);
        if (size) {
            uint64_t at = p->mp4 ? (p->vi < p->f.video.n && p->f.video.s ? p->f.video.s[p->vi].off :
                                    p->ai < p->f.audio.n && p->f.audio.s ? p->f.audio.s[p->ai].off : size)
                                 : p->raw_off;
            double a = (double)(at + msrc_ahead(p->src, at)) / size;
            if (a > 1) a = 1;
            px_rect(px, stride, sw, sh, x0, bar_y, x0 + (int)((x1 - x0) * a), bar_y + bar_h, 0x8410);
        }
        double f = t / d;
        if (f > 1) f = 1;
        if (f < 0) f = 0;
        px_rect(px, stride, sw, sh, x0, bar_y, x0 + (int)((x1 - x0) * f), bar_y + bar_h, 0x041F);
        int kx = x0 + (int)((x1 - x0) * f);
        px_rect(px, stride, sw, sh, kx - 2 * u, bar_y - u, kx + 2 * u, bar_y + bar_h + u, 0xFFFF);
    }
    char a[16], b[16], line[40];
    fmt_time(a, sizeof a, t);
    fmt_time(b, sizeof b, d);
    snprintf(line, sizeof line, d > 0 ? "%s / %s" : "%s", a, b);
    int sc = u > 1 ? u : 1;
    px_text(px, stride, sw, sh, x0, sh - 16 * u, sc, line, 0xFFFF);
    /* close box, top left */
    px_rect(px, stride, sw, sh, 0, 0, 14 * u, 14 * u, 0x2104);
    for (int i = 3 * u; i < 11 * u; i++) {
        px_rect(px, stride, sw, sh, i, i, i + u, i + u, 0xFFFF);
        px_rect(px, stride, sw, sh, 14 * u - i - u, i, 14 * u - i, i + u, 0xFFFF);
    }
    if (p->paused) {                              /* pause sign, centre */
        int cx = sw / 2, cy = sh / 2;
        px_rect(px, stride, sw, sh, cx - 7 * u, cy - 8 * u, cx - 3 * u, cy + 8 * u, 0xFFFF);
        px_rect(px, stride, sw, sh, cx + 3 * u, cy - 8 * u, cx + 7 * u, cy + 8 * u, 0xFFFF);
    }
    if (p->msg[0] || (p->wait_since && papp_time_us() - p->wait_since > 400000)) {
        /* buffering: a moving block */
        int64_t ms = papp_time_us() / 1000;
        int w = 30 * u, x = sw / 2 - w / 2, y = sh / 2 + 12 * u;
        px_rect(px, stride, sw, sh, x, y, x + w, y + u, 0x4208);
        int k = (int)(ms / 40 % 30) * u;
        px_rect(px, stride, sw, sh, x + k - 4 * u, y, x + k, y + u, 0xFFFF);
    }
}

/* ── the picture ── */

/* the video scaled to fit the screen, in the PPA's 1/16 steps, centred */
static bool surface_for(struct player *p, int w, int h)
{
    p->surf = nsfb_papp_surface();
    p->sw = fbtk_get_width(fbtk);
    p->sh = fbtk_get_height(fbtk);
    if (!p->surf || w < 2 || h < 2)
        return p->surf != NULL;
    int s16 = 16 * 16;
    while (s16 > 4 && (w * s16 / 16 > p->sw || h * s16 / 16 > p->sh))
        s16--;
    p->scale = (uint16_t)(s16 * 16);
    p->vw = w * s16 / 16 + 1;
    p->vh = h * s16 / 16 + 1;
    p->dx = ((p->sw - p->vw) / 2) & ~1;
    p->dy = ((p->sh - p->vh) / 2) & ~1;
    if (p->dx < 0) p->dx = 0;
    if (p->dy < 0) p->dy = 0;
    return true;
}

/* a line of text in the browser's font, centred */
static void plot_line(struct player *p, int y, const char *s, int pt, uint32_t colour, uint32_t bg)
{
    struct redraw_context ctx = { .interactive = true, .background_images = true, .plot = &fb_plotters };
    struct rect r = { 0, 0, p->sw, p->sh };
    plot_font_style_t fs = {
        .family = PLOT_FONT_FAMILY_SANS_SERIF, .size = pt * PLOT_STYLE_SCALE, .weight = 400,
        .flags = FONTF_NONE, .background = bg, .foreground = colour,
    };
    int tw = 0;
    size_t n = strlen(s);
    if (!n)
        return;
    ctx.plot->clip(&ctx, &r);
    fb_font_width(&fs, s, n, &tw);
    while (n > 4 && tw > p->sw - 40) {
        s++;
        n--;
        fb_font_width(&fs, s, n, &tw);
    }
    ctx.plot->text(&ctx, &fs, (p->sw - tw) / 2, y, s, n);
}

/* draw the frame (or, for sound only, a dark picture) + the controls, and present */
static void show_now(struct player *p, const papp_dec_frame_t *fr)
{
    int stride;
    uint16_t *px = papp_disp_lock(p->surf, &stride);
    if (!px)
        return;
    bool ui = p->paused || papp_time_us() < p->ui_until || !fr;
    if (fr) {
        if (!p->cleared || (p->ui_drawn && !ui)) {
            /* black around the picture (and where the controls were) */
            px_rect(px, stride, p->sw, p->sh, 0, 0, p->sw, p->sh, 0x0000);
            p->cleared = true;
        }
        papp_yuv_t y = {
            .y = fr->y, .u = fr->u, .v = fr->v, .w = fr->w & ~1, .h = fr->h & ~1,
            .stride_y = fr->stride_y, .stride_uv = fr->stride_uv,
            .dx = (int16_t)p->dx, .dy = (int16_t)p->dy, .scale_x = p->scale, .scale_y = p->scale,
            .flags = fr->yuv_flags,
        };
        papp_disp_blit_yuv(p->surf, &y);
    } else {
        px_rect(px, stride, p->sw, p->sh, 0, 0, p->sw, p->sh, 0x10A2);
        /* a note sign */
        int u = p->sh / 60 > 1 ? p->sh / 60 : 1, cx = p->sw / 2, cy = p->sh / 2 - 12 * u;
        px_rect(px, stride, p->sw, p->sh, cx + 4 * u, cy - 14 * u, cx + 6 * u, cy + 6 * u, 0xFFFF);
        px_rect(px, stride, p->sw, p->sh, cx + 4 * u, cy - 14 * u, cx + 12 * u, cy - 11 * u, 0xFFFF);
        px_rect(px, stride, p->sw, p->sh, cx - 2 * u, cy + 2 * u, cx + 6 * u, cy + 8 * u, 0xFFFF);
        plot_line(p, cy + 15 * u, p->title, 16, 0xFFFFFF, 0x101410);
        plot_line(p, cy + 20 * u, p->note, 12, 0xA0A0A0, 0x101410);
    }
    if (ui)
        draw_ui(p, px, stride);
    p->ui_drawn = ui;
    papp_disp_present(p->surf);
}

static int presenter(void *arg)
{
    struct player *p = arg;
    for (;;) {
        papp_sem_take(p->pgo, PAPP_WAIT_FOREVER);
        if (p->pquit)
            break;
        show_now(p, &p->pfr);
        papp_sem_give(p->pdone);
    }
    return 0;
}

/* the presenter is done with its picture: the decoder may reuse that memory now */
static void present_wait(struct player *p)
{
    if (p->pbusy) {
        papp_sem_take(p->pdone, PAPP_WAIT_FOREVER);
        p->pbusy = false;
    }
}

/* a picture goes to the presenter thread (when there is one); the rest is drawn here */
static void show(struct player *p, const papp_dec_frame_t *fr)
{
    present_wait(p);
    if (fr && p->pth) {
        p->pfr = *fr;
        p->pbusy = true;
        papp_sem_give(p->pgo);
        return;
    }
    show_now(p, fr);
}

static void presenter_start(struct player *p)
{
    p->pgo = papp_sem_create(0, 1);
    p->pdone = papp_sem_create(0, 1);
    papp_thread_cfg_t cfg = { .name = "ns_present", .stack_size = 16384, .prio = PAPP_PRIO_NORMAL, .core = -1 };
    if (p->pgo && p->pdone)
        p->pth = papp_thread_create(presenter, p, &cfg);
}

static void presenter_stop(struct player *p)
{
    present_wait(p);
    if (p->pth) {
        p->pquit = true;
        papp_sem_give(p->pgo);
        papp_thread_join(p->pth, PAPP_WAIT_FOREVER, NULL);
        p->pth = NULL;
    }
    if (p->pgo) papp_sem_destroy(p->pgo);
    if (p->pdone) papp_sem_destroy(p->pdone);
    p->pgo = p->pdone = NULL;
}

/* ── sound ── */

static double fifo_secs(struct player *p)
{
    return p->arate ? (double)p->fcount / p->arate : 0;
}

static double clock_now(struct player *p)
{
    if (!p->started)
        return p->wall_base;
    if (p->aout && p->abase_set) {
        papp_audio_stats_t st;
        papp_audio_stats(p->aout, &st);
        return p->abase + (double)(st.played_frames - p->played0) / p->arate;
    }
    if (p->paused)
        return p->wall_base;
    return p->wall_base + (papp_time_us() - p->wall0) / US;
}

static void fifo_push(struct player *p, const int16_t *pcm, int frames, double t)
{
    if (!p->fifo)
        return;
    if (p->fcount == 0 && t >= 0)
        p->fifo_t = t;
    for (int i = 0; i < frames; i++) {
        if (p->fcount >= p->fcap)
            break;                               /* full: dropped (badly interleaved file) */
        size_t at = (p->fhead + p->fcount) % p->fcap;
        memcpy(p->fifo + at * p->ach, pcm + i * p->ach, p->ach * 2);
        p->fcount++;
    }
}

/* FIFO -> stream, without waiting */
static void audio_top_up(struct player *p)
{
    if (!p->aout || !p->started || p->paused)
        return;
    while (p->fcount) {
        size_t run = p->fcap - p->fhead;
        if (run > p->fcount)
            run = p->fcount;
        size_t w = papp_audio_write(p->aout, p->fifo + p->fhead * p->ach, run, 0);
        if (w == 0)
            break;
        if (!p->abase_set) {
            papp_audio_stats_t st;
            papp_audio_stats(p->aout, &st);
            p->played0 = st.played_frames + st.queued_frames - w;
            p->abase = p->fifo_t >= 0 ? p->fifo_t : p->wall_base;
            p->abase_set = true;
        }
        p->fhead = (p->fhead + w) % p->fcap;
        p->fcount -= w;
        if (p->fifo_t >= 0)
            p->fifo_t += (double)w / p->arate;
        if (w < run)
            break;
    }
}

/* everything the audio decoder has: into the FIFO */
static void audio_drain(struct player *p, double pkt_t)
{
    papp_dec_audio_t info;
    int n;
    bool first = true;
    while ((n = p->codc->receive_audio(p->adec, p->pcm, PAPP_DEC_AUDIO_MAX, &info)) > 0) {
        if (!p->aout) {
            papp_audio_cfg_t cfg = { .rate = info.rate, .channels = info.channels ? info.channels : 2,
                                     .format = PAPP_AUDIO_S16, .latency_ms = 300 };
            p->aout = papp_audio_open(&cfg);
            if (!p->aout) {
                p->adone = true;
                return;
            }
            p->arate = info.rate;
            p->ach = cfg.channels;
            p->fcap = (size_t)p->arate * FIFO_SECS;
            p->fifo = malloc(p->fcap * p->ach * 2);
            if (!p->fifo) {
                papp_audio_close(p->aout);
                p->aout = NULL;
                p->adone = true;
                return;
            }
            if (!p->started)
                papp_audio_pause(p->aout, true);
        }
        if (info.rate != p->arate || (info.channels ? info.channels : 2) != p->ach)
            continue;                            /* a change mid-stream: not handled */
        double t = info.pts != PAPP_PTS_NONE ? info.pts / US : (first ? pkt_t : -1);
        fifo_push(p, p->pcm, n, t);
        if (!p->mp4)
            p->raw_secs += (double)n / p->arate;
        first = false;
    }
    if (n == PAPP_E_EOF)
        p->adone = true;
}

/* ── packets ── */

static bool pkt_room(struct player *p, size_t n)
{
    if (n <= p->pktcap)
        return true;
    uint8_t *b = realloc(p->pkt, n + 4096);
    if (!b)
        return false;
    p->pkt = b;
    p->pktcap = n + 4096;
    return true;
}

/* the decoder can't take the next video packet yet: the sound must not starve behind it
 * (the frame it would free waits for the sound's clock), so its packets are read ahead */
static bool demux_audio_ahead(struct player *p)
{
    m4_track_t *a = &p->f.audio;
    if (!p->mp4 || !p->adec || p->ai >= a->n || fifo_secs(p) >= 1.5)
        return false;
    m4_sample_t *s = &a->s[p->ai];
    if (s->size > p->apktcap) {
        uint8_t *b = realloc(p->apkt, s->size + 1024);
        if (!b)
            return false;
        p->apkt = b;
        p->apktcap = s->size + 1024;
    }
    int r = msrc_read(p->src, s->off, p->apkt, s->size, 20);
    if (r == PAPP_E_TIMEOUT)
        return false;
    p->ai++;
    if (r == (int)s->size) {
        int64_t pts = (int64_t)(s->pts * US / a->timescale);
        p->codc->send(p->adec, p->apkt, r, pts);
        audio_drain(p, pts / US);
    }
    return true;
}

/* one step of reading: true if something happened */
static bool demux_step(struct player *p)
{
    if (p->pending) {
        int r = p->codc->send(p->vdec, p->pkt, p->pending_len, p->pending_pts);
        if (r == PAPP_E_LIMIT)
            return demux_audio_ahead(p);
        p->pending = false;
        return true;
    }
    if (!p->mp4) {
        if (p->aeof_sent)
            return false;
        if (!pkt_room(p, 8192))
            return false;
        int r = msrc_read(p->src, p->raw_off, p->pkt, 8192, 20);
        if (r == PAPP_E_TIMEOUT) {
            if (!p->wait_since)
                p->wait_since = papp_time_us();
            return false;
        }
        p->wait_since = 0;
        if (r <= 0) {
            if (r < 0)
                snprintf(p->msg, sizeof p->msg, "%s", msrc_error(p->src));
            p->codc->send(p->adec, NULL, 0, 0);
            p->aeof_sent = true;
            audio_drain(p, -1);
            return true;
        }
        int64_t pts = p->raw_sent == 0 ? (int64_t)(p->seek_to >= 0 ? p->seek_to * US : 0) : PAPP_PTS_NONE;
        p->codc->send(p->adec, p->pkt, r, pts);
        p->raw_off += r;
        p->raw_sent += r;
        audio_drain(p, pts != PAPP_PTS_NONE ? pts / US : -1);
        if (p->raw_bps <= 0 && p->raw_secs > 3 && p->raw_off - p->raw_start == p->raw_sent) {
            /* the bitrate from the first seconds (no seek yet): duration and seeking */
            p->raw_bps = p->raw_sent / p->raw_secs;
            uint64_t size = msrc_size(p->src);
            if (size && p->raw_bps > 0)
                p->duration = (size - p->raw_start) / p->raw_bps;
        }
        return true;
    }

    /* little sound left: its packets first (the video decoder slower than the film can't hold it up) */
    if (p->vdec && fifo_secs(p) < 0.8 && demux_audio_ahead(p))
        return true;
    m4_track_t *v = &p->f.video, *a = &p->f.audio;
    bool vleft = p->vdec && p->vi < v->n, aleft = p->adec && p->ai < a->n;
    if (!vleft && p->vdec && !p->veof_sent) {
        p->codc->send(p->vdec, NULL, 0, 0);
        p->veof_sent = true;
    }
    if (!aleft && p->adec && !p->aeof_sent) {
        p->codc->send(p->adec, NULL, 0, 0);
        p->aeof_sent = true;
        audio_drain(p, -1);
    }
    if (!vleft && !aleft)
        return false;
    bool video = vleft && (!aleft || v->s[p->vi].off <= a->s[p->ai].off);
    m4_track_t *t = video ? v : a;
    m4_sample_t *s = &t->s[video ? p->vi : p->ai];
    if (s->size > (8u << 20) || !pkt_room(p, s->size)) {
        if (video) p->vi++; else p->ai++;
        return true;
    }
    int r = msrc_read(p->src, s->off, p->pkt, s->size, 20);
    if (r == PAPP_E_TIMEOUT) {
        if (!p->wait_since)
            p->wait_since = papp_time_us();
        return false;
    }
    p->wait_since = 0;
    if (r < 0) {
        snprintf(p->msg, sizeof p->msg, "%s", msrc_error(p->src));
        p->vi = v->n;
        p->ai = a->n;
        return true;
    }
    int64_t pts = (int64_t)(s->pts * US / t->timescale);
    if (video) {
        p->vi++;
        if (r != (int)s->size)
            return true;
        int e = p->codc->send(p->vdec, p->pkt, r, pts);
        p->vsent++;
        if (e == PAPP_E_LIMIT) {
            p->pending = true;
            p->pending_len = r;
            p->pending_pts = pts;
        }
    } else {
        p->ai++;
        if (r == (int)s->size) {
            p->codc->send(p->adec, p->pkt, r, pts);
            audio_drain(p, pts / US);
        }
    }
    return true;
}

/* ── seeking ── */

static void restart_at(struct player *p, double t)
{
    if (t < 0)
        t = 0;
    if (p->duration > 0 && t > p->duration - 1)
        t = p->duration - 1 > 0 ? p->duration - 1 : 0;
    if (p->mp4) {
        if (p->f.video.s && p->vdec) {
            p->vi = m4_find(&p->f.video, t, true);
            t = (double)p->f.video.s[p->vi].pts / p->f.video.timescale;
            if (t < 0)
                t = 0;
        }
        if (p->f.audio.s && p->adec) {
            p->ai = m4_find(&p->f.audio, t, false);
        }
    } else {
        if (!msrc_seekable(p->src) || p->raw_bps <= 0)
            return;
        p->raw_off = p->raw_start + (uint64_t)(t * p->raw_bps);
        p->raw_sent = 0;
    }
    present_wait(p);
    if (p->vdec)
        p->codc->flush(p->vdec);
    if (p->adec)
        p->codc->flush(p->adec);
    p->pending = false;
    p->have_frame = false;
    p->have_last = false;
    p->veof_sent = p->aeof_sent = p->vdone = p->adone = false;
    if (p->aout)
        papp_audio_clear(p->aout);
    p->fhead = p->fcount = 0;
    p->fifo_t = -1;
    p->abase_set = false;
    p->started = false;
    p->shown_any = false;
    p->wall_base = t;
    p->seek_to = t;
    if (p->aout)
        papp_audio_pause(p->aout, true);
}

static void start_clock(struct player *p)
{
    p->started = true;
    p->wall0 = papp_time_us();
    if (p->aout && !p->paused)
        papp_audio_pause(p->aout, false);
}

static void set_paused(struct player *p, bool on)
{
    if (on == p->paused)
        return;
    if (on)
        p->wall_base = clock_now(p);
    p->paused = on;
    if (!on)
        p->wall0 = papp_time_us();
    if (p->aout && p->started)
        papp_audio_pause(p->aout, on);
}

/* ── input ── */

static int poll_action(struct player *p, double *arg)
{
    papp_input_event_t ev;
    int act = A_NONE;
    while (papp_input_poll_event(&ev)) {
        if (ev.type == PAPP_EV_KEY_DOWN) {
            switch (ev.code) {
            case 0x29: case 0x2A: act = A_CLOSE; break;              /* Escape, Backspace */
            case 0x2C: case 0x28: act = A_TOGGLE; break;             /* Space, Enter */
            case 0x4F: act = A_SEEK_REL; *arg = 10; break;           /* right */
            case 0x50: act = A_SEEK_REL; *arg = -10; break;          /* left */
            }
        } else if (ev.type == PAPP_EV_BUTTON_DOWN && ev.code < 32) {
            uint32_t b = 1u << ev.code;
            if (b & PAPP_BTN_A) act = A_TOGGLE;
            else if (b & PAPP_BTN_B) act = A_CLOSE;
            else if (b & PAPP_BTN_RIGHT) { act = A_SEEK_REL; *arg = 10; }
            else if (b & PAPP_BTN_LEFT) { act = A_SEEK_REL; *arg = -10; }
            else if (b & PAPP_BTN_R1) { act = A_SEEK_REL; *arg = 60; }
            else if (b & PAPP_BTN_L1) { act = A_SEEK_REL; *arg = -60; }
            else act = A_UI;
        }
    }
    papp_mouse_t m;
    if (papp_input_mouse(&m) && m.connected) {
        /* no pointer on the player: left = like A, right / back = close, wheel = seek */
        if (m.clicks & (PAPP_MOUSE_RIGHT | PAPP_MOUSE_BACK))
            act = A_CLOSE;
        else if (m.clicks & PAPP_MOUSE_LEFT)
            act = papp_time_us() < p->ui_until || p->paused ? A_TOGGLE : A_UI;
        else if (m.wheel || m.hwheel) {
            act = A_SEEK_REL;
            *arg = (m.wheel ? m.wheel : -m.hwheel) < 0 ? 10 : -10;   /* wheel down / tilt right = on */
        } else if (m.dx || m.dy)
            act = A_UI;
    }
    if (act != A_NONE)
        return act;
    papp_touch_point_t pt[1];
    int n = papp_disp_touch(p->surf, pt, 1);
    if (n > 0) {
        p->touching = true;
        p->tx = pt[0].x;
        p->ty = pt[0].y;
        return A_NONE;
    }
    if (!p->touching)
        return A_NONE;
    p->touching = false;
    int u = p->sh / 60 > 1 ? p->sh / 60 : 1;
    bool ui = papp_time_us() < p->ui_until || p->paused;
    if (!ui)
        return A_UI;
    if (p->tx < 16 * u && p->ty < 16 * u)
        return A_CLOSE;
    if (p->ty > p->sh - 18 * u && p->duration > 0) {
        int x0 = 4 * u, x1 = p->sw - 4 * u;
        double f = (double)(p->tx - x0) / (x1 - x0);
        *arg = (f < 0 ? 0 : f > 1 ? 1 : f) * p->duration;
        return A_SEEK_TO;
    }
    return A_TOGGLE;
}

/* ── the player ── */

static bool media_ext(const char *url)
{
    static const char *ext[] = { ".mp4", ".m4v", ".m4a", ".mov", ".mp3", ".aac", NULL };
    const char *q = strpbrk(url, "?#");
    size_t n = q ? (size_t)(q - url) : strlen(url);
    for (int i = 0; ext[i]; i++) {
        size_t k = strlen(ext[i]);
        if (n > k && strncasecmp(url + n - k, ext[i], k) == 0)
            return true;
    }
    return false;
}

bool papp_media_wanted(const char *mime, const char *url)
{
    if (mime) {
        static const char *types[] = { "video/mp4", "video/quicktime", "video/x-m4v", "audio/mp4",
                                       "audio/x-m4a", "audio/mpeg", "audio/mp3", "audio/aac",
                                       "audio/x-aac", "audio/aacp", NULL };
        for (int i = 0; types[i]; i++)
            if (strncasecmp(mime, types[i], strlen(types[i])) == 0)
                return true;
        if (strncasecmp(mime, "application/octet-stream", 24) != 0 && strncasecmp(mime, "binary/", 7) != 0)
            return false;
    }
    return url && media_ext(url);
}

static void close_all(struct player *p)
{
    presenter_stop(p);
    if (p->vdec) p->codc->close(p->vdec);
    if (p->adec) p->codc->close(p->adec);
    if (p->aout) papp_audio_close(p->aout);
    if (p->src) msrc_close(p->src);
    m4_free(&p->f);
    free(p->pkt);
    free(p->apkt);
    free(p->pcm);
    free(p->fifo);
}

static int open_decoders(struct player *p, char *err, size_t errlen)
{
    p->codc = papp_codc();
    if (!p->codc) {
        snprintf(err, errlen, "This launcher has no decoders (update it: 0.37 or newer)");
        return PAPP_E_UNSUPPORTED;
    }
    int vr = PAPP_E_OK;
    if (p->mp4 && p->f.video.s && (int)p->f.video.w * p->f.video.h > 1280 * 736) {
        /* FFmpeg keeps several pictures: 1080p doesn't fit beside the browser */
        snprintf(p->note, sizeof p->note, "Sound only: the video is %ux%u, too big to decode here",
                 p->f.video.w, p->f.video.h);
    } else if (p->mp4 && p->f.video.s) {
        screen_text("Loading the video decoder", NULL);
        /* one core: two (frame threads) gain little here (the picture copies share PSRAM's
         * bandwidth) and leave under 2 MB free beside the browser */
        papp_dec_cfg_t cfg = { .codec = PAPP_CODEC_H264, .cores = 1, .prio = PAPP_PRIO_NORMAL,
                               .extra = p->f.video.extra, .extra_len = p->f.video.extra_len };
        vr = p->codc->open(&cfg, &p->vdec);
        if (vr != PAPP_E_OK)
            p->vdec = NULL;
    }
    int ac = p->mp4 ? p->f.audio.codec : p->raw_codec;
    if (ac && (!p->mp4 || p->f.audio.s)) {
        papp_dec_cfg_t cfg = { .codec = (uint8_t)ac, .cores = 1, .prio = PAPP_PRIO_NORMAL };
        if (p->mp4 && p->f.audio.codec == PAPP_CODEC_AAC) {
            cfg.extra = p->f.audio.extra;
            cfg.extra_len = p->f.audio.extra_len;
        }
        if (p->codc->open(&cfg, &p->adec) != PAPP_E_OK)
            p->adec = NULL;
    }
    if (!p->vdec && !p->adec && p->note[0]) {
        snprintf(err, errlen, "%s", p->note + 12);   /* without "Sound only: " */
        return PAPP_E_UNSUPPORTED;
    }
    if (!p->vdec && !p->adec) {
        if (vr == PAPP_E_UNSUPPORTED)
            snprintf(err, errlen, "No H.264 decoder: install it with the Store (Tools > Codec Test brings it)");
        else
            snprintf(err, errlen, vr == PAPP_E_NOMEM ? "Not enough memory for the decoder" : "No decoder for this file");
        return PAPP_E_UNSUPPORTED;
    }
    if (p->mp4 && p->f.video.s && !p->vdec && !p->note[0])
        snprintf(p->note, sizeof p->note, "Sound only: no H.264 decoder (the Store installs it)");
    return PAPP_E_OK;
}

static void play(const char *url)
{
    struct player *p = calloc(1, sizeof *p);
    char err[128] = "";
    if (!p)
        return;
    p->seek_to = -1;
    p->fifo_t = -1;
    fetch_papp_pause(true);
    nsfb_papp_input_reset();

    {
        const char *q = strpbrk(url, "?#"), *e = q ? q : url + strlen(url), *b = e;
        while (b > url && b[-1] != '/')
            b--;
        snprintf(p->title, sizeof p->title, "%.*s", (int)(e - b), b);
    }
    screen_text("Connecting", url);
    p->src = msrc_open(url, err, sizeof err, &p->cancel);
    if (!p->src) {
        screen_error("Can't play this", err);
        goto out;
    }
    /* what is it? */
    uint8_t head[12];
    int r;
    while ((r = msrc_read(p->src, 0, head, sizeof head, 100)) == PAPP_E_TIMEOUT && !papp_exit_requested()) {}
    if (r < (int)sizeof head) {
        screen_error("Can't play this", r < 0 ? msrc_error(p->src) : "The file is empty");
        goto out;
    }
    if (memcmp(head + 4, "ftyp", 4) == 0 || memcmp(head + 4, "moov", 4) == 0 ||
        memcmp(head + 4, "mdat", 4) == 0 || memcmp(head + 4, "free", 4) == 0 || memcmp(head + 4, "wide", 4) == 0) {
        p->mp4 = true;
        screen_text("Reading the video", url);
        if (m4_open(p->src, &p->f, err, sizeof err, &p->cancel) != 0) {
            screen_error("Can't play this", err);
            goto out;
        }
        p->duration = p->f.duration;
    } else {
        uint64_t start = 0;
        if (memcmp(head, "ID3", 3) == 0)
            start = 10 + ((uint64_t)(head[6] & 0x7F) << 21 | (head[7] & 0x7F) << 14 | (head[8] & 0x7F) << 7 |
                          (head[9] & 0x7F));
        if (head[0] == 0xFF && (head[1] & 0xF6) == 0xF0)
            p->raw_codec = PAPP_CODEC_AAC;
        else if ((head[0] == 0xFF && (head[1] & 0xE0) == 0xE0) || start)
            p->raw_codec = PAPP_CODEC_MP3;
        else if (strcasestr(msrc_mime(p->src), "aac"))
            p->raw_codec = PAPP_CODEC_AAC;
        else if (strcasestr(msrc_mime(p->src), "mpeg") || strcasestr(msrc_mime(p->src), "mp3"))
            p->raw_codec = PAPP_CODEC_MP3;
        else {
            screen_error("Can't play this", "Not an MP4, MP3 or AAC file");
            goto out;
        }
        p->raw_start = p->raw_off = start;
    }
    if (open_decoders(p, err, sizeof err) != PAPP_E_OK) {
        screen_error("Can't play this", err);
        goto out;
    }
    p->pcm = malloc(PAPP_DEC_AUDIO_MAX * 2 * sizeof(int16_t));
    bool video = p->vdec != NULL;
    if (!p->pcm || !surface_for(p, video ? p->f.video.w : 640, video ? p->f.video.h : 360)) {
        screen_error("Can't play this", "Not enough memory");
        goto out;
    }
    p->ui_until = papp_time_us() + UI_MS * 1000;
    if (video)
        presenter_start(p);
    else
        show(p, NULL);

    int64_t last_ui = 0;
    for (;;) {
        if (papp_exit_requested())
            break;
        double arg = 0;
        int act = poll_action(p, &arg);
        if (act == A_CLOSE)
            break;
        if (act == A_TOGGLE) {
            set_paused(p, !p->paused);
            p->ui_until = papp_time_us() + UI_MS * 1000;
        } else if (act == A_UI) {
            p->ui_until = papp_time_us() > p->ui_until ? papp_time_us() + UI_MS * 1000 : 0;
        } else if (act == A_SEEK_REL || act == A_SEEK_TO) {
            double now = clock_now(p);
            restart_at(p, act == A_SEEK_TO ? arg : now + arg);
            p->ui_until = papp_time_us() + UI_MS * 1000;
        }
        if (act != A_NONE)
            last_ui = 0;

        if (p->paused) {
            if (papp_time_us() - last_ui > 250000) {
                /* the decoder's newest picture (an older one's memory may be reused) */
                show(p, p->have_frame ? &p->fr : p->have_last ? &p->last : NULL);
                last_ui = papp_time_us();
            }
            papp_delay_ms(15);
            continue;
        }

        audio_top_up(p);
        bool busy = false;

        if (p->vdec && !p->have_frame && !p->vdone) {
            present_wait(p);
            int fr = p->codc->receive_frame(p->vdec, &p->fr);
            if (fr == 1) {
                p->vsent = 0;
                p->have_frame = true;
                p->fr_t = p->fr.pts / US;
                busy = true;
            } else if (fr == PAPP_E_EOF) {
                p->vdone = true;
            }
        }
        if (p->have_frame) {
            if (!p->started) {
                if (p->seek_to >= 0 && p->fr_t < p->seek_to - 0.05) {
                    p->have_frame = false;               /* before the seek point: not shown */
                } else {
                    show(p, &p->fr);
                    p->last = p->fr;
                    p->have_last = true;
                    p->shown_any = true;
                    p->shown_t = p->fr_t;
                    p->wall_base = p->fr_t;
                    p->have_frame = false;
                }
                busy = true;
            } else {
                double now = clock_now(p);
                bool audio_clock = p->aout && p->abase_set;
                if (!audio_clock && p->fr_t < now - 0.1) {
                    /* video only and the decoder can't keep up: the clock follows it (slower) */
                    p->wall_base = p->fr_t;
                    p->wall0 = papp_time_us();
                    now = p->fr_t;
                } else if (audio_clock && p->fr_t < now - 0.6 && p->mp4) {
                    /* behind the sound: on to the next key frame after the clock */
                    m4_track_t *v = &p->f.video;
                    uint32_t k = p->vi;
                    while (k < v->n && !(v->s[k].key && (double)v->s[k].pts / v->timescale > now + 0.3))
                        k++;
                    /* only to a near one: a still picture for seconds is worse than late video */
                    if (k < v->n && k > p->vi && (double)v->s[k].pts / v->timescale < now + 2.0) {
                        present_wait(p);
                        p->codc->flush(p->vdec);
                        p->pending = false;
                        p->vi = k;
                        p->have_frame = false;
                        continue;
                    }
                }
                if (p->fr_t <= now + 0.008) {
                    show(p, &p->fr);
                    last_ui = papp_time_us();
                    p->last = p->fr;
                    p->have_last = true;
                    p->shown_t = p->fr_t;
                    p->have_frame = false;
                    busy = true;
                }
            }
        }
        if (p->vdec && p->vsent > 120 && !p->shown_any) {
            /* nothing comes out: the decoder fails (memory, a profile it can't do) */
            if (!p->adec) {
                snprintf(p->msg, sizeof p->msg, "The video decoder gives no pictures (out of memory?)");
                break;
            }
            present_wait(p);
            p->codc->close(p->vdec);
            p->vdec = NULL;
            p->have_frame = p->pending = false;
            snprintf(p->note, sizeof p->note, "Sound only: the video decoder gives no pictures (out of memory?)");
            show(p, NULL);
        }
        bool need_video = p->vdec && !p->have_frame && !p->vdone;
        bool need_audio = p->adec && !p->adone && fifo_secs(p) < 1.5;
        if ((need_video || need_audio) && demux_step(p))
            busy = true;

        if (!p->started) {
            bool vready = !p->vdec || p->shown_any || p->vdone;
            bool aready = !p->adec || p->adone || fifo_secs(p) >= 0.4 || (p->aout == NULL && p->aeof_sent);
            if (vready && aready) {
                if (p->vdec && p->shown_any)
                    p->wall_base = p->shown_t;
                start_clock(p);
                p->seek_to = -1;
            }
        }
        /* sound only: the screen now and then (time, bar) */
        if (!p->vdec && papp_time_us() - last_ui > 500000) {
            show(p, NULL);
            last_ui = papp_time_us();
        } else if (p->vdec && p->have_last && !p->have_frame && papp_time_us() < p->ui_until + 600000 &&
                   papp_time_us() - last_ui > 300000 && !busy) {
            show(p, &p->last);                           /* controls fading / buffering */
            last_ui = papp_time_us();
        }
        /* the end */
        bool vend = !p->vdec || p->vdone;
        bool aend = !p->adec || (p->adone && p->fcount == 0);
        if (vend && aend && p->started) {
            if (p->aout) {
                papp_audio_stats_t st;
                papp_audio_stats(p->aout, &st);
                if (st.queued_frames > 0) {
                    papp_delay_ms(20);
                    continue;
                }
            }
            break;
        }
        if (!busy)
            papp_delay_ms(p->have_frame ? 1 : 3);
    }
    if (p->msg[0])
        screen_error("Playback stopped", p->msg);
out:
    p->cancel = true;
    close_all(p);
    free(p);
    fetch_papp_pause(false);
    nsfb_papp_input_reset();
}

static void play_cb(void *pw)
{
    char *url = pw;
    play(url);
    free(url);
    fbtk_request_redraw(fbtk);
}

void papp_media_play_later(const char *url)
{
    char *u = strdup(url);
    if (u)
        framebuffer_schedule(0, play_cb, u);
}
