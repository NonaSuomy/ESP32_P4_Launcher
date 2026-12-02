/*
 * Media Player: videos (MP4 / MOV / M4V with H.264) and music (M4A, MP3, AAC) from the SD card, through the
 * launcher's demuxer and decoders (CODC v2, launcher 0.40+; H.264 needs the codec module from the Store).
 *
 * Threads: a reader (demux_read -> a video and an audio packet queue), audio (decoder -> an AUDI stream), and
 * the main thread (H.264 decoder -> blit_yuv when the frame is due, controls, input). The clock is the system
 * time, pulled to the audio's position while the audio plays, so a stalled audio stream can't stop the video.
 * Video that falls behind: late frames are decoded but not drawn (one a quarter second at least), and a
 * second behind it skips to the next keyframe. While more than 1 frame in 5 comes out late the decoder drops
 * deblocking (set_speed: first on frames nothing is predicted from, then on all), back after 3 s on time.
 *
 * Controls: touch the screen = controls on / off (they hide after 3 s while playing); A / START / space /
 * Enter = pause; LEFT / RIGHT / arrows = -10 / +10 s; L1 / R1 = -60 / +60 s; UP / DOWN = volume; Y = the
 * launcher's volume; B / Esc = back to the list.
 * Args (tests): <file> [secs] [seek=S] [pause=S]: play the file (secs: stop after them, 0 = to the end), log
 * the playback's numbers every 5 s and at the end; the exit code is 0 when the video kept up.
 */
#include "papp/papp.h"
#include "edu_ui.h"                  /* built with UI_W=1024 UI_H=600 (build.py) */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PAPP_MANIFEST(.id = "tool.player", .name = "Media Player", .version = PAPP_APP_VERSION, .main_stack = 16384);

#define SW UI_W
#define SH UI_H
#define EXTS ".mp4,.mov,.m4v,.m4a,.mp3,.aac"

static const papp_if_codc_t *c;

/* ── Packets between the threads ───────────────────────────────────────── */

typedef struct {
    uint8_t *data;                   /* NULL + eof = the end of the file */
    uint32_t len;
    uint32_t gen;                    /* the seek it belongs to: older ones are dropped */
    int64_t  pts;
    uint8_t  key, eof;
} pkt_t;

static papp_demux_t *s_dm;
static papp_demux_info_t s_in;
static papp_mutex_t *s_dmx_lock;     /* the demuxer: reader and seek */
static papp_queue_t *s_qv, *s_qa;
static volatile uint32_t s_gen;      /* +1 a seek, under s_dmx_lock */
static volatile uint32_t s_eof_gen = UINT32_MAX;   /* the reader reached the end of this gen */
static volatile bool s_stop;

static void pkt_free(pkt_t *p)
{
    if (p->data) papp_free(p->data);
    p->data = NULL;
}

static void queue_drain(papp_queue_t *q)
{
    pkt_t p;
    while (q && papp_queue_recv(q, &p, 0)) pkt_free(&p);
}

/* Sends unless a seek or the stop makes it stale */
static bool push(papp_queue_t *q, pkt_t *p)
{
    while (!s_stop && p->gen == s_gen)
        if (papp_queue_send(q, p, 50)) return true;
    pkt_free(p);
    return false;
}

static int reader(void *arg)
{
    (void)arg;
    while (!s_stop) {
        if (s_eof_gen == s_gen) { papp_delay_ms(20); continue; }
        papp_demux_packet_t dp;
        pkt_t p = { 0 };
        papp_mutex_lock(s_dmx_lock);
        p.gen = s_gen;
        int r = c->demux_read(s_dm, 0, &dp);
        if (r == 1) {
            p.data = papp_alloc(dp.len ? dp.len : 1, PAPP_MEM_LARGE, 4);
            if (p.data) memcpy(p.data, dp.data, dp.len);
            p.len = dp.len;
            p.pts = dp.pts;
            p.key = dp.keyframe;
        }
        papp_mutex_unlock(s_dmx_lock);
        if (r != 1) {                /* the end (or a read error): tell both */
            pkt_t e = { .gen = p.gen, .eof = 1 };
            if (s_in.video >= 0) push(s_qv, &e);
            if (s_in.audio >= 0) push(s_qa, &e);
            s_eof_gen = p.gen;
            continue;
        }
        if (!p.data) { papp_delay_ms(10); continue; }
        if (dp.track == s_in.video) push(s_qv, &p);
        else if (dp.track == s_in.audio) push(s_qa, &p);
        else pkt_free(&p);
    }
    return 0;
}

/* ── Clock ──────────────────────────────────────────────────────────────── */

static volatile int64_t s_base;      /* system time of position 0 */
static volatile bool s_paused;
static volatile int64_t s_pause_pos;

static int64_t clock_now(void) { return s_paused ? s_pause_pos : papp_time_us() - s_base; }
static void clock_set(int64_t pos)
{
    s_pause_pos = pos;
    s_base = papp_time_us() - pos;
}

/* ── Audio thread ───────────────────────────────────────────────────────── */

static papp_dec_t *s_ad;
static papp_audio_stream_t *volatile s_as;
static volatile int s_gain = 100;
static volatile uint32_t s_audio_done_gen = UINT32_MAX;
static volatile int64_t s_av_diff;   /* last clock - audio position (us), for the log */
static int16_t s_pcm[PAPP_DEC_AUDIO_MAX * 2];

typedef struct {
    uint32_t gen, rate;
    uint8_t ch;
    int64_t pts;                     /* the end of what was written, us */
} audio_state_t;

