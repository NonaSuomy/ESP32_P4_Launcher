# esp_driver_cam (copy of ESP-IDF v5.5.6 components/esp_driver_cam, one change)

This copy overrides IDF's component on the boards with a camera (boards/<id>/extra_components.txt) and differs
from it in one place. `test_apps` is left out.

## RAW input passes the CSI bridge through (`csi/src/esp_cam_ctlr_csi.c`, `s_csi_ctlr_format_conversion`)

ESP-IDF 5.5.6 added a colour conversion step in the CSI bridge to `esp_cam_new_csi_ctlr`: when the input and
output colour types differ, it programs the bridge to convert. That step refuses on v1.x chips and for RAW
input, so a sensor -> ISP -> bridge pipeline (RAW10 in, RGB565 / YUV420 out: esp_video, and IDF's own
mipi_isp_dsi example) fails with "failed to configure format conversion". With a RAW input the ISP does the
conversion, so the bridge now passes its output through, as in 5.5.2 (which had no such step).

Redo the change when moving to another ESP-IDF version (or drop the copy once IDF fixes it).
