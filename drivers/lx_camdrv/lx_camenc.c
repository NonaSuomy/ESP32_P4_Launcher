/*
 * bsp_camera_enc_*: the chip's H.264 encoder (esp_h264 hardware) for camera frames in the ISP's packed
 * YUV420 ("U Y Y / V Y Y" lines). One stream at a time; the recorder (lx_svc_cam.c) calls enc_frame from the
 * camera's sink, so each frame is encoded while its buffer is still out of the driver.
 */
#include <string.h>

#include "bsp.h"
#include "esp_h264_alloc.h"
#include "esp_h264_enc_single_hw.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "lx_camenc";

static esp_h264_enc_handle_t s_enc;
static uint8_t *s_out;
static uint32_t s_out_size;
static uint32_t s_pts, s_pts_step;
static int64_t s_busy_us;
static uint32_t s_count;

void bsp_camera_enc_close(void)
{
    if (s_enc) {
        esp_h264_enc_close(s_enc);
        esp_h264_enc_del(s_enc);
        s_enc = NULL;
        if (s_count)
            ESP_LOGI(TAG, "closed: %u frames, %lld us each", (unsigned)s_count, s_busy_us / s_count);
    }
    if (s_out) {
        esp_h264_free(s_out);
        s_out = NULL;
    }
}

esp_err_t bsp_camera_enc_open(int w, int h, int fps, uint32_t bitrate, int gop)
{
    bsp_camera_enc_close();
    if (w < 80 || h < 80 || w > 1920 || h > 2032 || fps < 1 || fps > 255 || gop < 1 || gop > 255)
        return ESP_ERR_INVALID_ARG;
    esp_h264_enc_cfg_hw_t cfg = {
        .pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY,
        .gop = (uint8_t)gop,
        .fps = (uint8_t)fps,
        .res = { .width = (uint16_t)w, .height = (uint16_t)h },
        .rc = { .bitrate = bitrate, .qp_min = 20, .qp_max = 38 },
    };
    /* An IDR at the lowest QP stays well under one byte per pixel */
    s_out = esp_h264_aligned_calloc(64, 1, (uint32_t)w * h, &s_out_size, ESP_H264_MEM_SPIRAM);
    if (!s_out) return ESP_ERR_NO_MEM;
    esp_h264_err_t e = esp_h264_enc_hw_new(&cfg, &s_enc);
    if (e == ESP_H264_ERR_OK) e = esp_h264_enc_open(s_enc);
    if (e != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "open %dx%d: %d", w, h, e);
        bsp_camera_enc_close();
        return e == ESP_H264_ERR_MEM ? ESP_ERR_NO_MEM : e == ESP_H264_ERR_UNSUPPORTED ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL;
    }
    s_pts = 0;
    s_pts_step = 90000 / fps;
    s_busy_us = 0;
    s_count = 0;
    ESP_LOGI(TAG, "open: %dx%d %d fps, %u bit/s, GOP %d", w, h, fps, (unsigned)bitrate, gop);
    return ESP_OK;
}

esp_err_t bsp_camera_enc_frame(const void *yuv, size_t len, const uint8_t **out, size_t *out_len, bool *key)
{
    if (!s_enc) return ESP_ERR_INVALID_STATE;
    if (!yuv || !out || !out_len) return ESP_ERR_INVALID_ARG;
    int64_t t0 = esp_timer_get_time();
    esp_h264_enc_in_frame_t in = { .raw_data = { .buffer = (uint8_t *)yuv, .len = (uint32_t)len }, .pts = s_pts };
    esp_h264_enc_out_frame_t o = { .raw_data = { .buffer = s_out, .len = s_out_size } };
    esp_h264_err_t e = esp_h264_enc_process(s_enc, &in, &o);
    s_pts += s_pts_step;
    s_busy_us += esp_timer_get_time() - t0;
    s_count++;
    if (e != ESP_H264_ERR_OK) {
        ESP_LOGW(TAG, "frame %u: %d", (unsigned)s_count, e);
        return e == ESP_H264_ERR_MEM || e == ESP_H264_ERR_OVERFLOW ? ESP_ERR_NO_MEM : ESP_FAIL;
    }
    *out = s_out;
    *out_len = o.length;
    if (key) *key = o.frame_type == ESP_H264_FRAME_TYPE_IDR || o.frame_type == ESP_H264_FRAME_TYPE_I;
    return ESP_OK;
}
