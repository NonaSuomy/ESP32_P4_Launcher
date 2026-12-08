idf_component_register(
    SRCS "lx_usbdisk.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES usb fatfs vfs esp_timer
)
