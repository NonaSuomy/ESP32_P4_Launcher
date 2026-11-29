/*
 * Camera: live preview from the board's camera (CAM interface, launcher 0.39+), photos and videos into
 * /sd/DCIM. A = photo (IMG_nnnn.jpg), Y = start / stop recording (VID_nnnn.mp4), B / START = quit.
 * Args (tests): [secs] (0 = until B / START), then any of: fill mirror rgb
 *   photo  = a photo after 1 s        rec = record from the start to the end of secs
 *   WxH    = the videos' size, e.g. 960x540 (default: the camera's; 1/2 .. 1 of it, even)
 *   bufs=N = camera buffers   nopreview = no preview (the recorder gets all of PSRAM's bandwidth)
 */
#include "papp/papp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DIR "/sd/DCIM"

static uint16_t s_rec_w, s_rec_h;   /* 0 = the camera's size */

/* The first IMG_nnnn / VID_nnnn not taken */
static void next_name(char *out, size_t n, const char *prefix, const char *ext)
{
    for (int i = 1; i < 10000; i++) {
        snprintf(out, n, DIR "/%s_%04d.%s", prefix, i, ext);
        FILE *f = fopen(out, "rb");
        if (!f) return;
        fclose(f);
    }
}

static void photo(const papp_if_cam_t *cam)
{
    char path[64];
    next_name(path, sizeof(path), "IMG", "jpg");
    int64_t t = papp_time_us();
    int r = cam->photo(path, 90);
    papp_log("camera: photo %s -> %d (%lld ms)\n", path, r, (papp_time_us() - t) / 1000);
}

static bool rec_toggle(const papp_if_cam_t *cam, bool on)
{
    if (on) {
        int r = cam->record_stop();
        papp_log("camera: recording stopped (%d)\n", r);
        return false;
    }
    char path[64];
    next_name(path, sizeof(path), "VID", "mp4");
    papp_rec_cfg_t rc = { .w = s_rec_w, .h = s_rec_h };
    int r = cam->record_start(path, &rc);
    papp_log("camera: record %s -> %d\n", path, r);
    return r == PAPP_E_OK;
}

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 0;
    uint32_t flags = 0;
    bool do_photo = false, do_rec = false, preview = true;
    papp_cam_cfg_t ocfg = { .format = PAPP_CAM_YUV420 };
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "fill")) flags |= PAPP_CAM_BLIT_FILL;
        if (!strcmp(argv[i], "mirror")) flags |= PAPP_CAM_BLIT_MIRROR;
        if (!strcmp(argv[i], "rgb")) ocfg.format = PAPP_CAM_RGB565;
        if (!strcmp(argv[i], "photo")) do_photo = true;
        if (!strcmp(argv[i], "rec")) do_rec = true;
        if (!strcmp(argv[i], "nopreview")) preview = false;
        int w, h, b;
        if (sscanf(argv[i], "bufs=%d", &b) == 1) ocfg.buffers = (uint8_t)b;
        if (sscanf(argv[i], "%dx%d", &w, &h) == 2) { s_rec_w = (uint16_t)w; s_rec_h = (uint16_t)h; }
    }
    const papp_if_cam_t *cam = papp_cam();
    if (!cam) {
        papp_log("camera: this launcher has no camera interface (0.39+)\n");
        return 2;
    }
    papp_cam_info_t ci;
    cam->info(&ci);
    if (!ci.present) {
        papp_log("camera: no camera on this board\n");
        return 3;
    }
    papp_log("camera: %s %ux%u %u fps\n", ci.sensor, ci.w, ci.h, ci.fps);
    mkdir(DIR, 0777);
    int r = cam->open(&ocfg);
    if (r != PAPP_E_OK) {
        papp_log("camera: open failed %d\n", r);
        return 4;
    }
    papp_surface_cfg_t cfg = { .width = 1024, .height = 600, .format = PAPP_PIXFMT_RGB565,
                               .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 2 };
    papp_surface_t *s = papp_disp_surface_create(&cfg);
    if (!s) {
        cam->close();
        return 5;
    }
    bool recording = do_rec ? rec_toggle(cam, false) : false;
    int64_t t0 = papp_time_us(), tlog = t0;
    int frames = 0, fails = 0;
    uint32_t prev = 0;
    while (!papp_exit_requested()) {
        papp_gamepad_t g;
        uint32_t b = papp_input_gamepad(0, &g) ? g.buttons : 0;
        uint32_t down = b & ~prev;
        prev = b;
        if (down & (PAPP_BTN_B | PAPP_BTN_START)) break;
        if (down & PAPP_BTN_A) photo(cam);
        if (down & PAPP_BTN_Y) recording = rec_toggle(cam, recording);
        if (!preview) {
            papp_delay_ms(30);
            frames++;
            goto timing;
        }
        int stride;
        papp_disp_lock(s, &stride);
        r = cam->blit(s, 0, 0, 1024, 600, flags);
        if (r == PAPP_E_OK) frames++;
        else fails++;
        if (recording && ((papp_time_us() / 500000) & 1)) papp_disp_fill(s, 16, 16, 24, 24, 0xF800);  /* red dot */
        papp_disp_present(s);
    timing:;
        int64_t now = papp_time_us();
        if (do_photo && now - t0 >= 1000000) {
            do_photo = false;
            photo(cam);
        }
        if (now - tlog >= 2000000) {
            papp_log("camera: %.1f fps shown, %d failed blits\n", frames * 1e6 / (double)(now - tlog), fails);
            if (recording) {
                papp_rec_status_t st;
                cam->record_status(&st);
                papp_log("camera: rec %u ms, %u frames, %u dropped, %llu bytes, error %d\n", (unsigned)st.ms,
                         (unsigned)st.frames, (unsigned)st.dropped, (unsigned long long)st.bytes, (int)st.error);
            }
            tlog = now;
            frames = fails = 0;
        }
        if (secs && now - t0 >= (int64_t)secs * 1000000) break;
    }
    if (recording) rec_toggle(cam, true);
    cam->close();
    return 0;
}
