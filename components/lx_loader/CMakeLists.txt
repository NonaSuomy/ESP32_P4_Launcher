idf_component_register(
    SRCS "lx_app.c" "lx_services.c" "lx_svc_disp.c" "lx_svc_audio.c" "lx_svc_mic.c" "lx_svc_usb_mic.c" "lx_svc_input.c" "lx_svc_thrd.c" "lx_svc_ui.c" "lx_svc_net.c" "lx_svc_ble.c" "lx_svc_ble_bd.c" "lx_bt.c" "lx_bt_usb.c" "lx_bt_speaker.c" "lx_bt_pads.c" "lx_bt_testpad.c" "lx_lpram.c" "lx_svc_usbh.c" "lx_svc_pwr.c" "lx_svc_irq.c" "lx_svc_codec.c" "lx_svc_cam.c" "lx_mp4.c" "lx_demux.c" "lx_svc_espn.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES papp_abi esp_mm
    PRIV_REQUIRES lx_common bsp lx_comp lx_audio lx_input esp_timer heap esp_system lx_ui lx_net lx_usbdisk lwip mbedtls esp_hw_support fatfs bt espressif__esp_hosted usb lx_usbd esp_driver_gpio esp_driver_gptimer esp_hid esp_driver_jpeg espressif__esp_audio_codec
)

# BLE: esp_hosted 2.x starts the C6's controller on request; 1.4 (Tab5) runs it from the C6's boot
idf_component_get_property(hosted_dir espressif__esp_hosted COMPONENT_DIR)
file(STRINGS "${hosted_dir}/idf_component.yml" hosted_line REGEX "^version:")
string(REGEX MATCH "[0-9]+" hosted_major "${hosted_line}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE LX_HOSTED_MAJOR=${hosted_major})

# Bluetooth host on the P4 with the controller on the C6: esp_hosted 2.x enables it per stack
# (ESP_HOSTED_ENABLE_BT_*), 3.x has one switch (ESP_HOSTED_HOST_FEAT_BT) and the stack is IDF's choice
if(CONFIG_ESP_HOSTED_HOST_FEAT_BT OR CONFIG_ESP_HOSTED_ENABLE_BT_BLUEDROID OR CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE)
    if(CONFIG_BT_BLUEDROID_ENABLED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE LX_BT_BLUEDROID=1)
        # Realtek RTL8761B(U) USB dongles: firmware sent at start (lx_bt_usb.c), third_party/rtl_bt/README.md
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../../third_party/rtl_bt/rtl8761bu_fw.bin" BINARY)
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../../third_party/rtl_bt/rtl8761bu_config.bin" BINARY)
    elseif(CONFIG_BT_NIMBLE_ENABLED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE LX_BT_NIMBLE=1)
    endif()
endif()

# Test aid: idf.py -DLX_BT_TESTPAD=1 builds a launcher that poses as a BLE gamepad (lx_bt_testpad.c)
if(LX_BT_TESTPAD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LX_BT_TESTPAD=1)
endif()
