/*
 * A board's table of bsp.h functions (docs/MULTI_BOARD_PLAN.md, "BSP dispatch").
 *
 * Each boards/<id>/board component compiles its sources with bsp_board_rename.h forced in, so its bsp_*
 * functions carry the board's prefix, and links components/bsp/board/bsp_board_table.c, which fills one of
 * these tables from them and registers it before app_main. components/bsp/bsp_dispatch.c defines the real
 * bsp_* functions: they forward to the board picked at the first call (the one whose id the image names, see
 * bsp_board_pick), or answer as the board has nothing (NULL entry: ESP_ERR_NOT_SUPPORTED, 0, -1, false).
 * Only the launcher's start-up and the table files need this header; everything else keeps calling bsp.h.
 */
#pragma once

#include "bsp.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bsp_board {
#define BSP_FN(ret, name, params, args, dflt) ret (*name) params;
#define BSP_FNV(name, params, args)            void (*name) params;
#include "bsp_fns.h"
#undef BSP_FN
#undef BSP_FNV
    /* The board's lx_camdrv_cfg_t (drivers/lx_camdrv), NULL = no camera: lx_camdrv asks for it through
     * bsp_board_camera_cfg, as the driver is shared by the boards of an image */
    const void *(*camera_cfg)(void);
} bsp_board_t;

/* Called by each board's table file before app_main (up to 8 boards). */
void bsp_board_register(const bsp_board_t *board);

/* The board the bsp_* functions forward to; picked at the first call: the registered board whose
 * "launcher_<id>" (or "launcher" for guition_p4_43) is the image's project name, else the only one,
 * else the first registered. */
const bsp_board_t *bsp_board_pick(void);

/* The picked board's camera settings (lx_camdrv_cfg_t), NULL when it has no camera */
const void *bsp_board_camera_cfg(void);

#ifdef __cplusplus
}
#endif
