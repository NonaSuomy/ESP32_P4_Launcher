idf_component_register(
    SRCS "board.c" "board_display.c" "board_touch.c" "board_audio.c" "board_buttons.c" "board_rtc.c" "esp_lcd_st7701.c" "esp_lcd_st7701_mipi.c"
    INCLUDE_DIRS "."
    REQUIRES bsp fatfs vfs sdmmc esp_driver_sdmmc esp_driver_gpio esp_lcd esp_hw_support esp_mm esp_driver_i2c esp_driver_i2s esp_adc
    WHOLE_ARCHIVE       # implements the bsp.h contract: link every file, callers sit in any component
)
# bsp.h through the board table (components/bsp/bsp_board.h): this board's bsp_* functions get the prefix
# g43_ and bsp_board_table.c registers them, so boards can be linked side by side (docs/MULTI_BOARD_PLAN.md)
target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../components/bsp/board/bsp_board_table.c")
target_compile_options(${COMPONENT_LIB} PRIVATE -include bsp_board_rename.h)
target_compile_definitions(${COMPONENT_LIB} PRIVATE BSP_BOARD_PREFIX=g43_)
