/*
 * Camera: live preview from the board's camera (CAM interface, launcher 0.39+), photos and videos into
 * /sd/DCIM. Touch the buttons on the right (close, shutter, record, settings), or A = photo (IMG_nnnn.jpg),
 * Y = start / stop recording (VID_nnnn.mp4), X / SELECT = settings, B / START = quit.
 * Settings (panel on the left, kept in /sd/config/camera.txt):
 *   Picture (CAM v2 control_set): exposure auto / manual (shutter, gain), exposure +/-, white balance auto /
 *   hold, warmth, brightness, contrast, saturation, hue, sharpness.
 *   Video: video size, video quality, sound, photo quality, mirror preview, fill screen, grid.
 *   In the panel: UP / DOWN = row, LEFT / RIGHT = value, A = switch, L1 / R1 = tab, B / X = close.
 * Args (tests, settings not saved): [secs] (0 = until B / START), then any of: fill mirror rgb
 *   photo  = a photo after 1 s        rec = record from the start to the end of secs
 *   WxH    = the videos' size, e.g. 960x540 (default: the camera's; 1/2 .. 1 of it, even)
 *   bufs=N = camera buffers   nopreview = no preview (the recorder gets all of PSRAM's bandwidth)
 *   panel  = settings open    ctl=ID:VALUE = a picture control (repeatable)
 */
#include "papp/papp.h"
#include "edu_ui.h"                  /* built with UI_W=1024 UI_H=600 (build.py) */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

PAPP_MANIFEST(.id = "tool.camera", .name = "Camera", .version = PAPP_APP_VERSION, .main_stack = 16384);

#define DIR      "/sd/DCIM"
#define CFG_DIR  "/sd/config"
#define CFG      CFG_DIR "/camera.txt"
#define SW UI_W
#define SH UI_H

static const papp_if_cam_t *cam;
static papp_cam_info_t ci;
static bool s_ctl;                   /* CAM v2: picture controls */

/* ── Settings ───────────────────────────────────────────────────────────── */

enum { K_SLIDER, K_CHOICE, K_TOGGLE };
typedef struct {
    const char *key, *name;
    uint8_t kind;
    int16_t min, max, step, def;
    int8_t ctrl;                     /* PAPP_CAM_CTRL_*, 0 = the app's own, -1 = special */
    const char *const *labels;       /* K_CHOICE */
} row_t;

static const char *const k_ae[] = { "Manual", "Auto" };
static const char *const k_wb[] = { "Hold", "Auto" };
static const char *const k_size[] = { "Full", "1280x720", "960x540", "800x450", "640x360" };
static const uint16_t k_size_wh[][2] = { { 0, 0 }, { 1280, 720 }, { 960, 540 }, { 800, 450 }, { 640, 360 } };
static const char *const k_vq[] = { "Low", "Normal", "High" };
static const char *const k_pq[] = { "Normal", "High", "Best" };
static const int k_pq_val[] = { 80, 90, 97 };
static const int k_shutter[] = { 30, 50, 60, 100, 125, 250, 500, 1000, 2000, 4000 };   /* 1/x s */
#define NSHUT ((int)(sizeof(k_shutter) / sizeof(k_shutter[0])))
static const int k_gain[] = { 100, 150, 200, 300, 400, 600, 800, 1200, 1600 };           /* x100 */
#define NGAIN ((int)(sizeof(k_gain) / sizeof(k_gain[0])))

enum { R_AE, R_EV, R_SHUT, R_GAIN, R_AWB, R_WARM, R_BRIGHT, R_CONTRAST, R_SAT, R_HUE, R_SHARP, NPIC };
static const row_t k_pic[NPIC] = {
    [R_AE]       = { "auto_exposure", "Exposure",   K_CHOICE, 0, 1, 1, 1, PAPP_CAM_CTRL_AUTO_EXPOSURE, k_ae },
    [R_EV]       = { "ev",            "Exposure +/-", K_SLIDER, -20, 20, 5, 0, PAPP_CAM_CTRL_EV, NULL },
    [R_SHUT]     = { "shutter",       "Shutter",    K_SLIDER, 0, NSHUT - 1, 1, 2, -1, NULL },
    [R_GAIN]     = { "gain",          "Gain",       K_SLIDER, 0, NGAIN - 1, 1, 0, -1, NULL },
    [R_AWB]      = { "auto_wb",       "White bal.", K_CHOICE, 0, 1, 1, 1, PAPP_CAM_CTRL_AUTO_WB, k_wb },
    [R_WARM]     = { "warmth",        "Warmth",     K_SLIDER, -100, 100, 10, 0, PAPP_CAM_CTRL_WARMTH, NULL },
    [R_BRIGHT]   = { "brightness",    "Brightness", K_SLIDER, -100, 100, 10, 0, PAPP_CAM_CTRL_BRIGHTNESS, NULL },
    [R_CONTRAST] = { "contrast",      "Contrast",   K_SLIDER, -100, 100, 10, 0, PAPP_CAM_CTRL_CONTRAST, NULL },
    [R_SAT]      = { "saturation",    "Saturation", K_SLIDER, -100, 100, 10, 0, PAPP_CAM_CTRL_SATURATION, NULL },
    [R_HUE]      = { "hue",           "Hue",        K_SLIDER, -180, 180, 15, 0, PAPP_CAM_CTRL_HUE, NULL },
    [R_SHARP]    = { "sharpness",     "Sharpness",  K_SLIDER, -100, 100, 10, 0, PAPP_CAM_CTRL_SHARPNESS, NULL },
};

