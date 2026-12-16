/*
 * lx_camdrv: MIPI-CSI camera through esp_video. See lx_camdrv.h.
 * Based on ESP32_P4_FingerprintLoginSystem/main/camera.c (the OV02C10 on the Guition 7").
 */
#include "lx_camdrv.h"
#include "bsp_board.h"     /* bsp.h + bsp_board_camera_cfg */

#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linux/videodev2.h"

static const char *TAG = "lx_camdrv";

#define MAX_BUFS     4
#define TASK_STACK   6144       /* the recorder's sink encodes H.264 on it */
#define TASK_PRIO    5
#define TASK_CORE    0

static bool s_inited;
static int s_fd = -1;
static lx_camdrv_info_t s_info;

static SemaphoreHandle_t s_lock;            /* the buffer states below */
static SemaphoreHandle_t s_ready_sem;       /* given when a new frame is ready */
static SemaphoreHandle_t s_done;            /* the capture task has left its loop */
static TaskHandle_t s_task;
static volatile bool s_run;
static bool s_streaming;

static int s_nbuf;
static uint8_t *s_buf[MAX_BUFS];
static size_t s_len[MAX_BUFS];
static lx_camdrv_fmt_t s_fmt;
static int s_ready = -1, s_held = -1;       /* buffer indices out of the driver */
static uint32_t s_seq_ready, s_frames, s_dropped;
static int64_t s_time_ready, s_last_us;

static SemaphoreHandle_t s_sink_lock;       /* held while the sink runs */
static lx_camdrv_sink_t s_sink;
static void *s_sink_user;

/* The sensor may answer its first SCCB reads with zeros; esp_video_init probes only once */
static esp_err_t wake_probe(const lx_camdrv_cfg_t *c)
{
    if (!c->probe_addr) return ESP_OK;
    i2c_master_dev_handle_t dev = NULL;
    const i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = c->probe_addr, .scl_speed_hz = c->sccb_hz,
    };
    if (i2c_master_bus_add_device(c->i2c, &dc, &dev) != ESP_OK) return ESP_FAIL;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    for (int i = 1; i <= 10; i++) {
        uint8_t rh[2] = { c->probe_reg_hi >> 8, c->probe_reg_hi & 0xFF }, rl[2] = { c->probe_reg_lo >> 8, c->probe_reg_lo & 0xFF };
        uint8_t hi = 0, lo = 0;
        esp_err_t e1 = i2c_master_transmit_receive(dev, rh, 2, &hi, 1, 100);
        esp_err_t e2 = i2c_master_transmit_receive(dev, rl, 2, &lo, 1, 100);
        uint16_t id = (uint16_t)(hi << 8 | lo);
        if (e1 == ESP_OK && e2 == ESP_OK && id == c->probe_id) {
            ESP_LOGI(TAG, "sensor 0x%02X answers (id 0x%04X) after %d tries", c->probe_addr, id, i);
            ret = ESP_OK;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    i2c_master_bus_rm_device(dev);
    return ret;
}

esp_err_t lx_camdrv_init(const lx_camdrv_cfg_t *cfg, lx_camdrv_info_t *info)
{
    if (s_inited) {
        if (info) *info = s_info;
        return ESP_OK;
    }
    if (!cfg || !cfg->i2c) return ESP_ERR_INVALID_ARG;
    esp_err_t err = wake_probe(cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no camera sensor answers");
        return ESP_ERR_NOT_FOUND;
    }
    esp_video_init_csi_config_t csi = {
        .sccb_config = { .init_sccb = false, .i2c_handle = cfg->i2c, .freq = cfg->sccb_hz },
        .reset_pin = cfg->reset_pin,
        .pwdn_pin = cfg->pwdn_pin,
    };
    esp_video_init_config_t vc = { .csi = &csi };
    err = esp_video_init(&vc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_video_init: %s", esp_err_to_name(err));
        return err;
    }
    s_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (s_fd < 0) {
        ESP_LOGE(TAG, "open %s failed", ESP_VIDEO_MIPI_CSI_DEVICE_NAME);
        return ESP_FAIL;
    }
    struct v4l2_capability cap = { 0 };
    if (ioctl(s_fd, VIDIOC_QUERYCAP, &cap) == 0)
        strlcpy(s_info.sensor, (const char *)cap.card, sizeof(s_info.sensor));
    struct v4l2_format fmt = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    if (ioctl(s_fd, VIDIOC_G_FMT, &fmt) != 0) {
        ESP_LOGE(TAG, "G_FMT failed");
        close(s_fd);
        s_fd = -1;
        return ESP_FAIL;
    }
    s_info.w = fmt.fmt.pix.width;
    s_info.h = fmt.fmt.pix.height;
    s_info.fps = 30;
    struct v4l2_streamparm parm = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    if (ioctl(s_fd, VIDIOC_G_PARM, &parm) == 0 && parm.parm.capture.timeperframe.numerator)
        s_info.fps = parm.parm.capture.timeperframe.denominator / parm.parm.capture.timeperframe.numerator;
    s_lock = xSemaphoreCreateMutex();
    s_ready_sem = xSemaphoreCreateBinary();
    s_done = xSemaphoreCreateBinary();
    s_sink_lock = xSemaphoreCreateMutex();
    s_inited = true;
    ESP_LOGI(TAG, "%s: %ux%u, %u fps", s_info.sensor, s_info.w, s_info.h, s_info.fps);
    if (info) *info = s_info;
    return ESP_OK;
}

static void qbuf(int i)
{
    struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = (uint32_t)i };
    if (ioctl(s_fd, VIDIOC_QBUF, &b) != 0) ESP_LOGW(TAG, "QBUF %d failed", i);
}

