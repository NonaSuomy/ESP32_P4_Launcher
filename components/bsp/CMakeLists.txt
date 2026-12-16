# Board-independent BSP contract (bsp.h) and the dispatcher that forwards it to the board picked at start-up
# (bsp_board.h). Each board implements it in boards/<id>/board/ and links board/bsp_board_table.c.
idf_component_register(SRCS "bsp_dispatch.c" INCLUDE_DIRS "include" REQUIRES esp_common esp_app_format log)