enum { V_SIZE, V_QUAL, V_SOUND, V_PHOTO, V_MIRROR, V_FILL, V_GRID, NVID };
static const row_t k_vid[NVID] = {
    [V_SIZE]   = { "video_size",    "Video size",    K_CHOICE, 0, 4, 1, 0, 0, k_size },
    [V_QUAL]   = { "video_quality", "Video quality", K_CHOICE, 0, 2, 1, 1, 0, k_vq },
    [V_SOUND]  = { "sound",         "Sound",         K_TOGGLE, 0, 1, 1, 1, 0, NULL },
    [V_PHOTO]  = { "photo_quality", "Photo quality", K_CHOICE, 0, 2, 1, 1, 0, k_pq },
    [V_MIRROR] = { "mirror",        "Mirror preview", K_TOGGLE, 0, 1, 1, 0, 0, NULL },
    [V_FILL]   = { "fill",          "Fill screen",   K_TOGGLE, 0, 1, 1, 0, 0, NULL },
    [V_GRID]   = { "grid",          "Grid",          K_TOGGLE, 0, 1, 1, 0, 0, NULL },
};

static int s_pic[NPIC], s_vid[NVID];
static bool s_dirty;                 /* changed in the panel: saved */

static void defaults(int tab)
{
    if (tab == 0) for (int i = 0; i < NPIC; i++) s_pic[i] = k_pic[i].def;
    else for (int i = 0; i < NVID; i++) s_vid[i] = k_vid[i].def;
}

static void load(void)
{
    defaults(0);
    defaults(1);
    FILE *f = fopen(CFG, "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        int v = atoi(eq + 1);
        for (int i = 0; i < NPIC; i++)
            if (!strcmp(line, k_pic[i].key) && v >= k_pic[i].min && v <= k_pic[i].max) s_pic[i] = v;
        for (int i = 0; i < NVID; i++)
            if (!strcmp(line, k_vid[i].key) && v >= k_vid[i].min && v <= k_vid[i].max) s_vid[i] = v;
    }
    fclose(f);
}

static void save(void)
{
    if (!s_dirty) return;
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG, "w");
    if (!f) return;
    fprintf(f, "# Camera app settings\n");
    for (int i = 0; i < NPIC; i++) fprintf(f, "%s=%d\n", k_pic[i].key, s_pic[i]);
    for (int i = 0; i < NVID; i++) fprintf(f, "%s=%d\n", k_vid[i].key, s_vid[i]);
    fclose(f);
    s_dirty = false;
}

static int ctl_get(int id, papp_cam_ctrl_t *c)
{
    memset(c, 0, sizeof(*c));
    return s_ctl ? cam->control_get(id, c) : PAPP_E_UNSUPPORTED;
}

