/*
 * Camera: the kit's camera board (EV-Board-Camera V1.0, SmartSens SC2336) on MIPI-CSI (2 lanes), SCCB 0x30 on
 * its own I2C bus: port 1, SDA 45 / SCL 46 (J8, Elecrow's lesson 20 "camera"). The module has its own 24 MHz
 * crystal, its reset pulled up and 2.2K pull-ups on the bus: the P4 drives no clock, reset or power-down.
 * 1024x600 RAW8 30 fps (CONFIG_CAMERA_SC2336_MIPI_RAW8_1024X600_30FPS, Elecrow's choice). drivers/lx_camdrv
 * does the work. NOT TESTED on the hardware yet.
 */
#include "board_internal.h"
#include "board_pins.h"
#include "lx_camdrv.h"

#include "esp_log.h"

static const char *TAG = "board_cam";

static i2c_master_bus_handle_t cam_bus(void)
{
    static i2c_master_bus_handle_t bus;
    if (bus) return bus;
    const i2c_master_bus_config_t cfg = {
        .i2c_port = BOARD_CAM_I2C_PORT, .sda_io_num = BOARD_CAM_I2C_SDA, .scl_io_num = BOARD_CAM_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera I2C bus (port %d, SDA %d, SCL %d): %s", BOARD_CAM_I2C_PORT, BOARD_CAM_I2C_SDA,
                 BOARD_CAM_I2C_SCL, esp_err_to_name(err));
        bus = NULL;
    }
    return bus;
}

const lx_camdrv_cfg_t *lx_camdrv_board_cfg(void)
{
    static lx_camdrv_cfg_t c;
    c = (lx_camdrv_cfg_t){
        .i2c = cam_bus(), .sccb_hz = 100000,
        .probe_addr = 0x30, .probe_reg_hi = 0x3107, .probe_reg_lo = 0x3108, .probe_id = 0xCB3A,
        .reset_pin = -1, .pwdn_pin = -1,
    };
    return &c;
}
