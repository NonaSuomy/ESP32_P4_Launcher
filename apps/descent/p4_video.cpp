/*
 * Video for ChocolateDescent on the ESP32-P4 Launcher (MIT License).
 * Descent draws 8-bit paletted frames into gr_video_memory; each present turns the
 * visible page into RGB565 on a launcher surface, which scales it to the panel.
 * 200- and 400-line modes were shown at 4:3 on a CRT: their lines are repeated
 * (6 for every 5) so the picture keeps that shape.
 */
#include <stdio.h>
#include <string.h>
#include "papp/papp.h"
#include "p4_glue.h"

#include "2d/gr.h"
#include "platform/platform.h"
#include "platform/timer.h"
#include "platform/key.h"
#include "misc/error.h"

int WindowWidth = 800, WindowHeight = 600;
int BestFit = 0;
int Fullscreen = 1;
int SwapInterval = 0;

extern uint8_t *gr_video_memory;

static papp_surface_t *s_surf;
static int s_src_w, s_src_h;      /* Descent's mode               */
static int s_dst_h;               /* surface height (aspect fixed) */
static uint16_t s_pal565[256];
static uint8_t s_pal6[768];       /* the palette as Descent wrote it (0..63) */
static int s_refresh_us = US_70FPS;

int plat_init(void)
{
    plat_read_chocolate_cfg();
    return 0;
}

int plat_create_window(void) { return 0; }
void plat_close_window(void) {}
void plat_update_window(void) {}
void plat_set_mouse_relative_mode(int state) { (void)state; }

void plat_close(void)
{
    p4_video_shutdown();
}

void plat_display_error(const char *msg)
{
    papp_log("Descent error: %s\n", msg);
    papp_ui_message("Descent error", msg);
}

int plat_check_gr_mode(int mode)
{
    switch (mode) {
    case SM_320x200C: case SM_320x200U: case SM_320x240U: case SM_360x200U: case SM_360x240U:
    case SM_376x282U: case SM_320x400U: case SM_320x480U: case SM_360x400U: case SM_360x480U:
    case SM_360x360U: case SM_376x308U: case SM_376x564U: case SM_640x400V: case SM_640x480V:
    case 19: case 21:
        return 0;
    }
    return 11;      /* 800x600 and up: more than the panels show, and too slow */
}

static void make_surface(int w, int h)
{
    int dh = (h == 200 || h == 400 || h == 100) ? h * 6 / 5 : h;
    if (s_surf && w == s_src_w && dh == s_dst_h) {
        s_src_h = h;
        return;
    }
    if (s_surf) papp_disp_surface_destroy(s_surf);
    papp_surface_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.width = (uint16_t)w;
    cfg.height = (uint16_t)dh;
    cfg.format = PAPP_PIXFMT_RGB565;
    cfg.scale = PAPP_SCALE_FIT_ASPECT;
    cfg.buffers = 2;
    s_surf = papp_disp_surface_create(&cfg);
    if (!s_surf) Error("Cannot create a %dx%d display surface", w, dh);
    s_src_w = w;
    s_src_h = h;
    s_dst_h = dh;
    papp_log("Descent: mode %dx%d -> surface %dx%d\n", w, h, w, dh);
}

int plat_set_gr_mode(int mode)
{
    int w, h;
    s_refresh_us = US_60FPS;
    switch (mode) {
    case SM_320x200C: case SM_320x200U: w = 320; h = 200; s_refresh_us = US_70FPS; break;
    case SM_320x240U: w = 320; h = 240; s_refresh_us = US_70FPS; break;
    case SM_360x200U: w = 360; h = 200; s_refresh_us = US_70FPS; break;
    case SM_360x240U: w = 360; h = 240; break;
    case SM_376x282U: w = 376; h = 282; break;
    case SM_320x400U: w = 320; h = 400; break;
    case SM_320x480U: w = 320; h = 480; break;
    case SM_360x400U: w = 360; h = 400; break;
    case SM_360x480U: w = 360; h = 480; break;
    case SM_360x360U: w = 360; h = 360; break;
    case SM_376x308U: w = 376; h = 308; break;
    case SM_376x564U: w = 376; h = 564; break;
    case SM_640x400V: w = 640; h = 400; break;
    case SM_640x480V: w = 640; h = 480; break;
    case 19: w = 320; h = 100; break;
    case 21: w = 160; h = 100; break;
    default:
        Error("plat_set_gr_mode: bad mode %d\n", mode);
        return 0;
    }
    plat_write_palette(0, 255, gr_palette);
    make_surface(w, h);
    return 0;
}

