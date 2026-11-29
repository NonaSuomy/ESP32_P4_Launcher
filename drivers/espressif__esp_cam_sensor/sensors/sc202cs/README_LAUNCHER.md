The SC202CS driver (sc202cs.c, include/, private_include/, Kconfig.sc202cs) and `cfg/sc202cs_default.json` are
esp-video-components' (commit ce96625, 2025-12-08), newer than the rest of the esp_cam_sensor vendored here: the
older driver had no ESP_CAM_SENSOR_EXPOSURE_US / GROUP_EXP_GAIN, so the ISP's auto exposure could change only the
gain (the Tab5's picture stayed white at full gain), and no IPA file.

Changes to fit this esp_cam_sensor's core: the format table's `tline_ns` (a newer isp_info field) is left out,
GROUP_EXP_GAIN takes `exposure_us` only (the newer core also has `exposure_val`), the unused
SC202CS_SUPPORT_NUM (CONFIG_CAMERA_SC202CS_MAX_SUPPORT) is gone. And in the IPA file: its 2292 K colour matrix had 4.5445, and IDF 5.5's ISP takes values in
[-4, 4] only (esp_isp_ccm_configure: "Matrix[2][2] value 4.209 is out of range", the AWB's blend between
2292 K and 2517 K), so the 2292 K entry carries the 2517 K matrix.