static void audio_out(audio_state_t *a, int n, const papp_dec_audio_t *info)
{
    if (!s_as || a->rate != info->rate || a->ch != info->channels) {
        if (s_as) papp_audio_close(s_as);
        papp_audio_cfg_t cfg = { .rate = info->rate, .channels = info->channels, .format = PAPP_AUDIO_S16,
                                 .latency_ms = 150 };
        s_as = papp_audio_open(&cfg);
        if (!s_as) return;
        papp_audio_set_gain(s_as, s_gain);
        if (s_paused) papp_audio_pause(s_as, true);
        a->rate = info->rate;
        a->ch = info->channels;
    }
    if (info->pts != PAPP_PTS_NONE) a->pts = info->pts;
    const int16_t *p = s_pcm;
    int left = n;
    while (left > 0 && !s_stop && a->gen == s_gen) {
        size_t w = papp_audio_write(s_as, p, (size_t)left, 100);
        p += w * a->ch;
        left -= (int)w;
    }
    a->pts += (int64_t)n * 1000000 / a->rate;
    /* pull the clock to what is heard now: written - queued */
    papp_audio_stats_t st;
    papp_audio_stats(s_as, &st);
    if (!s_paused && a->gen == s_gen && st.queued_frames) {
        int64_t heard = a->pts - (int64_t)st.queued_frames * 1000000 / a->rate;
        int64_t d = clock_now() - heard;
        s_av_diff = d;
        if (d > 30000 || d < -30000) clock_set(heard);
    }
}

static void audio_drain(audio_state_t *a)
{
    papp_dec_audio_t info;
    int n;
    while ((n = c->receive_audio(s_ad, s_pcm, PAPP_DEC_AUDIO_MAX, &info)) > 0 && !s_stop && a->gen == s_gen)
        audio_out(a, n, &info);
}

static int audio_thread(void *arg)
{
    (void)arg;
    audio_state_t a = { .gen = UINT32_MAX };
    while (!s_stop) {
        pkt_t p;
        if (!papp_queue_recv(s_qa, &p, 50)) continue;
        if (p.gen != s_gen) { pkt_free(&p); continue; }
        if (p.gen != a.gen) {        /* the first packet after a seek */
            c->flush(s_ad);
            if (s_as) papp_audio_clear(s_as);
            a.gen = p.gen;
        }
        if (p.eof) {
            c->send(s_ad, NULL, 0, 0);
            audio_drain(&a);
            for (int i = 0; i < 100 && s_as && !s_stop && a.gen == s_gen; i++) {   /* until it was heard */
                papp_audio_stats_t st;
                papp_audio_stats(s_as, &st);
                if (!st.queued_frames) break;
                papp_delay_ms(20);
            }
            if (a.gen == s_gen) s_audio_done_gen = a.gen;
            continue;
        }
        int r;
        while ((r = c->send(s_ad, p.data, p.len, p.pts)) == PAPP_E_LIMIT && !s_stop) audio_drain(&a);
        pkt_free(&p);
        audio_drain(&a);
    }
    return 0;
}

/* ── Screen ─────────────────────────────────────────────────────────────── */

enum { ID_SCREEN = 1, ID_PLAY, ID_BACK, ID_FWD, ID_SEEK, ID_CLOSE, ID_VOLDN, ID_VOLUP };
#define BAR_H   112                  /* the controls at the bottom */
#define TOP_H   64                   /* the title at the top */
#define SEEK_X0 340
#define SEEK_X1 (SW - 250)

static papp_surface_t *s_surf;
static const char *s_name;           /* file name, shown at the top */
static int64_t s_overlay_until;      /* controls shown until (0 = hidden) */
static int64_t s_toast_until;
static char s_toast[48];
static int s_act;                    /* touch action of this loop */
static int s_act_x;
static bool s_quit_req;

static void act(int id, int x)
{
    s_act = id;
    s_act_x = x;
}

