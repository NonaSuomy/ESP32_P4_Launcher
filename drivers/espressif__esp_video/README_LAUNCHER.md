# esp_video 1.1.0, vendored for the launcher

Copy of the component manager's espressif/esp_video 1.1.0 (without examples, test_apps, hashes), used by
drivers/lx_camdrv on the boards with a camera (boards/<id>/extra_components.txt).

Changes:

- src/device/esp_video_isp_device.c: the esp_isp_*_config_t locals are zero-initialised (`= {0}`).
  IDF 5.5.6 added fields esp_video 1.1.0 does not set (AWB `subwindow`, checked on rev >= 3.0 chips:
  stack garbage gave "subwindow exceeds window range" and STREAMON failed).

- include/esp_video_lx_hook.h + src/esp_video_isp_pipeline.c: `esp_video_lx_isp_hook` (stats before the IPA, metadata
  after it), set by drivers/lx_camdrv for the camera's picture controls (CAM v2 `control_set`).
- src/esp_video_isp_pipeline.c config_ccm: the IPA's colour matrix is clamped to [-3.99, 3.99]. IDF 5.5's ISP
  refuses values outside [-4, 4], and the SC202CS (Tab5) file's warm-light blend reached 4.17: every CCM update
  failed ("Matrix[2][2] value 4.17 is out of range").
- src/device/esp_video_isp_device.c isp_init_ccm_param: the same clamp after the red/blue balance gains are
  multiplied in (they reached 4.82 on the Tab5). Without it the next run's STREAMON failed ("failed to start ISP
  pipeline"), since the ISP device keeps the last gains.
Redo these when moving to another esp_video version.
