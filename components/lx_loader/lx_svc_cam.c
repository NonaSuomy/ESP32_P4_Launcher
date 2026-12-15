/*
 * CAM interface: the board's camera (bsp_camera_*, drivers/lx_camdrv on boards with one).
 * One app at a time; teardown (lx_svc_cam_end_run) ends a recording and stops the stream, which frees
 * the frame buffers. The sensor and esp_video stay set up between runs (they can't be torn down).
 *
 * photo: the newest frame, cropped to multiples of 16, to RGB565 by the PPA, the hardware JPEG encoder
 * (CODC's), one write. record: the camera's sink (its capture task) encodes every frame with the H.264
 * engine and hands the NAL units to lx_mp4, whose own task writes the file; the app is not involved.
 * A smaller recording: the sink first scales the frame with the PPA into a buffer of that size (encoding
 * on another task while the next frame is scaled was tried: no faster, both wait on PSRAM).
 * Sound (cfg.audio, boards with BSP_CAP_MIC): a task of its own reads the microphone (bsp_audio_in_read,
 * mono at bsp_audio_in_rate()), encodes 1024-sample AAC-LC frames and adds them to the same file.
 */
#include "lx_common.h"
#include <stdio.h>
#include <string.h>

#include "bsp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_aac_enc.h"
#include "lx_comp.h"
#include "lx_mp4.h"
#include "lx_services.h"

static const char *TAG = "lx_cam";

/* Boards without a camera (the ones with one link drivers/lx_camdrv, whose versions win) */
__attribute__((weak)) esp_err_t bsp_camera_init(bsp_camera_info_t *info) { (void)info; return ESP_ERR_NOT_SUPPORTED; }
__attribute__((weak)) esp_err_t bsp_camera_start(int fmt, int buffers) { (void)fmt; (void)buffers; return ESP_ERR_NOT_SUPPORTED; }
__attribute__((weak)) esp_err_t bsp_camera_stop(void) { return ESP_OK; }
__attribute__((weak)) esp_err_t bsp_camera_get(bsp_camera_frame_t *f, uint32_t t) { (void)f; (void)t; return ESP_ERR_INVALID_STATE; }
__attribute__((weak)) void bsp_camera_put(const bsp_camera_frame_t *f) { (void)f; }
__attribute__((weak)) void bsp_camera_set_sink(bsp_camera_sink_t sink, void *user) { (void)sink; (void)user; }
__attribute__((weak)) esp_err_t bsp_camera_enc_open(int w, int h, int fps, uint32_t bitrate, int gop)
{
    (void)w; (void)h; (void)fps; (void)bitrate; (void)gop;
    return ESP_ERR_NOT_SUPPORTED;
}
__attribute__((weak)) esp_err_t bsp_camera_enc_frame(const void *yuv, size_t len, const uint8_t **out, size_t *out_len,
                                                     bool *key)
{
    (void)yuv; (void)len; (void)out; (void)out_len; (void)key;
    return ESP_ERR_INVALID_STATE;
}
__attribute__((weak)) void bsp_camera_enc_close(void) {}
__attribute__((weak)) void bsp_camera_stats(uint32_t *frames, uint32_t *dropped)
{
    if (frames) *frames = 0;
    if (dropped) *dropped = 0;
}
__attribute__((weak)) esp_err_t bsp_camera_control_set(int id, int32_t value)
{
    (void)id; (void)value;
    return ESP_ERR_NOT_SUPPORTED;
}
__attribute__((weak)) esp_err_t bsp_camera_control_get(int id, int32_t *value, int32_t *min, int32_t *max, int32_t *def)
{
    (void)id; (void)value; (void)min; (void)max; (void)def;
    return ESP_ERR_NOT_SUPPORTED;
}

_Static_assert(PAPP_CAM_CTRL_SHARPNESS == BSP_CAM_CTRL_SHARPNESS && PAPP_CAM_CTRL_EV == BSP_CAM_CTRL_EV,
               "CAM control ids differ from bsp.h");