static void capture_task(void *arg)
{
    (void)arg;
    int64_t period = 1000000 / (s_info.fps ? s_info.fps : 30);
    for (;;) {                                  /* one pass per stream: lx_camdrv_start resumes it */
    while (s_run) {
        struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
        if (ioctl(s_fd, VIDIOC_DQBUF, &b) != 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        int i = (int)b.index;
        if (i < 0 || i >= s_nbuf) continue;
        int64_t now = esp_timer_get_time();
        if (s_last_us && now - s_last_us > period * 3 / 2)
            s_dropped += (uint32_t)((now - s_last_us + period / 2) / period) - 1;
        s_last_us = now;
        lx_camdrv_frame_t f = { .data = s_buf[i], .len = b.bytesused ? b.bytesused : s_len[i], .w = s_info.w,
                                .h = s_info.h, .fmt = (uint8_t)s_fmt, .seq = s_frames, .time_us = now, .index = i };
        s_frames++;
        if (s_sink) {
            xSemaphoreTake(s_sink_lock, portMAX_DELAY);
            if (s_sink) s_sink(&f, s_sink_user);
            xSemaphoreGive(s_sink_lock);
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (!s_run) {
            qbuf(i);
        } else {
            if (s_ready >= 0) qbuf(s_ready);    /* nobody took it: the newer one replaces it */
            s_ready = i;
            s_seq_ready = f.seq;
            s_time_ready = now;
        }
        xSemaphoreGive(s_lock);
        xSemaphoreGive(s_ready_sem);
    }
    xSemaphoreGive(s_done);
    vTaskSuspend(NULL);
    }
}

static void unmap_all(void)
{
    for (int i = 0; i < s_nbuf; i++)
        if (s_buf[i]) munmap(s_buf[i], s_len[i]);
    memset(s_buf, 0, sizeof(s_buf));
    s_nbuf = 0;
    struct v4l2_requestbuffers req = { .count = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
    ioctl(s_fd, VIDIOC_REQBUFS, &req);          /* frees them in the driver */
}

esp_err_t lx_camdrv_start(lx_camdrv_fmt_t fmt, int buffers)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    if (s_streaming) return fmt == s_fmt ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (buffers < 3) buffers = 3;
    if (buffers > MAX_BUFS) buffers = MAX_BUFS;
    struct v4l2_format f = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .fmt.pix.width = s_info.w,
        .fmt.pix.height = s_info.h,
        .fmt.pix.pixelformat = fmt == LX_CAMDRV_RGB565 ? V4L2_PIX_FMT_RGB565 : V4L2_PIX_FMT_YUV420,
    };
    if (ioctl(s_fd, VIDIOC_S_FMT, &f) != 0) {
        ESP_LOGE(TAG, "S_FMT %s failed", fmt == LX_CAMDRV_RGB565 ? "RGB565" : "YUV420");
        return ESP_FAIL;
    }
    struct v4l2_requestbuffers req = { .count = (uint32_t)buffers, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
                                       .memory = V4L2_MEMORY_MMAP };
    if (ioctl(s_fd, VIDIOC_REQBUFS, &req) != 0) {
        ESP_LOGE(TAG, "REQBUFS %d failed", buffers);
        return ESP_ERR_NO_MEM;
    }
    s_nbuf = (int)req.count < buffers ? (int)req.count : buffers;
    for (int i = 0; i < s_nbuf; i++) {
        struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = (uint32_t)i };
        if (ioctl(s_fd, VIDIOC_QUERYBUF, &b) != 0) goto fail;
        s_buf[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, s_fd, b.m.offset);
        s_len[i] = b.length;
        if (!s_buf[i] || ioctl(s_fd, VIDIOC_QBUF, &b) != 0) goto fail;
    }
    lx_camctl_reset();
    s_fmt = fmt;
    s_ready = s_held = -1;
    s_frames = s_dropped = 0;
    s_last_us = 0;
    xSemaphoreTake(s_ready_sem, 0);
    xSemaphoreTake(s_done, 0);
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_fd, VIDIOC_STREAMON, &type) != 0) {
        ESP_LOGE(TAG, "STREAMON failed");
        goto fail;
    }
    s_run = true;
    s_streaming = true;
    if (!s_task) {
        if (xTaskCreatePinnedToCore(capture_task, "lx_cam", TASK_STACK, NULL, TASK_PRIO, &s_task, TASK_CORE) != pdPASS) {
            s_run = false;
            ioctl(s_fd, VIDIOC_STREAMOFF, &type);
            s_streaming = false;
            goto fail;
        }
    } else {
        vTaskResume(s_task);
    }
    ESP_LOGI(TAG, "stream on: %ux%u %s, %d buffers of %u bytes", s_info.w, s_info.h,
             fmt == LX_CAMDRV_RGB565 ? "RGB565" : "YUV420", s_nbuf, (unsigned)s_len[0]);
    return ESP_OK;
