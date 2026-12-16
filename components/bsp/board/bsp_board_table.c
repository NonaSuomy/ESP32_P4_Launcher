/*
 * The board's table (bsp_board.h), compiled into each boards/<id>/board component with the board's sources,
 * so bsp_board_rename.h is forced in here too: every bsp_##name below is the board's prefixed function.
 * Weak references: a function the board doesn't define is a NULL entry (the dispatcher's default answer).
 */
#include "bsp_board.h"

#define BSP_FN(ret, name, params, args, dflt) extern ret bsp_##name params __attribute__((weak));
#define BSP_FNV(name, params, args)            extern void bsp_##name params __attribute__((weak));
#include "bsp_fns.h"
#undef BSP_FN
#undef BSP_FNV
/* lx_camdrv_cfg_t * really (renamed like the bsp_* functions); the table doesn't need the driver's types */
extern const void *lx_camdrv_board_cfg(void) __attribute__((weak));

static const bsp_board_t s_table = {
#define BSP_FN(ret, name, params, args, dflt) .name = bsp_##name,
#define BSP_FNV(name, params, args)            .name = bsp_##name,
#include "bsp_fns.h"
#undef BSP_FN
#undef BSP_FNV
    .camera_cfg = lx_camdrv_board_cfg,
};

__attribute__((constructor)) static void board_table_register(void)
{
    bsp_board_register(&s_table);
}