static SemaphoreHandle_t s_lock;
static int s_probe = -1;                 /* -1 not asked yet, 0 no camera, 1 there */
static bsp_camera_info_t s_info;
static bool s_open;
static int s_fmt;
static bsp_camera_frame_t s_app_frame;   /* handed to the app by frame() */
static bool s_app_held;

/* The recording: the fields the sink changes are only read elsewhere */
static struct {
    lx_mp4_t *mp4;
    volatile int error;              /* PAPP_E_* that ended it */
    bool to_key;                     /* frames dropped: wait for the next keyframe */
    uint32_t dropped;                /* not encoded or not written in time */
    uint32_t cam_frames0, cam_dropped0;
    uint8_t *scaled;                 /* the frame at the recording's size, NULL = the camera's */
    size_t scaled_size;
    uint16_t w, h;
    int64_t scale_us, sink_us;       /* time in the PPA scale / the whole sink (log at the end) */
    uint32_t sinks;
    /* sound */
    TaskHandle_t mic_task;
    SemaphoreHandle_t mic_done;
    volatile bool mic_stop;
    uint32_t mic_dropped;            /* AAC frames not written in time */
    int64_t enc_us;                  /* time in the AAC encoder */
    uint32_t encs;
} s_rec;

#define MIC_STACK    32768           /* PSRAM (internal RAM is short while H.264 records; no flash writes on it) */
#define MIC_PRIO     5
#define MIC_BITRATE  64000           /* mono AAC-LC */
#define MIC_FRAME    1024            /* samples per AAC frame */

