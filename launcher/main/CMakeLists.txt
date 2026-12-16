idf_component_register(
    SRCS "main.c" "crash_report.c" "home.c" "store.c" "lv_mem_psram.c"
    INCLUDE_DIRS "."
    EMBED_FILES "../../apps/common/icons/folder_community.png" "../../apps/common/icons/store.png"
    REQUIRES board bsp lx_loader lx_devlink lx_comp lx_audio lx_input lx_usbdisk lx_common lx_update lx_net lx_web lvgl
             nvs_flash heap hal esp_hw_support esp_mm esp_timer esp_driver_tsens fatfs vfs json esp_app_format espcoredump
)

# lv_mem_psram.c is LVGL's allocator (CONFIG_LV_USE_CUSTOM_MALLOC): only LVGL calls it, and LVGL's
# library is linked after this one, so the linker is told to take it in
foreach(sym lv_mem_init lv_mem_deinit lv_malloc_core lv_realloc_core lv_free_core lv_mem_monitor_core lv_mem_test_core)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ${sym}")
endforeach()