/* The nearest list entry to a value */
static int nearest(const int *list, int n, int v, bool inverse)
{
    int best = 0;
    float bd = 1e30f;
    for (int i = 0; i < n; i++) {
        float d = inverse ? fabsf(1e6f / list[i] - v) : fabsf((float)list[i] - v);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

/* A picture setting to the camera */
static void apply_pic(int r)
{
    if (!s_ctl) return;
    bool manual = !s_pic[R_AE];
    papp_cam_ctrl_t c;
    switch (r) {
    case R_AE:
        if (manual) {                    /* set shutter and gain first: the switch takes them */
            apply_pic(R_SHUT);
            apply_pic(R_GAIN);
        }
        cam->control_set(PAPP_CAM_CTRL_AUTO_EXPOSURE, s_pic[R_AE]);
        break;
    case R_SHUT: {
        int us = 1000000 / k_shutter[s_pic[R_SHUT]];
        if (ctl_get(PAPP_CAM_CTRL_EXPOSURE, &c) == PAPP_E_OK && c.max > 0) {
            if (us > c.max) us = c.max;
            if (us < c.min) us = c.min;
        }
        cam->control_set(PAPP_CAM_CTRL_EXPOSURE, us);
        break;
    }
    case R_GAIN: {
        int g = k_gain[s_pic[R_GAIN]];
        if (ctl_get(PAPP_CAM_CTRL_GAIN, &c) == PAPP_E_OK && c.max > 0) {
            if (g > c.max) g = c.max;
            if (g < c.min) g = c.min;
        }
        cam->control_set(PAPP_CAM_CTRL_GAIN, g);
        break;
    }
    default:
        if (k_pic[r].ctrl > 0) {
            int e = cam->control_set(k_pic[r].ctrl, s_pic[r]);
            if (e != PAPP_E_OK) papp_log("camera: control %d = %d -> %d\n", k_pic[r].ctrl, s_pic[r], e);
        }
    }
}

static void apply_all(void)
{
    for (int r = 0; r < NPIC; r++)
        if (r != R_SHUT && r != R_GAIN) apply_pic(r);   /* R_AE sets those when manual */
}

/* ── On-screen buttons: ARGB8888 pictures drawn once, blitted by the PPA on top of the preview ── */

#define BTN 96                      /* shutter / record */
#define CLS 64                      /* close / settings */
#define BTN_X (SW - BTN - 24)
#define SHUT_Y (SH / 2 - BTN - 16)
#define REC_Y (SH / 2 + 16)
#define CLS_X (SW - CLS - 40)
#define CLS_Y 24
#define GEAR_Y (SH - CLS - 24)
#define PANEL_W 512

enum { ID_TAB = 100, ID_RESET = 102, ID_SHUTTER = 120, ID_REC, ID_CLOSE, ID_GEAR };

static uint32_t *s_shutter, *s_rec_idle, *s_rec_on, *s_close, *s_gear;

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* Coverage of a pixel by a disc of radius r around the centre (1-pixel soft edge) */
static float disc(float d, float r) { return clamp01(r - d + 0.5f); }

static void put(uint32_t *px, int i, float a, uint32_t rgb)
{
    /* over: a on top of what is there */
    uint32_t o = px[i];
    float oa = (o >> 24) / 255.0f, na = a + oa * (1 - a);
    if (na <= 0) return;
    uint32_t c = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        float v = (((rgb >> sh) & 255) * a + ((o >> sh) & 255) * oa * (1 - a)) / na;
        c |= (uint32_t)(v + 0.5f) << sh;
    }
    px[i] = c | (uint32_t)(na * 255 + 0.5f) << 24;
}

/* kind 0 = shutter (white ring + white disc), 1 = record (ring + red disc), 2 = stop (ring + red square) */
static uint32_t *make_button(int kind)
{
    uint32_t *px = calloc(BTN * BTN, 4);
    if (!px) return NULL;
    float c = (BTN - 1) / 2.0f;
    for (int y = 0; y < BTN; y++)
        for (int x = 0; x < BTN; x++) {
            int i = y * BTN + x;
            float d = sqrtf((x - c) * (x - c) + (y - c) * (y - c));
            put(px, i, disc(d, 46) * 0.35f, 0x000000);                       /* shade behind */
            put(px, i, disc(d, 45) - disc(d, 39), 0xFFFFFF);                 /* ring */
            if (kind == 0) put(px, i, disc(d, 34), 0xFFFFFF);
            if (kind == 1) put(px, i, disc(d, 33), 0xE02020);
            if (kind == 2) {
                float e = fmaxf(fabsf(x - c), fabsf(y - c));
                put(px, i, clamp01(18.5f - e), 0xE02020);
            }
        }
    return px;
}

/* kind 0 = close (X), 1 = settings (gear) */
static uint32_t *make_small(int kind)
{
    uint32_t *px = calloc(CLS * CLS, 4);
    if (!px) return NULL;
    float c = (CLS - 1) / 2.0f;
    for (int y = 0; y < CLS; y++)
        for (int x = 0; x < CLS; x++) {
            int i = y * CLS + x;
            float dx = x - c, dy = y - c, d = sqrtf(dx * dx + dy * dy);
            put(px, i, disc(d, 30) * 0.45f, 0x000000);
            if (kind == 0) {
                /* an X: distance to the two diagonals, inside a 13-pixel half length */
                float l1 = fabsf(dx - dy) * 0.7071f, l2 = fabsf(dx + dy) * 0.7071f;
                float in = clamp01(13.5f - fmaxf(fabsf(dx), fabsf(dy)));
                put(px, i, clamp01(2.5f - fminf(l1, l2)) * in, 0xFFFFFF);
            } else {
                /* a gear: 8 teeth around a ring with a hole */
                float a = atan2f(dy, dx);
                float t = 0.5f + 0.5f * cosf(a * 8);
                float r = 13.0f + 4.5f * clamp01((t - 0.35f) * 4.0f);
                put(px, i, disc(d, r) - disc(d, 6), 0xFFFFFF);
            }
        }
    return px;
}

static void draw_pic(papp_surface_t *s, const uint32_t *px, int size, int x, int y)
{
    if (!px) return;
    papp_blit_t b = { .pixels = px, .w = size, .h = size, .format = PAPP_BLIT_ARGB8888, .x = x, .y = y };
    papp_disp_blit(s, &b);
}

/* ── Panel ─────────────────────────────────────────────────────────────── */

static bool s_panel;
static bool s_paint = true;                /* the panel's picture is out of date */
static int s_tab, s_focus;
static int s_photo_req, s_rec_req, s_quit;
static char s_toast[64];
static int64_t s_toast_until;

static void toast(const char *fmt, int v)
{
    snprintf(s_toast, sizeof(s_toast), fmt, v);
    s_toast_until = papp_time_us() + 2500000;
}

static const row_t *rows(int *n)
{
    *n = s_tab == 0 ? NPIC : NVID;
    return s_tab == 0 ? k_pic : k_vid;
}

static int *vals(void) { return s_tab == 0 ? s_pic : s_vid; }

static bool row_enabled(int r)
{
    if (s_tab == 0) {
        if (!s_ctl) return false;
        if (r == R_EV) return s_pic[R_AE];
        if (r == R_SHUT || r == R_GAIN) return !s_pic[R_AE];
        return true;
    }
    if (r == V_SOUND) return ci.mic;
    return true;
}

static void changed(int r)
{
    s_dirty = true;
    if (s_tab != 0) return;
    if (r == R_AE && !s_pic[R_AE]) {             /* to manual: start from what auto runs with now */
        papp_cam_ctrl_t c;
        if (ctl_get(PAPP_CAM_CTRL_EXPOSURE, &c) == PAPP_E_OK && c.value > 0)
            s_pic[R_SHUT] = nearest(k_shutter, NSHUT, c.value, true);
        if (ctl_get(PAPP_CAM_CTRL_GAIN, &c) == PAPP_E_OK && c.value > 0)
            s_pic[R_GAIN] = nearest(k_gain, NGAIN, c.value, false);
    }
    apply_pic(r);
}

static void set_row(int r, int v)
{
    int n;
    const row_t *rw = &rows(&n)[r];
    if (v < rw->min) v = rw->kind == K_CHOICE ? rw->max : rw->min;      /* choices wrap around */
    if (v > rw->max) v = rw->kind == K_CHOICE ? rw->min : rw->max;
    int *val = vals();
    if (val[r] == v) return;
    val[r] = v;
    changed(r);
}

static void step_row(int r, int dir)
{
    int n;
    const row_t *rw = &rows(&n)[r];
    if (!row_enabled(r)) return;
    if (rw->kind == K_TOGGLE) set_row(r, !vals()[r]);
    else set_row(r, vals()[r] + dir * rw->step);
}

#define ROW_Y0  72
#define ROW_H   44
#define TRACK_X 200
#define TRACK_W 200

static void act(int id, int x)
{
    s_paint = true;
    if (id == ID_SHUTTER) s_photo_req = 1;
    else if (id == ID_REC) s_rec_req = 1;
    else if (id == ID_CLOSE) s_quit = 1;
    else if (id == ID_GEAR) {
        s_panel = !s_panel;
        if (!s_panel) save();
    } else if (!s_panel) {
        return;
    } else if (id == ID_TAB || id == ID_TAB + 1) {
        s_tab = id - ID_TAB;
        s_focus = 0;
    } else if (id == ID_RESET) {
        defaults(s_tab);
        s_dirty = true;
        if (s_tab == 0) apply_all();
    } else if (id >= 1 && id <= 20) {
        int r = id - 1, n;
        const row_t *rw = &rows(&n)[r];
        if (r >= n || !row_enabled(r)) return;
        s_focus = r;
        if (rw->kind == K_TOGGLE) set_row(r, !vals()[r]);
        else if (rw->kind == K_CHOICE) set_row(r, vals()[r] + (x < TRACK_X + TRACK_W / 2 ? -1 : 1));
        else {
            float t = (x - TRACK_X) / (float)TRACK_W;
            int steps = (rw->max - rw->min) / rw->step;
            int k = (int)lroundf(clamp01(t) * steps);
            set_row(r, rw->min + k * rw->step);
        }
    }
}

/* The value as text */
static void value_text(int r, char *buf, size_t n)
{
    int v = vals()[r];
    papp_cam_ctrl_t c;
    if (s_tab == 1) {
        const row_t *rw = &k_vid[r];
        if (rw->kind == K_CHOICE) snprintf(buf, n, "%s", rw->labels[v]);
        else snprintf(buf, n, "%s", r == V_SOUND && !ci.mic ? "no mic" : "");
        return;
    }
    switch (r) {
    case R_AE: case R_AWB: snprintf(buf, n, "%s", k_pic[r].labels[v]); break;
    case R_EV: if (v) snprintf(buf, n, "%+.1f", v / 10.0); else snprintf(buf, n, "0"); break;
    case R_SHUT:
        if (s_pic[R_AE] && ctl_get(PAPP_CAM_CTRL_EXPOSURE, &c) == PAPP_E_OK && c.value > 0)
            snprintf(buf, n, "1/%d", (int)lroundf(1e6f / c.value));       /* auto: what it runs with */
        else snprintf(buf, n, "1/%d", k_shutter[v]);
        break;
    case R_GAIN:
        if (s_pic[R_AE] && ctl_get(PAPP_CAM_CTRL_GAIN, &c) == PAPP_E_OK && c.value > 0)
            snprintf(buf, n, "x%.1f", c.value / 100.0);
        else snprintf(buf, n, "x%.1f", k_gain[v] / 100.0);
        break;
    default: if (v) snprintf(buf, n, "%+d", v); else snprintf(buf, n, "0");
    }
}

/* paint = draw it (into the panel's own buffer); the touch targets are registered either way */
static void draw_panel(bool paint)
{
#define P(...) do { if (paint) { __VA_ARGS__; } } while (0)
    static const char *const tabs[2] = { "Picture", "Video" };
    P(ui_fill(0, 0, PANEL_W, SH, 0));            /* black = the colour key: the shade shows there */
    for (int i = 0; i < 2; i++) {
        int x = 16 + i * 148;
        bool on = s_tab == i;
        P(ui_rrect(x, 14, 136, 40, 20, on ? C_BLUE : C_RAISED));
        P(ui_text_c(ui_small, x + 68, 34, tabs[i], on ? C_TEXT : C_DIM));
        ui_hit(x, 6, 136, 56, ID_TAB + i, UI_TAP);
    }
    P(ui_rrect(PANEL_W - 128, 14, 112, 40, 20, C_RAISED));
    P(ui_text_c(ui_small, PANEL_W - 72, 34, "Reset", C_DIM));
    ui_hit(PANEL_W - 128, 6, 112, 56, ID_RESET, UI_TAP);

    int n;
    const row_t *rw = rows(&n);
    int *val = vals();
    if (s_tab == 0 && !s_ctl) {
        P(ui_text_l(ui_small, 20, ROW_Y0 + 22, "Picture settings need a newer launcher.", C_DIM));
        return;
    }
    for (int r = 0; r < n; r++) {
        int y = ROW_Y0 + r * ROW_H, cy = y + ROW_H / 2;
        bool en = row_enabled(r);
        uint16_t tc = en ? C_TEXT : C_FAINT;
        if (rw[r].kind == K_SLIDER && en) ui_hit(TRACK_X - 24, y, TRACK_W + 48, ROW_H, 1 + r, UI_DRAG);
        else if (rw[r].kind == K_CHOICE && en) ui_hit(TRACK_X - 24, y, PANEL_W - TRACK_X + 24, ROW_H, 1 + r, UI_TAP);
        else if (en) ui_hit(PANEL_W - 122, cy - 34, 112, 68, 1 + r, UI_TAP);
        if (!paint) continue;
        if (r == s_focus) ui_rrect(8, y + 2, PANEL_W - 16, ROW_H - 4, 10, C_RAISED);
        ui_text_l(ui_small, 20, cy, rw[r].name, tc);
        char buf[24];
        value_text(r, buf, sizeof(buf));
        if (rw[r].kind == K_SLIDER) {
            int span = rw[r].max - rw[r].min;
            float t = (val[r] - rw[r].min) / (float)span;
            float t0 = rw[r].min < 0 ? (-rw[r].min) / (float)span : 0;   /* the bar grows from zero */
            ui_rrect(TRACK_X, cy - 3, TRACK_W, 6, 3, C_BORDER);
            float a = fminf(t, t0), b = fmaxf(t, t0);
            if (b > a) ui_fill(TRACK_X + (int)(a * TRACK_W), cy - 3, (int)((b - a) * TRACK_W), 6, en ? C_BLUE : C_FAINT);
            ui_disc(TRACK_X + t * TRACK_W, cy, 10, en ? C_TEXT : C_FAINT, 255);
            ui_text_r(ui_small, PANEL_W - 20, cy, buf, tc);
        } else if (rw[r].kind == K_CHOICE) {
            ui_text_l(ui_small, TRACK_X, cy, "<", en ? C_DIM : C_FAINT);
            ui_text_c(ui_small, TRACK_X + TRACK_W / 2 + 40, cy, buf, tc);
            ui_text_r(ui_small, PANEL_W - 20, cy, ">", en ? C_DIM : C_FAINT);
        } else {
            if (buf[0]) ui_text_r(ui_small, PANEL_W - 110, cy, buf, C_FAINT);
            /* the switch (as ui_toggle, without its touch target) */
            bool on = val[r] != 0 && en;                   /* off when it can't be (no mic) */
            int x = PANEL_W - 92;
            ui_rrect(x, cy - 18, 72, 36, 18, !en ? C_FAINT : on ? C_GREEN : C_BORDER);
            ui_disc(on ? x + 54 : x + 18, cy, 14, C_TEXT, 255);
        }
    }
#undef P
}

/* ── Photo / video ─────────────────────────────────────────────────────── */

static uint16_t s_rec_w, s_rec_h;   /* from the args: 0 = from the settings */
static int64_t s_rec_t0;
static int64_t s_panel_us;
static uint32_t *s_offa;                   /* the panel as ARGB8888, PANEL_W x SH */
static uint16_t *s_off;                    /* the panel, SW x SH RGB565 (left PANEL_W used) */
static int64_t s_paint_next;                 /* CPU time drawing the panel (log) */

/* The first IMG_nnnn / VID_nnnn not taken */
static int next_name(char *out, size_t n, const char *prefix, const char *ext)
{
    for (int i = 1; i < 10000; i++) {
        snprintf(out, n, DIR "/%s_%04d.%s", prefix, i, ext);
        FILE *f = fopen(out, "rb");
        if (!f) return i;
        fclose(f);
    }
    return 0;
}

static void photo(void)
{
    char path[64];
    int num = next_name(path, sizeof(path), "IMG", "jpg");
    int64_t t = papp_time_us();
    int r = cam->photo(path, k_pq_val[s_vid[V_PHOTO]]);
    papp_log("camera: photo %s -> %d (%lld ms)\n", path, r, (papp_time_us() - t) / 1000);
    if (r == PAPP_E_OK) toast("Saved IMG_%04d.jpg", num);
    else toast("Photo failed (%d)", r);
}

static bool rec_toggle(bool on)
{
    if (on) {
        int r = cam->record_stop();
        papp_log("camera: recording stopped (%d)\n", r);
        if (r == PAPP_E_OK) toast("Video saved", 0);
        else toast("Recording failed (%d)", r);
        return false;
    }
    char path[64];
    next_name(path, sizeof(path), "VID", "mp4");
    papp_rec_cfg_t rc = { .w = s_rec_w, .h = s_rec_h, .audio = s_vid[V_SOUND] && ci.mic };
    if (!s_rec_w) {
        rc.w = k_size_wh[s_vid[V_SIZE]][0];
        rc.h = k_size_wh[s_vid[V_SIZE]][1];
        if (rc.w > ci.w || rc.h > ci.h) rc.w = rc.h = 0;    /* bigger than the sensor (1024x600 on the Elecrow): Full */
    }
    int w = rc.w ? rc.w : ci.w, h = rc.h ? rc.h : ci.h, fps = ci.fps ? ci.fps : 30;
    static const float k_rate[] = { 0.5f, 1.0f, 2.0f };
    rc.bitrate = (uint32_t)((float)w * h * fps / 7 * k_rate[s_vid[V_QUAL]]);
    int r = cam->record_start(path, &rc);
    papp_log("camera: record %s %dx%d %u bit/s -> %d\n", path, w, h, (unsigned)rc.bitrate, r);
    if (r != PAPP_E_OK) {
        toast("Can't record (%d)", r);
        return false;
    }
    s_rec_t0 = papp_time_us();
    return true;
}

/* ── Main ──────────────────────────────────────────────────────────────── */

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 0;
    bool do_photo = false, do_rec = false, preview = true, test = argc > 1, beep = false;
    papp_cam_cfg_t ocfg = { .format = PAPP_CAM_YUV420 };
    load();
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "fill")) s_vid[V_FILL] = 1;
        if (!strcmp(argv[i], "mirror")) s_vid[V_MIRROR] = 1;
        if (!strcmp(argv[i], "rgb")) ocfg.format = PAPP_CAM_RGB565;
        if (!strcmp(argv[i], "photo")) do_photo = true;
        if (!strcmp(argv[i], "rec")) do_rec = true;
        if (!strcmp(argv[i], "nopreview")) preview = false;
        if (!strcmp(argv[i], "beep")) beep = true;
        if (!strcmp(argv[i], "panel")) s_panel = true;
        int w, h, b;
        if (sscanf(argv[i], "bufs=%d", &b) == 1) ocfg.buffers = (uint8_t)b;
        if (sscanf(argv[i], "%dx%d", &w, &h) == 2) { s_rec_w = (uint16_t)w; s_rec_h = (uint16_t)h; }
    }
    cam = papp_cam();
    if (!cam) {
        papp_log("camera: this launcher has no camera interface (0.39+)\n");
        papp_ui_message("Camera", "This app needs launcher 0.39 or newer.\n"
                                  "Update the launcher in Settings > Update.");
        return 2;
    }
    cam->info(&ci);
    if (!ci.present) {
        papp_log("camera: no camera on this board\n");
        papp_ui_message("Camera", "No camera found on this board.\n"
                                  "The app works with the camera of the Guition 7\" board.");
        return 3;
    }
    s_ctl = cam->hdr.version >= 2 && cam->control_set;
    papp_log("camera: %s %ux%u %u fps, controls %s\n", ci.sensor, ci.w, ci.h, ci.fps, s_ctl ? "yes" : "no");
    mkdir(DIR, 0777);
    int r = cam->open(&ocfg);
    if (r != PAPP_E_OK) {
        papp_log("camera: open failed %d\n", r);
        char msg[64];
        snprintf(msg, sizeof(msg), "The camera could not be started (error %d).", r);
        papp_ui_message("Camera", msg);
        return 4;
    }
    apply_all();
    for (int i = 2; i < argc; i++) {                 /* ctl=ID:VALUE after the saved settings */
        int id, v;
        if (s_ctl && sscanf(argv[i], "ctl=%d:%d", &id, &v) == 2)
            papp_log("camera: ctl %d = %d -> %d\n", id, v, cam->control_set(id, v));
    }
    papp_surface_t *s = ui_open();
    if (!s) {
        cam->close();
        return 5;
    }
    s_shutter = make_button(0);
    s_rec_idle = make_button(1);
    s_rec_on = make_button(2);
    s_close = make_small(0);
    s_gear = make_small(1);
    s_off = calloc((size_t)SW * SH, 2);
    s_offa = malloc((size_t)PANEL_W * SH * 4);
    bool recording = do_rec ? rec_toggle(false) : false;
    int64_t t0 = papp_time_us(), tlog = t0;
    int frames = 0, fails = 0, flash = 0;
    /* test arg beep: 1 kHz from 2 to 3 s, 2 kHz from 4 to 5 s on the speaker (for the microphone) */
    papp_audio_cfg_t acfg = { .rate = 32000, .channels = 1, .format = PAPP_AUDIO_S16, .latency_ms = 100 };
    papp_audio_stream_t *tone = beep ? papp_audio_open(&acfg) : NULL;
    uint32_t tone_n = 0;
    uint32_t prev = 0;
    /* the fitted frame's bars (not FILL): cleared each frame, the panel would leave its text there */
    int fit_h = ci.w ? SW * ci.h / ci.w : SH, bar = (SH - fit_h) / 2;
    while (!papp_exit_requested() && !s_quit) {
        papp_gamepad_t g;
        uint32_t b = papp_input_gamepad(0, &g) ? g.buttons : 0;
        uint32_t down = b & ~prev;
        prev = b;
        ui_touch(s, act);
        if (down & (PAPP_BTN_X | PAPP_BTN_SELECT)) act(ID_GEAR, 0);
        if (s_panel) {
            int n;
            rows(&n);
            if (down & PAPP_BTN_B) act(ID_GEAR, 0);
            if (down & PAPP_BTN_UP) s_focus = (s_focus + n - 1) % n;
            if (down & PAPP_BTN_DOWN) s_focus = (s_focus + 1) % n;
            if (down & PAPP_BTN_LEFT) step_row(s_focus, -1);
            if (down & PAPP_BTN_RIGHT) step_row(s_focus, 1);
            if (down & PAPP_BTN_A) step_row(s_focus, 1);
            if (down & (PAPP_BTN_L1 | PAPP_BTN_R1)) { s_tab ^= 1; s_focus = 0; }
            if (down) s_paint = true;
            down &= ~(PAPP_BTN_A | PAPP_BTN_B);
        }
        if (down & (PAPP_BTN_B | PAPP_BTN_START)) break;
        if ((down & PAPP_BTN_A) || s_photo_req) {
            s_photo_req = 0;
            photo();
            flash = 2;
        }
        if ((down & PAPP_BTN_Y) || s_rec_req) {
            s_rec_req = 0;
            recording = rec_toggle(recording);
        }
        if (tone) {                             /* keeps ~100 ms queued, written from the sample clock */
            static int16_t blk[1600];
            int64_t want = (papp_time_us() - t0) * 32 / 1000 + 3200;
            while ((int64_t)tone_n < want) {
                for (int i = 0; i < 1600; i++, tone_n++) {
                    uint32_t ms = tone_n / 32, f = ms >= 2000 && ms < 3000 ? 1000 : ms >= 4000 && ms < 5000 ? 2000 : 0;
                    blk[i] = f ? (int16_t)(12000 * sinf(6.2831853f * (float)f * (float)tone_n / 32000.0f)) : 0;
                }
                papp_audio_write(tone, blk, 1600, 0);
            }
        }
        if (!preview) {
            papp_delay_ms(30);
            frames++;
            goto timing;
        }
        ui_begin_keep(s);                            /* lock; the PPA draws first, then the CPU's text */
        uint32_t flags = (s_vid[V_FILL] ? PAPP_CAM_BLIT_FILL : 0) | (s_vid[V_MIRROR] ? PAPP_CAM_BLIT_MIRROR : 0);
        if (flash) {                                 /* the shutter's white flash */
            flash--;
            papp_disp_fill(s, 0, 0, SW, SH, 0xFFFF);
        } else {
            if (!s_vid[V_FILL] && bar > 0) {
                papp_disp_fill(s, 0, 0, SW, bar + 1, 0);
                papp_disp_fill(s, 0, SH - bar - 1, SW, bar + 1, 0);
            }
            r = cam->blit(s, 0, 0, SW, SH, flags);
            if (r == PAPP_E_OK) frames++;
            else fails++;
        }
        if (s_panel && s_off && s_offa) {
            /* the panel: drawn by the CPU into its own buffer when something changed (and once a second
             * for the live exposure), turned into ARGB8888 (black = the see-through shade), put on the
             * preview by the PPA every frame: one blend */
            int64_t tp = papp_time_us();
            if (s_paint || tp >= s_paint_next) {
                int st;
                uint16_t *mine = ui_pixels(&st);
                ui_target(s_off, SW);
                draw_panel(true);
                ui_target(mine, st);
                for (int y = 0; y < SH; y++) {
                    const uint16_t *src = &s_off[y * SW];
                    uint32_t *dst = &s_offa[y * PANEL_W];
                    for (int x = 0; x < PANEL_W; x++) {
                        uint16_t p = src[x];
                        dst[x] = p ? 0xFF000000u | (uint32_t)(p >> 11) << 19 | (uint32_t)((p >> 5) & 63) << 10 |
                                         (uint32_t)(p & 31) << 3
                                   : 0xBE000000u;
                    }
                }
                s_paint = false;
                /* again in a second only for the live shutter / gain of automatic exposure */
                s_paint_next = s_tab == 0 && s_pic[R_AE] ? tp + 1000000 : INT64_MAX;
            } else {
                draw_panel(false);
            }
            s_panel_us += papp_time_us() - tp;
            papp_blit_t po = { .pixels = s_offa, .w = PANEL_W, .h = SH, .format = PAPP_BLIT_ARGB8888 };
            papp_disp_blit(s, &po);
        }
        if (recording && ((papp_time_us() / 500000) & 1)) papp_disp_fill(s, SW - 280, 40, 16, 16, 0xF800);
        draw_pic(s, s_close, CLS, CLS_X, CLS_Y);
        draw_pic(s, s_shutter, BTN, BTN_X, SHUT_Y);
        draw_pic(s, recording ? s_rec_on : s_rec_idle, BTN, BTN_X, REC_Y);
        draw_pic(s, s_gear, CLS, CLS_X, GEAR_Y);
        /* the CPU's part */
        ui_hit(CLS_X - 16, CLS_Y - 16, CLS + 32, CLS + 32, ID_CLOSE, UI_TAP);
        ui_hit(BTN_X - 16, SHUT_Y - 16, BTN + 32, BTN + 32, ID_SHUTTER, UI_TAP);
        ui_hit(BTN_X - 16, REC_Y - 16, BTN + 32, BTN + 32, ID_REC, UI_TAP);
        ui_hit(CLS_X - 16, GEAR_Y - 16, CLS + 32, CLS + 32, ID_GEAR, UI_TAP);
        if (s_vid[V_GRID] && !flash) {
            int x0 = s_panel ? PANEL_W : 0;                /* not over the panel */
            for (int i = 1; i < 3; i++) {
                if (SW * i / 3 >= x0) ui_fill(SW * i / 3, 0, 1, SH, UI_RGB(0xC0C0C0));
                ui_fill(x0, SH * i / 3, SW - x0, 1, UI_RGB(0xC0C0C0));
            }
        }
        if (recording) {
            int sec = (int)((papp_time_us() - s_rec_t0) / 1000000);
            char t[16];
            snprintf(t, sizeof(t), "%02d:%02d", sec / 60, sec % 60);
            ui_text_l(ui_med, SW - 256, 48, t, C_TEXT);
        }
        if (s_toast[0] && papp_time_us() < s_toast_until) {
            int w = ui_text_w(ui_small, s_toast) + 40, x = (s_panel ? PANEL_W + (SW - 140 - PANEL_W) / 2 : (SW - 140) / 2) - w / 2;
            ui_rrect(x, SH - 72, w, 44, 22, C_PANEL);
            ui_text_c(ui_small, x + w / 2, SH - 50, s_toast, C_TEXT);
        }
        ui_end(s);
    timing:;
        int64_t now = papp_time_us();
        if (do_photo && now - t0 >= 1000000) {
            do_photo = false;
            photo();
        }
        if (now - tlog >= 2000000) {
            papp_cam_ctrl_t ce, cg;
            ctl_get(PAPP_CAM_CTRL_EXPOSURE, &ce);
            ctl_get(PAPP_CAM_CTRL_GAIN, &cg);
            papp_log("camera: %.1f fps shown, %d failed blits, panel %lld us; exposure %d us (%d..%d), gain %d (%d..%d)\n",
                     frames * 1e6 / (double)(now - tlog), fails, frames ? s_panel_us / frames : 0LL, (int)ce.value, (int)ce.min, (int)ce.max,
                     (int)cg.value, (int)cg.min, (int)cg.max);
            if (recording) {
                papp_rec_status_t st;
                cam->record_status(&st);
                papp_log("camera: rec %u ms, %u frames, %u dropped, %llu bytes, error %d\n", (unsigned)st.ms,
                         (unsigned)st.frames, (unsigned)st.dropped, (unsigned long long)st.bytes, (int)st.error);
                if (!st.recording && st.error) recording = rec_toggle(true);
            }
            tlog = now;
            frames = fails = 0;
            s_panel_us = 0;
        }
        if (secs && now - t0 >= (int64_t)secs * 1000000) break;
    }
    if (recording) rec_toggle(true);
    if (tone) papp_audio_close(tone);
    cam->close();
    if (!test) save();
    free(s_shutter);
    free(s_rec_idle);
    free(s_rec_on);
    free(s_close);
    free(s_gear);
    free(s_off);
    free(s_offa);
    return 0;
}