fail:
    unmap_all();
    return ESP_FAIL;
}

esp_err_t lx_camdrv_stop(void)
{
    if (!s_streaming) return ESP_OK;
    s_run = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_held >= 0) { qbuf(s_held); s_held = -1; }     /* the driver must hold a buffer for the last frame */
    xSemaphoreGive(s_lock);
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(1000)) != pdTRUE)
        ESP_LOGW(TAG, "capture task did not stop");
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(s_fd, VIDIOC_STREAMOFF, &type) != 0) ESP_LOGW(TAG, "STREAMOFF failed");
    s_streaming = false;
    s_ready = s_held = -1;
    unmap_all();
    ESP_LOGI(TAG, "stream off: %u frames, %u dropped", (unsigned)s_frames, (unsigned)s_dropped);
    return ESP_OK;
}

bool lx_camdrv_running(void) { return s_streaming; }

esp_err_t lx_camdrv_get(lx_camdrv_frame_t *f, uint32_t timeout_ms)
{
    if (!s_streaming || !f) return ESP_ERR_INVALID_STATE;
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_held >= 0) {                      /* the last one was not put back: do it now */
            qbuf(s_held);
            s_held = -1;
        }
        if (s_ready >= 0) {
            int i = s_held = s_ready;
            s_ready = -1;
            *f = (lx_camdrv_frame_t){ .data = s_buf[i], .len = s_len[i], .w = s_info.w, .h = s_info.h,
                                      .fmt = (uint8_t)s_fmt, .seq = s_seq_ready, .time_us = s_time_ready, .index = i };
            xSemaphoreGive(s_lock);
            return ESP_OK;
        }
        xSemaphoreGive(s_lock);
        int64_t left = end - esp_timer_get_time();
        if (left <= 0 || !s_streaming) return s_streaming ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE;
        xSemaphoreTake(s_ready_sem, pdMS_TO_TICKS(left / 1000 + 1));
    }
}

void lx_camdrv_put(const lx_camdrv_frame_t *f)
{
    if (!f || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_streaming && f->index == s_held) {
        qbuf(s_held);
        s_held = -1;
    }
    xSemaphoreGive(s_lock);
}

void lx_camdrv_set_sink(lx_camdrv_sink_t sink, void *user)
{
    if (!s_sink_lock) return;
    xSemaphoreTake(s_sink_lock, portMAX_DELAY);     /* a call in progress ends first */
    s_sink = sink;
    s_sink_user = user;
    xSemaphoreGive(s_sink_lock);
}

void lx_camdrv_stats(uint32_t *frames, uint32_t *dropped)
{
    if (frames) *frames = s_frames;
    if (dropped) *dropped = s_dropped;
}

/* ── bsp.h's camera calls ───────────────────────────────────────────────── */

_Static_assert(sizeof(bsp_camera_frame_t) == sizeof(lx_camdrv_frame_t), "frame layouts differ");
_Static_assert(sizeof(bsp_camera_info_t) == sizeof(lx_camdrv_info_t), "info layouts differ");

esp_err_t bsp_camera_init(bsp_camera_info_t *info)
{
    const lx_camdrv_cfg_t *cfg = bsp_board_camera_cfg();     /* the picked board's (bsp_board.h) */
    if (!cfg) return ESP_ERR_NOT_SUPPORTED;
    return lx_camdrv_init(cfg, (lx_camdrv_info_t *)info);
}
esp_err_t bsp_camera_start(int fmt, int buffers) { return lx_camdrv_start((lx_camdrv_fmt_t)fmt, buffers); }
esp_err_t bsp_camera_stop(void) { return lx_camdrv_stop(); }
esp_err_t bsp_camera_get(bsp_camera_frame_t *f, uint32_t timeout_ms)
{
    return lx_camdrv_get((lx_camdrv_frame_t *)f, timeout_ms);
}
void bsp_camera_put(const bsp_camera_frame_t *f) { lx_camdrv_put((const lx_camdrv_frame_t *)f); }
void bsp_camera_set_sink(bsp_camera_sink_t sink, void *user) { lx_camdrv_set_sink((lx_camdrv_sink_t)sink, user); }
void bsp_camera_stats(uint32_t *frames, uint32_t *dropped) { lx_camdrv_stats(frames, dropped); }
