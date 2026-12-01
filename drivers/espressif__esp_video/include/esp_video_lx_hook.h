/*
 * Launcher patch (README_LAUNCHER.md): lets drivers/lx_camdrv adjust what the ISP pipeline's image
 * algorithms (esp_ipa) see and decide, for the camera's picture controls (exposure, white balance,
 * colour, sharpness). Both run on the pipeline's task, once per frame; NULL = not used.
 *   stats: the frame's statistics, before esp_ipa_pipeline_process (e.g. exposure compensation)
 *   meta:  what the algorithms decided, before it is sent to the ISP and the sensor
 */
#pragma once

#include "esp_ipa_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*stats)(esp_ipa_stats_t *stats);
    void (*meta)(esp_ipa_metadata_t *meta, const esp_ipa_sensor_t *sensor);
} esp_video_lx_isp_hook_t;

extern esp_video_lx_isp_hook_t esp_video_lx_isp_hook;

#ifdef __cplusplus
}
#endif
