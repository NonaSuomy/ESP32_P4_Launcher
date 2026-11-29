# MIPI-CSI camera through esp_video (V4L2): shared by the boards that have one. Only those boards build it:
# boards/<id>/extra_components.txt lists drivers/lx_camdrv and drivers/espressif__esp_cam_sensor.
idf_component_register(SRCS "lx_camdrv.c" "lx_camenc.c" "lx_camctl.c" INCLUDE_DIRS "include"
                       REQUIRES bsp esp_driver_i2c esp_common
                       PRIV_REQUIRES espressif__esp_video espressif__esp_cam_sensor espressif__esp_h264 espressif__esp_ipa esp_timer
                       WHOLE_ARCHIVE)     # bsp_camera_*: the launcher has weak versions, these must win
