# esp_h264 1.0.4, vendored for the launcher

Copy of the component manager's espressif/esp_h264 1.0.4 (without test_apps, hashes and the ESP32-S3 libraries
and assembly: the launcher builds for the P4 only), used by
drivers/lx_camdrv (lx_camenc.c) on the boards with a camera (boards/<id>/extra_components.txt).

Changes:

- hw/src/esp_h264_enc_hw_param.c, hw/src/esp_h264_enc_single_hw.c: the reference-frame buffer (93 KB at
  1288 wide) and the deblocking temp buffer fall back to PSRAM when internal RAM has no block that big.
  Upstream allocates them in internal RAM only; with an app running the launcher's largest internal block
  is ~64 KB, so the encoder could not open.

Redo these when moving to another esp_h264 version.
