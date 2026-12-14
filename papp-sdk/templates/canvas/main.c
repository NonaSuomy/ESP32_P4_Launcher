/*
 * Template: canvas — the whole screen is yours. No bar, no widgets, no layout.
 *
 * Copy this folder, rename it, and replace render() with your drawing:
 *
 *   cp -r papp-sdk/templates/canvas apps/my-emulator
 *   python apps/my-emulator/build.py     -> build/apps/my-emulator/my-emulator.papp
 *
 * What it shows, and why each piece is here:
 *   - ui_open()/ui_begin()/ui_end()
 *                      the frame: lock the surface, and present it when the frame is done (vsync)
 *   - ui_pixels()      the RGB565 buffer, and its stride in pixels: write it directly
 *   - a 2x2 block loop writing uint16_t at a time, which is the shape most full-screen drawing takes
 *   - pad input read once per frame, and touch handed to the kit only if you want widgets on top
 *
 * This is the path for emulators, players and anything that owns every pixel. Nothing stops an app
 * from mixing it with kit widgets: draw the canvas first, then call ui_text_l()/ui_button() as usual.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "papp/ui.h"

#define APP_ID   "template.canvas"
#define APP_NAME "Canvas template"

PAPP_MANIFEST(.id = APP_ID, .name = APP_NAME, .version = PAPP_APP_VERSION, .main_stack = 16384);

#ifdef TEMPLATE_SHOT
/* Capture the first frame to /sd/shot.bin (build with -DTEMPLATE_SHOT) for screenshots on a PC. */
static void shot_dump(void)
{
    int stride = 0;
    const uint16_t *px = ui_pixels(&stride);
    FILE *f = px ? fopen("/sd/shot.bin", "wb") : NULL;
    if (!f) return;
    int hdr[3] = { UI_W, UI_H, stride };
    fwrite(hdr, sizeof hdr, 1, f);
    for (int y = 0; y < UI_H; y++) fwrite(px + (size_t)y * stride, 2, (size_t)UI_W, f);
    fclose(f);
}
#else
#define shot_dump() ((void)0)
#endif

#define W UI_W
#define H UI_H
#define STEP 2                        /* pixels per block: 2x2 halves the writes, looks the same */

static bool s_paused, s_quit;
static float s_t;                     /* seconds of animation time, advanced by the frame step */
static float s_speed = 1.0f;

/* A tiny palette ramp, 0..255, so the render loop stays integer work. */
static uint16_t ramp(int v)
{
    v &= 255;
    int r = v < 128 ? v * 2 : 511 - v * 2;
    int g = (v + 85) & 255;
    g = g < 128 ? g * 2 : 511 - g * 2;
    int b = (v + 170) & 255;
    b = b < 128 ? b * 2 : 511 - b * 2;
    return PAPP_RGB565(r >> 3, g >> 2, b >> 3);
}

/* ── Drawing ───────────────────────────────────────────────────────────── */

static void render(uint16_t *px, int stride)
{
    /* Two centres orbiting each other; the colour is the sum of their squared distances. */
    float cx1 = W * 0.5f + cosf(s_t) * W * 0.22f;
    float cy1 = H * 0.5f + sinf(s_t * 1.3f) * H * 0.22f;
    float cx2 = W * 0.5f - cosf(s_t * 0.7f) * W * 0.30f;
    float cy2 = H * 0.5f - sinf(s_t * 0.9f) * H * 0.30f;

    for (int y = 0; y < H; y += STEP) {
        float dy1 = (float)y - cy1, dy2 = (float)y - cy2;
        for (int x = 0; x < W; x += STEP) {
            float dx1 = (float)x - cx1, dx2 = (float)x - cx2;
            /* Sum of the two squared distances: concentric rings around each centre, which
             * interfere where they meet. A difference would be linear in x and y, and draw
             * straight bands. */
            int v = (int)((dx1 * dx1 + dy1 * dy1) * 0.16f + (dx2 * dx2 + dy2 * dy2) * 0.11f)
                    + (int)(s_t * 60.0f);
            uint16_t c = ramp(v);
            /* Write the STEP x STEP block. The last column and row stay inside the buffer. */
            int w = (x + STEP <= W) ? STEP : 1;
            int h = (y + STEP <= H) ? STEP : 1;
            for (int j = 0; j < h; j++) {
                uint16_t *row = px + (size_t)(y + j) * stride + x;
                for (int i = 0; i < w; i++) row[i] = c;
            }
        }
    }
}

/* ── Main ──────────────────────────────────────────────────────────────── */

int main(void)
{
    papp_surface_t *s = ui_open();
    if (!s) return 1;

#ifdef TEMPLATE_SHOT
    bool shot_done = false;
#endif
    uint32_t prev = 0;
    while (!papp_exit_requested() && !s_quit) {
        papp_gamepad_t gp = { 0 };
        papp_input_gamepad(0, &gp);
        uint32_t pressed = gp.buttons & ~prev;
        prev = gp.buttons;

        if (pressed & (PAPP_BTN_START | PAPP_BTN_X)) s_quit = true;
        if (pressed & PAPP_BTN_A)  s_paused = !s_paused;
        if (pressed & PAPP_BTN_UP) s_speed = fminf(s_speed * 1.5f, 8.0f);
        if (pressed & PAPP_BTN_DOWN) s_speed = fmaxf(s_speed / 1.5f, 0.125f);

        if (!s_paused) s_t += 0.016f * s_speed;

        ui_begin(s);
        int stride = 0;
        uint16_t *px = ui_pixels(&stride);
        render(px, stride);

        /* Kit widgets draw over the canvas exactly as they would over a plain background. */
        ui_text_l(ui_small, 16, 26, APP_NAME, UI_C_TEXT);
        ui_text_l(ui_small, 16, H - 20, "A pause   up/down speed   start exit", UI_C_TEXT);

        shot_dump();
        ui_end(s);

#ifdef TEMPLATE_SHOT
        if (!shot_done) { shot_dump(); shot_done = true; s_quit = true; }
#endif
    }

    papp_disp_surface_destroy(s);
    return 0;
}
