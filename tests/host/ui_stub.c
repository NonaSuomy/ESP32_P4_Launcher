/* Host stubs for the six papp_* calls the UI kit makes.
 * Built and linked by tests/host/test_ui.py; never runs on the board.
 * Time and touch are scripted from ui_test_main.c so the tests are deterministic. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "papp/papp.h"

/* ---- scripted state, set by ui_test_main.c ---- */
int64_t ui_test_now_us = 0;
int     ui_test_touch_down = 0;   /* 0 = no finger, 1 = finger down */
int     ui_test_touch_x = 0;
int     ui_test_touch_y = 0;
static uint16_t s_fake_px[800 * 480];

int64_t papp_time_us(void) { return ui_test_now_us; }

void papp_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

papp_surface_t *papp_disp_surface_create(const papp_surface_cfg_t *cfg)
{
    (void)cfg;
    return (papp_surface_t *)s_fake_px;   /* opaque handle; only identity matters */
}

void *papp_disp_lock(papp_surface_t *s, int *stride_px)
{
    (void)s;
    if (stride_px) *stride_px = 800;
    return s_fake_px;
}

int papp_disp_present(papp_surface_t *s) { (void)s; return 0; }

int papp_disp_touch(papp_surface_t *s, papp_touch_point_t *pts, int max)
{
    (void)s;
    if (!ui_test_touch_down || max < 1) return 0;
    pts[0].x = (uint16_t)ui_test_touch_x;
    pts[0].y = (uint16_t)ui_test_touch_y;
    pts[0].id = 1;
    return 1;
}
