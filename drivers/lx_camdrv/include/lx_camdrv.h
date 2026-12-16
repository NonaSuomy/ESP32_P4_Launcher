/*
 * lx_camdrv: a MIPI-CSI camera through esp_video (V4L2), for the boards that have one. The board's
 * bsp_camera_* (bsp.h) call it with its sensor's settings; nothing else includes this header.
 *
 * esp_video is set up once, at the first lx_camdrv_init, and never torn down (its deinit / re-init hangs).
 * A stream is started and stopped as often as needed: lx_camdrv_start allocates the frame buffers (PSRAM),
 * lx_camdrv_stop frees them. A capture task (internal stack) takes the frames; the newest one waits for a
 * consumer (lx_camdrv_get / lx_camdrv_put), older ones go back to the driver. A sink (the recorder) sees
 * every frame, in the capture task, before it is offered to the consumer.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    i2c_master_bus_handle_t i2c;    /* the sensor's SCCB bus (the board's I2C master)                  */
    uint32_t sccb_hz;
    uint8_t  probe_addr;            /* 7-bit address polled for the chip id before esp_video_init, 0 = no */
    uint16_t probe_reg_hi, probe_reg_lo, probe_id;  /* 16-bit registers with the id's high / low byte  */
    int      reset_pin, pwdn_pin;   /* -1 = none                                                        */
} lx_camdrv_cfg_t;

typedef struct {
    char     sensor[24];            /* the V4L2 card name, e.g. "MIPI-CSI ov02c10"                      */
    uint16_t w, h;                  /* the sensor's output (what the ISP gives)                          */
    uint8_t  fps;
} lx_camdrv_info_t;

typedef enum {
    LX_CAMDRV_YUV420 = 0,           /* packed 4:2:0, "U Y Y / V Y Y" lines: the PPA's and H.264 engine's  */
    LX_CAMDRV_RGB565 = 1,
} lx_camdrv_fmt_t;

typedef struct {
    const uint8_t *data;            /* DMA-capable PSRAM, cache written back by the driver              */
    size_t   len;
    uint16_t w, h;
    uint8_t  fmt;                   /* lx_camdrv_fmt_t                                                    */
    uint32_t seq;                   /* frame number since start                                         */
    int64_t  time_us;               /* esp_timer time it was taken                                      */
    int      index;                 /* for lx_camdrv_put                                                */
} lx_camdrv_frame_t;

/* Every frame, from the capture task; return quickly (an encoder: one frame's work) */
typedef void (*lx_camdrv_sink_t)(const lx_camdrv_frame_t *f, void *user);

esp_err_t lx_camdrv_init(const lx_camdrv_cfg_t *cfg, lx_camdrv_info_t *info);
esp_err_t lx_camdrv_start(lx_camdrv_fmt_t fmt, int buffers);    /* 3 or more */
esp_err_t lx_camdrv_stop(void);
bool      lx_camdrv_running(void);
/* The newest frame not handed out yet: ESP_OK, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE (not running).
 * One frame at a time: put it back before the next get. */
esp_err_t lx_camdrv_get(lx_camdrv_frame_t *f, uint32_t timeout_ms);
void      lx_camdrv_put(const lx_camdrv_frame_t *f);
void      lx_camdrv_set_sink(lx_camdrv_sink_t sink, void *user);   /* waits for a sink call in progress */
/* Frames taken / dropped (none queued in the driver) since start */
void      lx_camdrv_stats(uint32_t *frames, uint32_t *dropped);

/* Picture controls back to the defaults (lx_camctl.c, bsp_camera_control_*); lx_camdrv_start calls it */
void      lx_camctl_reset(void);

/* The board's settings for its sensor (defined by the board, prefixed by bsp_board_rename.h and put in its
 * table): lx_camdrv implements bsp_camera_* with the picked board's, from bsp_board_camera_cfg() */
const lx_camdrv_cfg_t *lx_camdrv_board_cfg(void);

#ifdef __cplusplus
}
#endif
