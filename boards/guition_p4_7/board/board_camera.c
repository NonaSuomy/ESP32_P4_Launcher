/*
 * Camera: OV02C10 on MIPI-CSI (1 lane), SCCB 0x36 on the touch / codec I2C bus. The module has no reset or
 * power-down line and its own oscillator. drivers/lx_camdrv does the work (bsp_camera_*).
 */
#include "board_internal.h"
#include "lx_camdrv.h"

const lx_camdrv_cfg_t *lx_camdrv_board_cfg(void)
{
    static lx_camdrv_cfg_t c;
    c = (lx_camdrv_cfg_t){
        .i2c = board_i2c_bus(), .sccb_hz = 100000,
        .probe_addr = 0x36, .probe_reg_hi = 0x300A, .probe_reg_lo = 0x300B, .probe_id = 0x5602,
        .reset_pin = -1, .pwdn_pin = -1,
    };
    return &c;
}