static void fmt_time(char *out, size_t n, int64_t us)
{
    int s = us < 0 ? 0 : (int)(us / 1000000);
    if (s >= 3600) snprintf(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

static void toast(const char *fmt, int v)
{
    snprintf(s_toast, sizeof(s_toast), fmt, v);
    s_toast_until = papp_time_us() + 1500000;
}

static void icon_play(int cx, int cy, int r, uint16_t col)
{
    for (int i = 0; i <= r * 2; i++) {      /* a triangle, line by line */
        int y = cy - r + i, half = i <= r ? i : 2 * r - i;
        ui_fill(cx - r / 2, y, (half * 3) / 2 + 1, 1, col);
    }
}

static bool controls_shown(void) { return s_paused || papp_time_us() < s_overlay_until; }

/* The surface: the UI's 1024x600 (music, messages), or the video's own size while a video plays (blit_yuv
 * at scale 1, the compositor scales it to the screen in the background). The bars are drawn at 1024 px
 * wide and put on it at s_k16 / 16 of that size. */
static int s_vw = SW, s_vh = SH, s_k16 = 16;

static bool surf_ui(void)
{
    if (s_surf && s_vw == SW && s_vh == SH) return true;
    if (s_surf) papp_disp_surface_destroy(s_surf);
    s_surf = ui_open();
    s_vw = SW;
    s_vh = SH;
    s_k16 = 16;
    return s_surf != NULL;
}

static bool surf_video(int w, int h)
{
    if (s_surf) papp_disp_surface_destroy(s_surf);
    papp_surface_cfg_t cfg = { .width = (uint16_t)w, .height = (uint16_t)h, .format = PAPP_PIXFMT_RGB565,
                               .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 2 };
    s_surf = papp_disp_surface_create(&cfg);
    if (!s_surf) {                   /* no memory for it: the UI's, scaled by blit_yuv (slower) */
        papp_log("player: no %dx%d surface\n", w, h);
        return surf_ui() && false;
    }
    s_vw = w;
    s_vh = h;
    s_k16 = (w * 16 + 512) / SW;
    if (s_k16 < 1) s_k16 = 1;
    if (s_k16 > 256) s_k16 = 256;
    return true;
}

static void pill(int x, int y, int w, int h, const char *label)
{
    ui_rrect(x, y, w, h, h / 2, C_RAISED);
    ui_text_c(ui_med, x + w / 2, y + h / 2, label, C_TEXT);
}

/* The top bar (y 0..TOP_H) and the bottom bar (y SH - BAR_H..SH) at UI coordinates, into whatever
 * ui_target is. Over video the top bar also has the toast. */
static void paint_top(bool toast_here)
{
    ui_fill(0, 0, SW, TOP_H, C_PANEL);
    bool t = toast_here && papp_time_us() < s_toast_until;
    ui_text_n(ui_med, 24, ui_line_top(ui_med, TOP_H / 2), s_name, 1000, C_TEXT, t ? SW - 360 : SW - 120);
    if (t) ui_text_r(ui_med, SW - 100, TOP_H / 2, s_toast, C_GREEN);
    ui_disc(SW - 40, TOP_H / 2, 22, C_RAISED, 255);
    ui_line(SW - 48, TOP_H / 2 - 8, SW - 32, TOP_H / 2 + 8, 3, C_TEXT);
    ui_line(SW - 32, TOP_H / 2 - 8, SW - 48, TOP_H / 2 + 8, 3, C_TEXT);
}

static void paint_bottom(int64_t pos, int64_t dur)
{
    int y0 = SH - BAR_H, cy = y0 + BAR_H / 2;
    ui_fill(0, y0, SW, BAR_H, C_PANEL);
    pill(24, cy - 28, 88, 56, "-10");
    ui_disc(170, cy, 36, C_BLUE, 255);
    if (s_paused) icon_play(174, cy, 16, C_TEXT);
    else { ui_fill(158, cy - 16, 9, 32, C_TEXT); ui_fill(174, cy - 16, 9, 32, C_TEXT); }
    pill(228, cy - 28, 88, 56, "+10");
    int w = SEEK_X1 - SEEK_X0, fx = dur > 0 ? (int)((int64_t)w * (pos < 0 ? 0 : pos > dur ? dur : pos) / dur) : 0;
    ui_rrect(SEEK_X0, cy - 4, w, 8, 4, C_BORDER);
    ui_rrect(SEEK_X0, cy - 4, fx + 4, 8, 4, C_BLUE);
    ui_disc(SEEK_X0 + fx, cy, 12, C_TEXT, 255);
    char a[16], b[16], t[40];
    fmt_time(a, sizeof(a), pos);
    fmt_time(b, sizeof(b), dur);
    snprintf(t, sizeof(t), "%s / %s", a, b);
    ui_text_l(ui_small, SEEK_X1 + 24, cy - 16, t, C_TEXT);
    pill(SEEK_X1 + 24, cy + 4, 88, 40, "vol-");
    pill(SEEK_X1 + 120, cy + 4, 88, 40, "vol+");
}

static void paint_toast(void)
{
    if (papp_time_us() >= s_toast_until) return;
    int w = ui_text_w(ui_med, s_toast) + 48, x = (SW - w) / 2, y = SH - BAR_H - 76;
    ui_rrect(x, y, w, 56, 28, C_PANEL);
    ui_text_c(ui_med, SW / 2, y + 28, s_toast, C_TEXT);
}

/* ── Touch: surface coordinates -> the bars' UI coordinates -> what is there ── */

static bool in(int x, int y, int x0, int y0, int w, int h) { return x >= x0 && x < x0 + w && y >= y0 && y < y0 + h; }

static int hit_id(int vx, int vy, int *ux_out)
{
    int ux = vx * 16 / s_k16, uyt = vy * 16 / s_k16, uyb = SH - (s_vh - vy) * 16 / s_k16;
    *ux_out = ux;
    if (!controls_shown()) return ID_SCREEN;
    if (uyt < TOP_H) return ux >= SW - 88 ? ID_CLOSE : 0;
    if (uyb < SH - BAR_H) return ID_SCREEN;
    int y0 = SH - BAR_H, cy = y0 + BAR_H / 2, y = uyb;
    if (in(ux, y, 16, cy - 36, 104, 72)) return ID_BACK;
    if (in(ux, y, 124, y0, 92, BAR_H)) return ID_PLAY;
    if (in(ux, y, 220, cy - 36, 104, 72)) return ID_FWD;
    if (in(ux, y, SEEK_X0 - 20, y0, SEEK_X1 - SEEK_X0 + 40, BAR_H / 2 + 4)) return ID_SEEK;
    if (in(ux, y, SEEK_X1 + 20, cy, 96, 56)) return ID_VOLDN;
    if (in(ux, y, SEEK_X1 + 116, cy, 100, 56)) return ID_VOLUP;
    return 0;                        /* the bar itself */
}

static int s_t_id = -1, s_t_ux;
static bool s_t_down, s_t_wait;

static void touch_reset(void)
{
    s_t_down = false;
    s_t_id = -1;
    s_t_wait = true;
}

/* Sets s_act / s_act_x: a tap on release, the seek bar while held */
static void touch_poll(void)
{
    papp_touch_point_t p;
    bool down = s_surf && papp_disp_touch(s_surf, &p, 1) > 0;
    if (s_t_wait) { s_t_wait = down; return; }
    if (down) {
        int ux, id = hit_id(p.x, p.y, &ux);
        if (!s_t_down) { s_t_down = true; s_t_id = id; }
        s_t_ux = ux;
        if (s_t_id == ID_SEEK) act(ID_SEEK, ux);
    } else if (s_t_down) {
        s_t_down = false;
        if (s_t_id > 0 && s_t_id != ID_SEEK) act(s_t_id, s_t_ux);
        s_t_id = -1;
    }
}

/* Over video: the bars are drawn by the CPU into buffers of their own when they change (the time once a
 * second), and put on each frame by the PPA */
static uint16_t *s_top, *s_bot;      /* TOP_H and BAR_H lines of SW */
static uint32_t s_bars_key = UINT32_MAX;

static void controls_over_video(void)
{
    if (!controls_shown() || !s_top || !s_bot) return;
    int64_t pos = clock_now(), dur = s_in.duration_us;
    bool t = papp_time_us() < s_toast_until;
    uint32_t key = (uint32_t)(pos / 1000000) << 9 | (uint32_t)s_gain << 2 | (t ? 2u : 0u) | (s_paused ? 1u : 0u);
    if (key != s_bars_key) {
        int st;
        uint16_t *mine = ui_pixels(&st);
        ui_target(s_top, SW);
        paint_top(true);
        ui_target(s_bot - (size_t)(SH - BAR_H) * SW, SW);    /* so that y SH - BAR_H is its first line */
        paint_bottom(pos, dur);
        ui_target(mine, st);
        s_bars_key = key;
    }
    uint16_t k = (uint16_t)(s_k16 * 16);
    papp_blit_t tb = { .pixels = s_top, .w = SW, .h = TOP_H, .format = PAPP_BLIT_RGB565, .scale_x = k, .scale_y = k };
    papp_disp_blit(s_surf, &tb);
    papp_blit_t bb = { .pixels = s_bot, .w = SW, .h = BAR_H, .format = PAPP_BLIT_RGB565, .scale_x = k, .scale_y = k,
                       .y = (int16_t)(s_vh - BAR_H * s_k16 / 16) };
    papp_disp_blit(s_surf, &bb);
}

/* ── Playing one file ───────────────────────────────────────────────────── */

typedef struct {
    int shown, dropped, skips, decoded;
    int speed, speed_max, speed_changes;   /* the decoder's PAPP_DEC_SPEED_* level */
    int64_t late_max;
    int64_t draw_us, draw_max;         /* drawing a frame (blit + present) */
    int64_t drop_pts[4];               /* the first drops, for the log */
} vstats_t;

static papp_dec_t *s_vd;
/* The video decode thread receives each frame and draws it into the surface's back buffer at once; the
 * main thread only presents it when it is due. The decoder's send() blocks while FFmpeg's frame threads
 * are busy (~19 ms a packet at 640x360), and a decoded frame is the decoder's memory only until the next
 * receive_frame (copying one out of PSRAM costs ~13 ms): drawn right away, the decoder goes on with the
 * next frame while this one waits for its time. The decoder is touched by the decode thread only.
 * The slot = a drawn frame waiting in the back buffer (set by the decode thread, emptied by main). */
static papp_dec_frame_t s_df;        /* the decode thread's latest frame (valid while the slot holds it) */
static volatile bool s_slot_full;
static volatile uint32_t s_slot_gen;
static volatile int64_t s_slot_pts;
static volatile uint32_t s_render_seq;   /* drawings of the slot's frame: main presents each new one */
static uint32_t s_shown_seq;
static volatile bool s_redraw;       /* main -> decoder: draw the slot's frame again (controls changed, paused) */
static papp_mutex_t *s_draw_lock;    /* drawing into the surface vs presenting it */
static papp_sem_t *s_slot_free;      /* main -> decoder: the slot was emptied */
static volatile bool s_skip_req;     /* main -> decoder: skip to the next keyframe */
static volatile uint32_t s_vdone_gen = UINT32_MAX;   /* the decoder gave its last frame of this gen */
static bool s_v_done;
static volatile bool s_prime;        /* the clock waits for the first frame (start, seek) */
static int64_t s_hold_until;         /* then a little longer, for the decoder to get ahead */
#define HOLD_US 150000
static void set_pause(bool p);
static volatile int64_t s_last_shown_us;   /* system time */
static vstats_t s_vs;

static bool slot_full(void) { return __atomic_load_n(&s_slot_full, __ATOMIC_ACQUIRE); }

static void slot_release(void)
{
    __atomic_store_n(&s_slot_full, false, __ATOMIC_RELEASE);
    papp_sem_give(s_slot_free);
}

static void seek_to(int64_t target)
{
    int64_t dur = s_in.duration_us;
    if (target > dur - 1000000) target = dur - 1000000;
    if (target < 0) target = 0;
    int64_t landed = target;
    papp_mutex_lock(s_dmx_lock);
    s_gen++;
    if (c->demux_seek(s_dm, target, &landed) != PAPP_E_OK) landed = target;
    papp_mutex_unlock(s_dmx_lock);
    s_skip_req = false;
    while (slot_full()) slot_release();  /* the decode thread flushes when it sees the new gen */
    s_v_done = false;
    queue_drain(s_qv);
    clock_set(landed);
    if (s_vd && !s_paused) { set_pause(true); s_prime = true; }
    s_hold_until = 0;
    s_last_shown_us = papp_time_us();
}

static void set_pause(bool p)
{
    if (p == s_paused) return;
    if (p) { s_pause_pos = clock_now(); s_paused = true; }
    else { clock_set(s_pause_pos); s_paused = false; }
    if (s_as) papp_audio_pause(s_as, p);
}

static void volume(int d)
{
    int v = s_gain + d;
    s_gain = v < 0 ? 0 : v > 100 ? 100 : v;
    if (s_as) papp_audio_set_gain(s_as, s_gain);
    toast("Volume %d%%", s_gain);
}

/* Buttons, keys and touch: true = something changed on screen */
static bool controls(uint32_t *prev, uint8_t *kprev)
{
    papp_gamepad_t g;
    uint32_t b = papp_input_gamepad(0, &g) ? g.buttons : 0;
    uint32_t down = b & ~*prev;
    *prev = b;
    static const uint16_t keys[] = { 0x2C, 0x28, 0x29, 0x50, 0x4F, 0x52, 0x51 };   /* space enter esc arrows */
    static const uint32_t as_btn[] = { PAPP_BTN_A, PAPP_BTN_A, PAPP_BTN_B, PAPP_BTN_LEFT, PAPP_BTN_RIGHT,
                                       PAPP_BTN_UP, PAPP_BTN_DOWN };
    uint8_t k = 0;
    for (int i = 0; i < 7; i++)
        if (papp_input_key_down(keys[i])) {
            k |= (uint8_t)(1u << i);
            if (!(*kprev & (1u << i))) down |= as_btn[i];
        }
    *kprev = k;
    s_act = 0;
    touch_poll();
    int64_t pos = clock_now(), dur = s_in.duration_us;
    bool changed = s_act || down;
    if (down) s_overlay_until = papp_time_us() + 3000000;
    if (down & (PAPP_BTN_A | PAPP_BTN_START)) { s_prime = false; s_hold_until = 0; set_pause(!s_paused); }
    if (down & PAPP_BTN_LEFT) seek_to(pos - 10000000);
    if (down & PAPP_BTN_RIGHT) seek_to(pos + 10000000);
    if (down & PAPP_BTN_L1) seek_to(pos - 60000000);
    if (down & PAPP_BTN_R1) seek_to(pos + 60000000);
    if (down & PAPP_BTN_UP) volume(10);
    if (down & PAPP_BTN_DOWN) volume(-10);
    if (down & PAPP_BTN_Y) { papp_ui_volume(); touch_reset(); }
    if (down & PAPP_BTN_B) s_quit_req = true;
    switch (s_act) {
    case ID_SCREEN:
        s_overlay_until = papp_time_us() < s_overlay_until ? 0 : papp_time_us() + 3000000;
        break;
    case ID_PLAY: s_prime = false; s_hold_until = 0; set_pause(!s_paused); s_overlay_until = papp_time_us() + 3000000; break;
    case ID_BACK: seek_to(pos - 10000000); s_overlay_until = papp_time_us() + 3000000; break;
    case ID_FWD: seek_to(pos + 10000000); s_overlay_until = papp_time_us() + 3000000; break;
    case ID_VOLDN: volume(-10); s_overlay_until = papp_time_us() + 3000000; break;
    case ID_VOLUP: volume(10); s_overlay_until = papp_time_us() + 3000000; break;
    case ID_CLOSE: s_quit_req = true; break;
    case ID_SEEK: {                  /* while dragging: seek a few times a second, not on every move */
        static int64_t next;
        int64_t now = papp_time_us();
        s_overlay_until = now + 3000000;
        if (now >= next && dur > 0) {
            int x = s_act_x < SEEK_X0 ? SEEK_X0 : s_act_x > SEEK_X1 ? SEEK_X1 : s_act_x;
            seek_to(dur * (x - SEEK_X0) / (SEEK_X1 - SEEK_X0));
            next = now + 250000;
        }
        break;
    }
    }
    return changed;
}

static int64_t s_t_yuv, s_t_bars, s_t_pres;   /* time in draw_video's parts */

/* A video frame into the surface's back buffer, the controls over it (the decode thread, s_draw_lock held) */
static void draw_video(const papp_dec_frame_t *f)
{
    if (f->w != s_vw || f->h != s_vh) {
        static bool failed;
        if (!failed && !surf_video(f->w, f->h)) failed = true;
    }
    int st;
    papp_disp_lock(s_surf, &st);
    int sc = 256, dx = 0, dy = 0;
    if (f->w != s_vw || f->h != s_vh) {  /* on the UI's surface: scaled to fit, centred (slower) */
        int sx = SW * 256 / f->w, sy = SH * 256 / f->h;
        sc = (sx < sy ? sx : sy) & ~15;
        if (sc < 16) sc = 16;
        int dw = f->w * sc / 256, dh = f->h * sc / 256;
        dx = (SW - dw) / 2 & ~1;      /* blit_yuv wants even positions */
        dy = (SH - dh) / 2 & ~1;
        if (dy > 0) { papp_disp_fill(s_surf, 0, 0, SW, dy, 0); papp_disp_fill(s_surf, 0, dy + dh, SW, SH - dy - dh, 0); }
        if (dx > 0) { papp_disp_fill(s_surf, 0, 0, dx, SH, 0); papp_disp_fill(s_surf, dx + dw, 0, SW - dx - dw, SH, 0); }
    }
    papp_yuv_t y = { .y = f->y, .u = f->u, .v = f->v, .w = f->w, .h = f->h, .stride_y = f->stride_y,
                     .stride_uv = f->stride_uv, .dx = (int16_t)dx, .dy = (int16_t)dy, .scale_x = (uint16_t)sc,
                     .scale_y = (uint16_t)sc, .flags = f->yuv_flags };
    int64_t t0 = papp_time_us();
    int br = papp_disp_blit_yuv(s_surf, &y);
    int64_t t1 = papp_time_us();
    static int logged;
    if (br != PAPP_E_OK && logged++ < 3)
        papp_log("player: blit_yuv %ux%u scale %d at %d,%d: %d\n", f->w, f->h, sc, dx, dy, br);
    controls_over_video();
    int64_t t2 = papp_time_us();
    s_t_yuv += t1 - t0;
    s_t_bars += t2 - t1;
}

/* Music: the tags, the time, the controls */
static void draw_music(void)
{
    ui_begin(s_surf);
    const char *title = s_in.title[0] ? s_in.title : s_name;
    ui_text_c(ui_large, SW / 2, 200, title, C_TEXT);
    if (s_in.artist[0]) ui_text_c(ui_med, SW / 2, 270, s_in.artist, C_DIM);
    if (s_in.album[0]) ui_text_c(ui_small, SW / 2, 320, s_in.album, C_FAINT);
    s_overlay_until = papp_time_us() + 3000000;   /* always shown */
    paint_top(false);
    paint_bottom(clock_now(), s_in.duration_us);
    paint_toast();
    ui_end(s_surf);
}

static void render_slot(void)
{
    papp_mutex_lock(s_draw_lock);
    int64_t t0 = papp_time_us();
    draw_video(&s_df);
    int64_t d = papp_time_us() - t0;
    s_vs.draw_us += d;
    if (d > s_vs.draw_max) s_vs.draw_max = d;
    s_render_seq++;
    papp_mutex_unlock(s_draw_lock);
}

/* Decoder speed: each second, more than 1 frame in 5 late = a level up (less deblocking); 3 s with none late =
 * a level down. Frames over 50 ms late count (as dropped frames do). */
#define SPEED_WINDOW_US 1000000
static bool s_has_speed;             /* the launcher has set_speed */
static int s_win_dec, s_win_late, s_win_ok;
static int64_t s_win_t0;

static void speed_set(int level)
{
    if (!s_has_speed || level == s_vs.speed) return;
    if (c->set_speed(s_vd, level) != PAPP_E_OK) { s_has_speed = false; return; }   /* an older module */
    papp_log("player: decoder speed %d -> %d at %.1f s\n", s_vs.speed, level, clock_now() / 1e6);
    s_vs.speed = level;
    s_vs.speed_changes++;
    if (level > s_vs.speed_max) s_vs.speed_max = level;
}

static void speed_count(int64_t late)
{
    int64_t now = papp_time_us();
    if (!s_win_t0) s_win_t0 = now;
    s_win_dec++;
    if (late > 50000) s_win_late++;
    if (now - s_win_t0 < SPEED_WINDOW_US) return;
    if (s_win_late * 5 > s_win_dec) {
        s_win_ok = 0;
        if (s_vs.speed < PAPP_DEC_SPEED_NO_DEBLOCK) speed_set(s_vs.speed + 1);
    } else if (s_win_late == 0 && ++s_win_ok >= 3) {
        s_win_ok = 0;
        if (s_vs.speed > PAPP_DEC_SPEED_FULL) speed_set(s_vs.speed - 1);
    }
    s_win_dec = s_win_late = 0;
    s_win_t0 = now;
}

static int vdec_thread(void *arg)
{
    (void)arg;
    uint32_t dgen = UINT32_MAX;
    bool eof_sent = false, skipping = false, have_pend = false;
    pkt_t pend = { 0 };
    while (!s_stop) {
        uint32_t g = s_gen;
        if (g != dgen) {             /* a seek (the main thread emptied the slot) */
            if (slot_full()) { papp_sem_take(s_slot_free, 5); continue; }
            c->flush(s_vd);
            dgen = g;
            eof_sent = skipping = false;
            if (have_pend) { pkt_free(&pend); have_pend = false; }
        }
        if (s_skip_req) { s_skip_req = false; skipping = true; }
        if (slot_full() && s_redraw && s_slot_gen == dgen) {
            s_redraw = false;
            render_slot();
            continue;
        }
        if (!slot_full()) {
            int r = c->receive_frame(s_vd, &s_df);
            if (r == 1) {
                if (s_gen != dgen) continue;   /* stale: flushed on the next pass */
                s_vs.decoded++;
                int64_t late = clock_now() - s_df.pts, now = papp_time_us();
                if (!s_paused && !s_prime) {
                    speed_count(late);
                    if (late > 1000000) {      /* far behind: on to the next keyframe */
                        skipping = true;
                        s_vs.skips++;
                        continue;
                    }
                    if (late > 50000 && now - s_last_shown_us < 250000) {   /* late: not drawn */
                        if (s_vs.dropped < 4) s_vs.drop_pts[s_vs.dropped] = s_df.pts / 1000 << 16 | (late / 1000 & 0xFFFF);
                        s_vs.dropped++;
                        continue;
                    }
                }
                s_redraw = false;
                render_slot();
                s_slot_pts = s_df.pts;
                s_slot_gen = dgen;
                __atomic_store_n(&s_slot_full, true, __ATOMIC_RELEASE);
                continue;
            }
            if (r == PAPP_E_EOF) {
                s_vdone_gen = dgen;
                papp_sem_take(s_slot_free, 10);
                continue;
            }
        }
        if (eof_sent) { papp_sem_take(s_slot_free, 5); continue; }
        pkt_t p;
        if (have_pend) { p = pend; have_pend = false; }
        else if (!papp_queue_recv(s_qv, &p, 10)) continue;
        if (p.gen != dgen) { pkt_free(&p); continue; }
        if (p.eof) {
            c->send(s_vd, NULL, 0, 0);
            eof_sent = true;
            continue;
        }
        if (skipping) {
            /* behind: to the next keyframe that is not late itself, unless nothing showed for 2 s (a decoder
             * too slow for even its keyframes: show those) */
            if (!p.key || (p.pts < clock_now() - 300000 && papp_time_us() - s_last_shown_us < 2000000)) {
                pkt_free(&p);
                continue;
            }
            if (slot_full()) { pend = p; have_pend = true; papp_sem_take(s_slot_free, 5); continue; }
            c->flush(s_vd);              /* the slot is empty: the decoder's frame is not in use */
            skipping = false;
        }
        int r = c->send(s_vd, p.data, p.len, p.pts);
        if (r == PAPP_E_LIMIT) {     /* output waiting: received once the slot is empty */
            pend = p;
            have_pend = true;
            if (slot_full()) papp_sem_take(s_slot_free, 5);
            continue;
        }
        pkt_free(&p);
    }
    if (have_pend) pkt_free(&pend);
    return 0;
}

/* One step of the video on the main thread: the drawn frame presented when it is due. Returns true when
 * it did something. */
static bool video_step(void)
{
    if (!slot_full()) {
        if (s_vdone_gen == s_gen) s_v_done = true;
        return false;
    }
    if (s_slot_gen != s_gen) { slot_release(); return true; }   /* from before a seek */
    uint32_t seq = s_render_seq;
    if (s_prime) {                   /* the first frame (start, seek): shown at once, and the clock held a
                                      * little longer: the decoder starts behind (its threads fill first) */
        s_prime = false;
        papp_mutex_lock(s_draw_lock);
        papp_disp_present(s_surf);
        papp_mutex_unlock(s_draw_lock);
        s_shown_seq = seq;
        s_vs.shown++;
        s_last_shown_us = papp_time_us();
        s_hold_until = s_last_shown_us + HOLD_US;
        slot_release();
        return true;
    }
    if (s_hold_until) {
        if (papp_time_us() < s_hold_until) return false;
        s_hold_until = 0;
        if (s_paused) set_pause(false);
        s_last_shown_us = papp_time_us();
    }
    if (s_paused) {                  /* shown once, again after each redraw */
        if (seq != s_shown_seq) {
            papp_mutex_lock(s_draw_lock);
            papp_disp_present(s_surf);
            papp_mutex_unlock(s_draw_lock);
            s_shown_seq = seq;
        }
        return false;
    }
    int64_t late = clock_now() - s_slot_pts;
    if (late < -2000) return false;  /* not yet */
    if (late > 1000000) { s_skip_req = true; s_vs.skips++; slot_release(); return true; }
    if (seq != s_shown_seq) {        /* not yet presented while paused */
        int64_t t0 = papp_time_us();
        papp_mutex_lock(s_draw_lock);
        papp_disp_present(s_surf);
        papp_mutex_unlock(s_draw_lock);
        s_t_pres += papp_time_us() - t0;
        s_shown_seq = seq;
        s_vs.shown++;
        if (late > s_vs.late_max) s_vs.late_max = late;
    }
    s_last_shown_us = papp_time_us();
    slot_release();
    return true;
}

static void log_stats(const char *when)
{
    papp_log("player: %s at %.1f s: %d decoded, %d shown, %d dropped, %d skips, latest %lld ms, a-v %lld ms, "
             "draw %lld ms avg / %lld max, speed %d (max %d, %d changes)\n",
             when, clock_now() / 1e6, s_vs.decoded, s_vs.shown, s_vs.dropped, s_vs.skips, s_vs.late_max / 1000,
             s_av_diff / 1000, s_vs.shown ? s_vs.draw_us / s_vs.shown / 1000 : 0, s_vs.draw_max / 1000,
             s_vs.speed, s_vs.speed_max, s_vs.speed_changes);
    if (s_vs.shown)
        papp_log("player:   draw: blit_yuv %lld ms, bars %lld ms, present %lld ms a frame\n", s_t_yuv / s_vs.shown / 1000,
                 s_t_bars / s_vs.shown / 1000, s_t_pres / s_vs.shown / 1000);
    for (int i = 0; i < 4 && i < s_vs.dropped; i++)
        papp_log("player:   drop: pts %lld ms, %lld ms late\n", s_vs.drop_pts[i] >> 16, s_vs.drop_pts[i] & 0xFFFF);
}

/* Plays path; returns 0 when it played (to the end or until closed), < 0 when it could not */
static int play(const char *path, int secs, int64_t seek_s, int64_t pause_at)
{
    const char *sl = strrchr(path, '/');
    s_name = sl ? sl + 1 : path;
    int r = c->demux_open(path, &s_dm, &s_in);
    if (r != PAPP_E_OK) {
        papp_ui_message("Media Player", r == PAPP_E_UNSUPPORTED ? "This file's format is not supported."
                                                                 : "The file could not be opened.");
        return -1;
    }
    papp_demux_track_t *vt = s_in.video >= 0 ? &s_in.track[s_in.video] : NULL;
    papp_demux_track_t *at = s_in.audio >= 0 ? &s_in.track[s_in.audio] : NULL;
    papp_log("player: %s: %s%.4s %ux%u %.2f fps, %s%.4s %u Hz x%u, %.1f s\n", s_name, vt ? "" : "no video ",
             vt ? vt->fourcc : "", vt ? vt->width : 0, vt ? vt->height : 0, vt ? vt->fps_x1000 / 1000.0 : 0,
             at ? "" : "no audio ", at ? at->fourcc : "", at ? (unsigned)at->rate : 0, at ? at->channels : 0,
             s_in.duration_us / 1e6);
    const char *why = NULL;
    if (!vt && !at) why = "No video or audio this player can decode.";
    if (vt && vt->codec != PAPP_CODEC_H264) {
        papp_log("player: video %.4s: not decoded\n", vt->fourcc);
        if (!at) why = "This video's format is not supported (H.264 only).";
        vt = NULL;
        s_in.video = -1;
    }
    if (vt) {
        papp_dec_cfg_t cfg = { .codec = PAPP_CODEC_H264, .cores = 2, .prio = PAPP_PRIO_LOW, .extra = vt->extra,
                               .extra_len = vt->extra_len };
        r = c->open(&cfg, &s_vd);
        if (r != PAPP_E_OK) {
            why = r == PAPP_E_UNSUPPORTED ? "Videos need the H.264 decoder: install it from the Store (Tools)."
                                          : "The video decoder did not start.";
            s_vd = NULL;
        }
    }
    if (!why && at) {
        papp_dec_cfg_t cfg = { .codec = at->codec, .extra = at->extra, .extra_len = at->extra_len };
        if (c->open(&cfg, &s_ad) != PAPP_E_OK) {
            papp_log("player: audio %.4s: no decoder\n", at->fourcc);
            s_ad = NULL;
            s_in.audio = -1;
            at = NULL;
            if (!vt) why = "This file's sound format is not supported.";
        }
    }
    if (why) {
        if (s_vd) c->close(s_vd);
        if (s_ad) c->close(s_ad);
        s_vd = s_ad = NULL;
        c->demux_close(s_dm);
        papp_ui_message("Media Player", why);
        return -1;
    }

    s_stop = false;
    s_gen = 0;
    s_eof_gen = s_audio_done_gen = UINT32_MAX;
    s_paused = false;
    s_skip_req = s_redraw = false;
    s_slot_full = false;
    s_render_seq = s_shown_seq = 0;
    s_vdone_gen = UINT32_MAX;
    s_v_done = !vt;
    s_quit_req = false;
    s_av_diff = 0;
    s_bars_key = UINT32_MAX;
    surf_ui();
    touch_reset();
    memset(&s_vs, 0, sizeof(s_vs));
    s_win_dec = s_win_late = s_win_ok = 0;
    s_win_t0 = 0;
    s_t_yuv = s_t_bars = s_t_pres = 0;
    s_dmx_lock = papp_mutex_create(false);
    s_qv = papp_queue_create(48, sizeof(pkt_t));
    s_qa = papp_queue_create(96, sizeof(pkt_t));
    s_slot_free = papp_sem_create(0, 1);
    s_draw_lock = papp_mutex_create(false);
    if (seek_s > 0) {
        int64_t landed = 0;
        c->demux_seek(s_dm, seek_s, &landed);
        clock_set(landed);
    } else {
        clock_set(0);
    }
    papp_thread_cfg_t rc = { .name = "pl_read", .stack_size = 6144, .prio = PAPP_PRIO_HIGH, .core = -1 };
    papp_thread_t *rt = papp_thread_create(reader, NULL, &rc);
    papp_thread_t *athr = NULL;
    if (at) {
        papp_thread_cfg_t ac = { .name = "pl_audio", .stack_size = 8192, .prio = PAPP_PRIO_HIGH, .core = -1 };
        athr = papp_thread_create(audio_thread, NULL, &ac);
    }
    papp_thread_t *vthr = NULL;
    if (vt) {
        papp_thread_cfg_t vc = { .name = "pl_video", .stack_size = 8192, .prio = PAPP_PRIO_NORMAL, .core = -1 };
        vthr = papp_thread_create(vdec_thread, NULL, &vc);
    }
    s_last_shown_us = papp_time_us();
    s_overlay_until = papp_time_us() + 3000000;
    s_prime = false;
    s_hold_until = 0;
    if (vt) { set_pause(true); s_prime = true; }

    int64_t t_start = papp_time_us(), t_log = t_start + 5000000, t_music = 0;
    uint32_t prev = 0;
    uint8_t kprev = 0;
    bool paused_once = false;
    int64_t t_ctl = 0;
    for (;;) {
        if (papp_exit_requested() || s_quit_req) break;
        if (secs > 0 && papp_time_us() - t_start >= (int64_t)secs * 1000000) break;
        if (pause_at > 0 && !paused_once && clock_now() >= pause_at) {   /* test: pause 2 s */
            paused_once = true;
            set_pause(true);
            papp_delay_ms(2000);
            set_pause(false);
        }
        bool changed = false;
        int64_t tc = papp_time_us();
        if (tc >= t_ctl) {           /* input 50 times a second: reading the touch panel takes ~1.5 ms */
            changed = controls(&prev, &kprev);
            t_ctl = tc + 20000;
        }
        if (vt) {
            if (changed && s_paused) s_redraw = true;   /* the controls over the still frame */
            if (!video_step()) papp_delay_ms(s_v_done ? 20 : 1);
        } else {
            int64_t now = papp_time_us();
            if (changed || now >= t_music) {
                draw_music();
                t_music = now + 100000;
            } else {
                papp_delay_ms(10);
            }
        }
        bool v_end = !vt || s_v_done, a_end = !at || s_audio_done_gen == s_gen;
        if (v_end && a_end) break;
        if (papp_time_us() >= t_log) {
            log_stats("playing");
            t_log += 5000000;
        }
    }
    log_stats("stopped");
    bool kept_up = !vt || (s_vs.skips == 0 && s_vs.dropped <= s_vs.decoded / 20);

    s_stop = true;
    while (slot_full()) slot_release();
    if (vthr) papp_thread_join(vthr, 3000, NULL);
    if (rt) papp_thread_join(rt, 3000, NULL);
    if (athr) papp_thread_join(athr, 3000, NULL);
    queue_drain(s_qv);
    queue_drain(s_qa);
    papp_mutex_destroy(s_draw_lock);
    s_draw_lock = NULL;
    papp_sem_destroy(s_slot_free);
    s_slot_free = NULL;
    papp_queue_destroy(s_qv);
    papp_queue_destroy(s_qa);
    papp_mutex_destroy(s_dmx_lock);
    s_qv = s_qa = NULL;
    if (s_as) papp_audio_close(s_as);
    s_as = NULL;
    if (s_vd) c->close(s_vd);
    if (s_ad) c->close(s_ad);
    s_vd = s_ad = NULL;
    c->demux_close(s_dm);
    s_dm = NULL;
    surf_ui();                       /* back to the UI's surface */
    return kept_up ? 0 : 1;
}

int main(int argc, char **argv)
{
    c = papp_codc();
    if (!c || c->hdr.version < 2 || c->hdr.size < offsetof(papp_if_codc_t, set_speed)) {
        papp_ui_message("Media Player", "This player needs launcher 0.40 or newer: update it in Settings.");
        return 2;
    }
    s_has_speed = c->hdr.size >= offsetof(papp_if_codc_t, set_speed) + sizeof(c->set_speed);
    s_surf = ui_open();
    if (!s_surf) return 5;
    s_top = papp_alloc((size_t)SW * TOP_H * 2, PAPP_MEM_LARGE | PAPP_MEM_DMA, 64);
    s_bot = papp_alloc((size_t)SW * BAR_H * 2, PAPP_MEM_LARGE | PAPP_MEM_DMA, 64);
    if (argc > 1) {                  /* test run: <file> [secs] [seek=S] [pause=S] */
        int secs = argc > 2 ? atoi(argv[2]) : 0;
        int64_t seek_s = 0, pause_at = 0;
        for (int i = 3; i < argc; i++) {
            if (!strncmp(argv[i], "seek=", 5)) seek_s = (int64_t)(atof(argv[i] + 5) * 1e6);
            if (!strncmp(argv[i], "pause=", 6)) pause_at = (int64_t)(atof(argv[i] + 6) * 1e6);
        }
        int r = play(argv[1], secs, seek_s, pause_at);
        papp_free(s_top);
        papp_free(s_bot);
        return r < 0 ? 3 : r;
    }
    papp_pick_cfg_t cfg = { .title = "Media Player", .root = "/sd", .extensions = EXTS };
    while (!papp_exit_requested()) {
        papp_pick_result_t res;
        if (papp_ui_pick_file(&cfg, &res) == PAPP_PICK_CANCEL) break;
        play(res.path, 0, 0, 0);
        touch_reset();
    }
    papp_free(s_top);
    papp_free(s_bot);
    return 0;
}