static void lock(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

static bool has_mic(void)
{
    return (bsp_info()->caps & BSP_CAP_MIC) != 0;
}

static bool probe(void)
{
    if (s_probe < 0) {
        int64_t t0 = esp_timer_get_time();
        esp_err_t e = bsp_camera_init(&s_info);
        s_probe = e == ESP_OK;
        if (e != ESP_ERR_NOT_SUPPORTED)
            ESP_LOGI(TAG, "camera %s (%lld ms)", s_probe ? s_info.sensor : esp_err_to_name(e),
                     (esp_timer_get_time() - t0) / 1000);
    }
    return s_probe == 1;
}

static int cam_info(papp_cam_info_t *out)
{
    if (!out) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    memset(out, 0, sizeof(*out));
    if (probe()) {
        out->present = 1;
        out->fps = s_info.fps;
        out->w = s_info.w;
        out->h = s_info.h;
        out->mic = has_mic();
        strlcpy(out->sensor, s_info.sensor, sizeof(out->sensor));
    }
    unlock();
    SVC_LEAVE();
    return PAPP_E_OK;
}

static int cam_open(const papp_cam_cfg_t *cfg)
{
    int fmt = cfg && cfg->format == PAPP_CAM_RGB565 ? BSP_CAM_RGB565 : BSP_CAM_YUV420;
    int bufs = cfg && cfg->buffers ? cfg->buffers : 3;
    if (cfg && cfg->format > PAPP_CAM_RGB565) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    int r;
    if (!probe()) r = PAPP_E_UNSUPPORTED;
    else if (s_open) r = PAPP_E_LIMIT;
    else {
        esp_err_t e = bsp_camera_start(fmt, bufs);
        r = e == ESP_OK ? PAPP_E_OK : e == ESP_ERR_NO_MEM ? PAPP_E_NOMEM : PAPP_E_IO;
        if (r == PAPP_E_OK) {
            s_open = true;
            s_fmt = fmt;
            s_app_held = false;
        }
    }
    unlock();
    SVC_LEAVE();
    return r;
}

/* The microphone while recording: AAC frames into the file, timed from the first sample read */
static void mic_task(void *arg)
{
    void *enc = arg;
    int in_size = 0, out_size = 0;
    esp_aac_enc_get_frame_size(enc, &in_size, &out_size);
    int16_t *pcm = heap_caps_malloc(MIC_FRAME * 2, MALLOC_CAP_SPIRAM);
    uint8_t *out = heap_caps_malloc(out_size > 0 ? out_size : 2048, MALLOC_CAP_SPIRAM);
    const int rate = bsp_audio_in_rate();
    bool mic_claimed = false;
    bool mic_started = false;
    if (pcm && out && in_size == MIC_FRAME * 2) {
        mic_claimed = lx_svc_mic_claim();
        mic_started = mic_claimed && bsp_audio_in_start() == ESP_OK;
        if (mic_claimed && !mic_started) lx_svc_mic_release();
    }
    if (mic_started) {
        int64_t base = -1;
        uint64_t samples = 0;              /* read so far */
        uint32_t silent = 0;               /* frames the encoder gave nothing for (its delay) */
        size_t have = 0;
        while (!s_rec.mic_stop && !s_rec.error) {
            size_t n = bsp_audio_in_read(pcm + have, MIC_FRAME - have, 100);
            if (!n) {
                vTaskDelay(pdMS_TO_TICKS(10));   /* not a busy loop if the I2S fails */
                continue;
            }
            if (base < 0) base = esp_timer_get_time() - (int64_t)n * 1000000 / rate;
            have += n;
            if (have < MIC_FRAME) continue;
            have = 0;
            esp_audio_enc_in_frame_t in = { .buffer = (uint8_t *)pcm, .len = (uint32_t)in_size };
            esp_audio_enc_out_frame_t of = { .buffer = out, .len = (uint32_t)out_size };
            int64_t t0 = esp_timer_get_time();
            esp_audio_err_t e = esp_aac_enc_process(enc, &in, &of);
            s_rec.enc_us += esp_timer_get_time() - t0;
            s_rec.encs++;
            uint64_t first = samples;
            samples += MIC_FRAME;
            if (e != ESP_AUDIO_ERR_OK || !of.encoded_bytes) {
                silent++;
                continue;
            }
            /* the encoder's output lags its input by `silent` frames */
            int64_t t = base + (int64_t)((first - (uint64_t)silent * MIC_FRAME) * 1000000 / rate);
            int r = lx_mp4_audio(s_rec.mp4, out, of.encoded_bytes, t);
            if (r == LX_MP4_FULL) s_rec.mic_dropped++;
            else if (r == LX_MP4_ERR) break;
        }
        bsp_audio_in_stop();
        lx_svc_mic_release();
        ESP_LOGI(TAG, "microphone: %llu samples, stack left %u bytes", (unsigned long long)samples,
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
    } else {
        ESP_LOGW(TAG, "microphone not started (frame %d bytes, capture %s)", in_size,
                 mic_claimed ? "unavailable" : "busy or unavailable");
    }
    heap_caps_free(pcm);
    heap_caps_free(out);
    esp_aac_enc_close(enc);
    xSemaphoreGive(s_rec.mic_done);
    vTaskSuspend(NULL);                    /* mic_end deletes it (its stack is PSRAM: WithCaps) */
}

static void mic_end(void)
{
    if (!s_rec.mic_task) return;
    s_rec.mic_stop = true;
    xSemaphoreTake(s_rec.mic_done, portMAX_DELAY);
    vTaskDeleteWithCaps(s_rec.mic_task);
    vSemaphoreDelete(s_rec.mic_done);
    s_rec.mic_done = NULL;
    s_rec.mic_task = NULL;
}

static void mic_begin(void)
{
    esp_aac_enc_config_t cfg = ESP_AAC_ENC_CONFIG_DEFAULT();
    cfg.sample_rate = bsp_audio_in_rate();
    if (cfg.sample_rate <= 0) {
        ESP_LOGW(TAG, "microphone has no supported input rate; recording without sound");
        return;
    }
    cfg.channel = 1;
    cfg.bitrate = MIC_BITRATE;
    cfg.adts_used = false;
    void *enc = NULL;
    if (esp_aac_enc_open(&cfg, sizeof(cfg), &enc) != ESP_AUDIO_ERR_OK || !enc) {
        ESP_LOGW(TAG, "AAC encoder not opened: recording without sound");
        return;
    }
    lx_mp4_audio_init(s_rec.mp4, cfg.sample_rate, 1, MIC_BITRATE);
    s_rec.mic_done = xSemaphoreCreateBinary();
    s_rec.mic_stop = false;
    if (!s_rec.mic_done ||
        xTaskCreatePinnedToCoreWithCaps(mic_task, "lx_mic", MIC_STACK, enc, MIC_PRIO, &s_rec.mic_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the microphone task: recording without sound");
        if (s_rec.mic_done) vSemaphoreDelete(s_rec.mic_done);
        s_rec.mic_done = NULL;
        s_rec.mic_task = NULL;
        esp_aac_enc_close(enc);
    }
}

static int record_stop_locked(void)
{
    if (!s_rec.mp4) return PAPP_E_OK;
    bsp_camera_set_sink(NULL, NULL);            /* waits for a frame being encoded */
    mic_end();
    bsp_camera_enc_close();
    int r = lx_mp4_close(s_rec.mp4);
    s_rec.mp4 = NULL;
    heap_caps_free(s_rec.scaled);
    s_rec.scaled = NULL;
    if (s_rec.error) r = s_rec.error;
    uint32_t frames, dropped;
    bsp_camera_stats(&frames, &dropped);
    ESP_LOGI(TAG, "recording ended (%d): camera %u frames, %u dropped; %u not recorded", r,
             (unsigned)(frames - s_rec.cam_frames0), (unsigned)(dropped - s_rec.cam_dropped0), (unsigned)s_rec.dropped);
    if (s_rec.sinks)
        ESP_LOGI(TAG, "per frame: %lld us in the recorder, %lld us of it scaling", s_rec.sink_us / s_rec.sinks,
                 s_rec.scale_us / s_rec.sinks);
    if (s_rec.encs)
        ESP_LOGI(TAG, "sound: %u AAC frames, %lld us each, %u not written", (unsigned)s_rec.encs,
                 s_rec.enc_us / s_rec.encs, (unsigned)s_rec.mic_dropped);
    return r;
}

static void close_locked(void)
{
    if (!s_open) return;
    record_stop_locked();
    if (s_app_held) {
        bsp_camera_put(&s_app_frame);
        s_app_held = false;
    }
    bsp_camera_stop();
    s_open = false;
}

static void cam_close(void)
{
    SVC_ENTER();
    lock();
    close_locked();
    unlock();
    SVC_LEAVE();
}

/* Waits for a frame in short steps, so an exit request is noticed */
static int get_frame(bsp_camera_frame_t *f, uint32_t timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        int64_t left = (end - esp_timer_get_time()) / 1000;
        uint32_t step = left > 50 ? 50 : left > 0 ? (uint32_t)left : 0;
        esp_err_t e = bsp_camera_get(f, step);
        if (e == ESP_OK) return PAPP_E_OK;
        if (e != ESP_ERR_TIMEOUT) return PAPP_E_ARG;
        if (lx_svc_exit_flag) return PAPP_E_EXIT;
        if (left <= 0) return PAPP_E_TIMEOUT;
    }
}

static int cam_frame(papp_cam_frame_t *out, uint32_t timeout_ms)
{
    if (!out) return PAPP_E_ARG;
    SVC_ENTER();
    int r = PAPP_E_ARG;
    if (s_open) {
        lock();
        if (s_app_held) {
            bsp_camera_put(&s_app_frame);
            s_app_held = false;
        }
        unlock();
        bsp_camera_frame_t f;
        r = get_frame(&f, timeout_ms);
        if (r == PAPP_E_OK) {
            lock();
            s_app_frame = f;
            s_app_held = true;
            unlock();
            memset(out, 0, sizeof(*out));
            out->data = f.data;
            out->len = f.len;
            out->w = f.w;
            out->h = f.h;
            out->stride = f.fmt == BSP_CAM_RGB565 ? f.w * 2 : f.w * 3 / 2;
            out->format = f.fmt == BSP_CAM_RGB565 ? PAPP_CAM_RGB565 : PAPP_CAM_YUV420;
            out->seq = f.seq;
            out->time_us = f.time_us;
            out->index = f.index;
            r = 1;
        }
    }
    SVC_LEAVE();
    return r;
}

static void cam_release(const papp_cam_frame_t *f)
{
    if (!f) return;
    SVC_ENTER();
    lock();
    if (s_app_held && f->index == s_app_frame.index) {
        bsp_camera_put(&s_app_frame);
        s_app_held = false;
    }
    unlock();
    SVC_LEAVE();
}

static int cam_blit(papp_surface_t *s, int x, int y, int w, int h, uint32_t flags)
{
    if (!s) return PAPP_E_ARG;
    SVC_ENTER();
    int r = PAPP_E_ARG;
    if (s_open) {
        bsp_camera_frame_t f;
        r = get_frame(&f, 100);
        if (r == PAPP_E_OK) {
            esp_err_t e = lx_comp_blit_frame((lx_surface_t *)s, f.data, f.w, f.h, f.fmt == BSP_CAM_RGB565, x, y, w, h,
                                             (flags & PAPP_CAM_BLIT_FILL) != 0, (flags & PAPP_CAM_BLIT_MIRROR) != 0);
            bsp_camera_put(&f);
            r = e == ESP_OK ? PAPP_E_OK : PAPP_E_ARG;
        }
    }
    SVC_LEAVE();
    return r;
}

static int cam_photo_at(const char *path, int quality);
static int cam_photo(const char *path, int quality)
{
    USB0_ALIAS(path);
    int r = cam_photo_at(path, quality);
    USB0_ALIAS_FREE(path);
    return r;
}

static int cam_photo_at(const char *path, int quality)
{
    if (!path || quality < 0 || quality > 100) return PAPP_E_ARG;
    SVC_ENTER();
    int r = PAPP_E_ARG;
    uint16_t *rgb = NULL;
    uint8_t *jpg = NULL;
    lock();
    if (s_app_held) {                           /* the driver hands out one frame at a time */
        bsp_camera_put(&s_app_frame);
        s_app_held = false;
    }
    unlock();
    bsp_camera_frame_t f;
    if (s_open) r = get_frame(&f, 1000);
    if (r == PAPP_E_OK) {
        int bw = f.w & ~15, bh = f.h & ~15;     /* the JPEG engine's 4:2:0 blocks */
        size_t px = ((size_t)bw * bh * 2 + LX_CACHE_LINE - 1) & ~(size_t)(LX_CACHE_LINE - 1), room = ((size_t)bw * bh + LX_CACHE_LINE - 1) & ~(size_t)(LX_CACHE_LINE - 1);
        rgb = heap_caps_aligned_alloc(LX_CACHE_LINE, px, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        jpg = heap_caps_aligned_alloc(LX_CACHE_LINE, room, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        esp_err_t e = rgb && jpg ? lx_comp_frame_rgb565(f.data, f.w, f.h, f.fmt == BSP_CAM_RGB565, (f.w - bw) / 2,
                                                        (f.h - bh) / 2, bw, bh, rgb, px)
                                 : ESP_ERR_NO_MEM;
        bsp_camera_put(&f);
        if (e != ESP_OK) r = e == ESP_ERR_NO_MEM ? PAPP_E_NOMEM : PAPP_E_IO;
        else {
            int n = lx_if_codc.jpeg_encode(rgb, bw, bh, 0, quality ? quality : 90, jpg, room);
            if (n < 0) r = n;
            else {
                FILE *fp = fopen(path, "wb");
                if (!fp) r = PAPP_E_IO;
                else {
                    setvbuf(fp, NULL, _IONBF, 0);   /* from the aligned buffer: whole-sector DMA */
                    r = fwrite(jpg, 1, (size_t)n, fp) == (size_t)n ? PAPP_E_OK : PAPP_E_IO;
                    if (fclose(fp) != 0) r = PAPP_E_IO;
                    if (r != PAPP_E_OK) remove(path);
                    else ESP_LOGI(TAG, "photo %dx%d, %d bytes: %s", bw, bh, n, path);
                }
            }
        }
    }
    heap_caps_free(rgb);
    heap_caps_free(jpg);
    SVC_LEAVE();
    return r;
}

/* One frame to H.264 and into the file */
static void rec_encode(const void *in, size_t in_len, int64_t time_us)
{
    lx_mp4_t *m = s_rec.mp4;
    if (!m || s_rec.error) return;
    const uint8_t *out;
    size_t len;
    bool key = false;
    esp_err_t e = bsp_camera_enc_frame(in, in_len, &out, &len, &key);
    if (e != ESP_OK) {
        s_rec.dropped++;
        s_rec.to_key = true;
        return;
    }
    if (s_rec.to_key && !key) {
        s_rec.dropped++;
        return;
    }
    int r = lx_mp4_video(m, out, len, time_us, key);
    if (r == LX_MP4_OK) s_rec.to_key = false;
    else if (r == LX_MP4_FULL) {
        s_rec.dropped++;
        s_rec.to_key = true;
    } else {
        s_rec.error = lx_mp4_error(m);
        ESP_LOGW(TAG, "recording stopped: %d", s_rec.error);
    }
}

/* Every frame while recording, on the camera's task */
static void rec_sink(const bsp_camera_frame_t *f, void *user)
{
    (void)user;
    if (!s_rec.mp4 || s_rec.error) return;
    int64_t t0 = esp_timer_get_time();
    s_rec.sinks++;
    if (!s_rec.scaled) {                        /* the camera's size: encoded from its buffer */
        rec_encode(f->data, f->len, f->time_us);
    } else {
        if (lx_comp_frame_scale_yuv(f->data, f->w, f->h, s_rec.scaled, s_rec.w, s_rec.h, s_rec.scaled_size) != ESP_OK) {
            s_rec.dropped++;
            return;
        }
        s_rec.scale_us += esp_timer_get_time() - t0;
        rec_encode(s_rec.scaled, (size_t)s_rec.w * s_rec.h * 3 / 2, f->time_us);
    }
    s_rec.sink_us += esp_timer_get_time() - t0;
}

static int cam_record_at(const char *path, const papp_rec_cfg_t *cfg);
static int cam_record_start(const char *path, const papp_rec_cfg_t *cfg)
{
    USB0_ALIAS(path);
    int r = cam_record_at(path, cfg);
    USB0_ALIAS_FREE(path);
    return r;
}

static int cam_record_at(const char *path, const papp_rec_cfg_t *cfg)
{
    if (!path) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    int r = PAPP_E_OK;
    if (!s_open || s_fmt != BSP_CAM_YUV420) r = PAPP_E_ARG;
    else if (s_rec.mp4) r = PAPP_E_LIMIT;
    int w = cfg && cfg->w ? cfg->w : s_info.w, h = cfg && cfg->h ? cfg->h : s_info.h;
    bool scale = w != s_info.w || h != s_info.h;
    if (r == PAPP_E_OK && scale &&
        ((w & 1) || (h & 1) || w < 80 || h < 80 || w > s_info.w || h > s_info.h || w < s_info.w / 2 - 16 || h < s_info.h / 2 - 16))
        r = PAPP_E_ARG;   /* the PPA scales YUV420 by 1/2 .. 1 (and crops: 640x360 from 1288x728) */
    if (r == PAPP_E_OK) {
        int fps = s_info.fps ? s_info.fps : 30;
        int gop = cfg && cfg->gop ? cfg->gop : fps;
        uint32_t rate = cfg && cfg->bitrate ? cfg->bitrate : (uint32_t)w * h * fps / 7;
        esp_err_t e = bsp_camera_enc_open(w, h, fps, rate, gop);
        if (e != ESP_OK)
            r = e == ESP_ERR_NOT_SUPPORTED ? PAPP_E_UNSUPPORTED : e == ESP_ERR_NO_MEM ? PAPP_E_NOMEM : PAPP_E_IO;
    }
    if (r == PAPP_E_OK) {
        memset(&s_rec, 0, sizeof(s_rec));
        s_rec.w = (uint16_t)w;
        s_rec.h = (uint16_t)h;
        if (scale) {
            s_rec.scaled_size = ((size_t)w * h * 3 / 2 + LX_CACHE_LINE - 1) & ~(size_t)(LX_CACHE_LINE - 1);
            s_rec.scaled = heap_caps_aligned_calloc(64, 1, s_rec.scaled_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
            if (!s_rec.scaled) r = PAPP_E_NOMEM;
        }
    }
    if (r == PAPP_E_OK) s_rec.mp4 = lx_mp4_open(path, w, h, &r);
    if (r != PAPP_E_OK && s_rec.w) {            /* got as far as the encoder */
        bsp_camera_enc_close();
        heap_caps_free(s_rec.scaled);
        s_rec.scaled = NULL;
        s_rec.mp4 = NULL;
    }
    if (r == PAPP_E_OK) {
        bsp_camera_stats(&s_rec.cam_frames0, &s_rec.cam_dropped0);
        if (cfg && cfg->audio && has_mic()) mic_begin();
        bsp_camera_set_sink(rec_sink, NULL);
        ESP_LOGI(TAG, "recording %s (%dx%d%s)", path, w, h, s_rec.mic_task ? ", sound" : "");
    }
    unlock();
    SVC_LEAVE();
    return r;
}

static int cam_record_stop(void)
{
    SVC_ENTER();
    lock();
    int r = record_stop_locked();
    unlock();
    SVC_LEAVE();
    return r;
}

static int cam_record_status(papp_rec_status_t *out)
{
    if (!out) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    memset(out, 0, sizeof(*out));
    lx_mp4_t *m = s_rec.mp4;
    if (m) {
        uint32_t frames, dropped;
        bsp_camera_stats(&frames, &dropped);
        out->recording = !s_rec.error;
        out->audio = s_rec.mic_task && lx_mp4_audio_frames(m) > 0;
        out->error = s_rec.error;
        out->ms = lx_mp4_ms(m);
        out->frames = lx_mp4_frames(m);
        out->dropped = s_rec.dropped + (dropped - s_rec.cam_dropped0);
        out->bytes = lx_mp4_bytes(m);
    }
    unlock();
    SVC_LEAVE();
    return PAPP_E_OK;
}

static int ctl_err(esp_err_t e)
{
    return e == ESP_OK ? PAPP_E_OK : e == ESP_ERR_INVALID_ARG ? PAPP_E_ARG : PAPP_E_UNSUPPORTED;
}

static int cam_control_set(int id, int32_t value)
{
    SVC_ENTER();
    lock();
    int r = probe() ? ctl_err(bsp_camera_control_set(id, value)) : PAPP_E_UNSUPPORTED;
    unlock();
    SVC_LEAVE();
    return r;
}

static int cam_control_get(int id, papp_cam_ctrl_t *out)
{
    if (!out) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    memset(out, 0, sizeof(*out));
    int r = probe() ? ctl_err(bsp_camera_control_get(id, &out->value, &out->min, &out->max, &out->def))
                    : PAPP_E_UNSUPPORTED;
    unlock();
    SVC_LEAVE();
    return r;
}

void lx_svc_cam_end_run(void)
{
    if (!s_lock) return;
    lock();
    close_locked();
    unlock();
}

const papp_if_cam_t lx_if_cam = {
    .hdr = { PAPP_IF_CAM, PAPP_IF_CAM_VER, sizeof(papp_if_cam_t) },
    .info          = cam_info,
    .open          = cam_open,
    .close         = cam_close,
    .frame         = cam_frame,
    .release       = cam_release,
    .blit          = cam_blit,
    .photo         = cam_photo,
    .record_start  = cam_record_start,
    .record_stop   = cam_record_stop,
    .record_status = cam_record_status,
    .control_set   = cam_control_set,
    .control_get   = cam_control_get,
};