void plat_write_palette(int start, int end, uint8_t *data)
{
    for (int i = 0; i <= end - start; i++) {
        int c = start + i;
        uint8_t r = data[i * 3 + 0], g = data[i * 3 + 1], b = data[i * 3 + 2];
        s_pal6[c * 3 + 0] = r;
        s_pal6[c * 3 + 1] = g;
        s_pal6[c * 3 + 2] = b;
        int r8 = r * 255 / 63, g8 = g * 255 / 63, b8 = b * 255 / 63;
        s_pal565[c] = PAPP_RGB565(r8, g8, b8);
    }
}

void plat_blank_palette(void)
{
    uint8_t pal[768];
    memset(pal, 0, sizeof(pal));
    plat_write_palette(0, 255, pal);
}

void plat_read_palette(uint8_t *dest)
{
    memcpy(dest, s_pal6, 768);
}

void plat_wait_for_vbl(void)
{
    I_MarkEnd(s_refresh_us);
    I_MarkStart();
}

/* 8-bit page -> RGB565 surface, lines repeated for the 4:3 shape */
PAPP_FAST static void convert(uint16_t *dst, int stride, const uint8_t *src, int src_pitch)
{
    const uint16_t *pal = s_pal565;
    int w = s_src_w;
    int prev_sy = -1;
    uint16_t *prev = NULL;
    for (int y = 0; y < s_dst_h; y++) {
        int sy = y * s_src_h / s_dst_h;
        uint16_t *d = dst + y * stride;
        if (sy == prev_sy) {
            memcpy(d, prev, w * 2);
        } else {
            const uint8_t *s = src + sy * src_pitch;
            for (int x = 0; x < w; x += 4) {
                d[x] = pal[s[x]];
                d[x + 1] = pal[s[x + 1]];
                d[x + 2] = pal[s[x + 2]];
                d[x + 3] = pal[s[x + 3]];
            }
        }
        prev = d;
        prev_sy = sy;
    }
}

void plat_present_canvas(int sync)
{
    (void)sync;
    p4_check_exit();
    p4_poll_input();
    if (!s_surf || !gr_video_memory) return;
    int stride;
    uint16_t *px = (uint16_t *)papp_disp_lock(s_surf, &stride);
    if (!px) return;
    convert(px, stride, gr_video_memory, grd_curscreen->sc_canvas.cv_bitmap.bm_rowsize);
    papp_disp_present(s_surf);

    /* frame rate in the log every 5 s */
    static uint64_t t0;
    static int frames;
    uint64_t now = papp_time_us();
    frames++;
    if (!t0) t0 = now;
    if (now - t0 >= 5000000) {
        printf("Descent: %.1f fps\n", frames * 1e6 / (double)(now - t0));
        t0 = now;
        frames = 0;
    }
}

void plat_blit_canvas(grs_canvas *canv)
{
    if (canv->cv_bitmap.bm_type == BM_SVGA)
        memcpy(gr_video_memory, canv->cv_bitmap.bm_data, canv->cv_bitmap.bm_w * canv->cv_bitmap.bm_h);
}

void plat_do_events(void)
{
    p4_check_exit();
    p4_poll_input();
}

void p4_video_shutdown(void)
{
    if (s_surf) {
        papp_disp_surface_destroy(s_surf);
        s_surf = NULL;
    }
}
