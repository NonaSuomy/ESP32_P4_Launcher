/*
 * Camera: SmartSens SC202CS (sold as "SC2356", 2 MP) on MIPI-CSI (1 lane), SCCB 0x36 on the system I2C bus.
 * The module takes its 24 MHz clock from GPIO 36 (LEDC, as M5Stack's bsp_cam_osc_init in M5Tab5-UserDemo);
 * its reset is I/O expander 1 P6, released at boot (expanders_init). drivers/lx_camdrv does the work.
 * 1280x720 RAW8 30 fps (CONFIG_CAMERA_SC202CS_MIPI_RAW8_1280X720_30FPS, M5Stack's choice).
 */
#include "board_internal.h"
#include "board_pins.h"
#include "lx_camdrv.h"

#include "driver/ledc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "board_cam";

/* LEDC timer 0 / channel 0 drive the backlight (board_display.c). All LEDC timers share one clock source:
 * both use the 80 MHz PLL (24 MHz from it is a fractional divider, as M5Stack's LEDC_AUTO_CLK gets) */
#define CAM_XCLK_TIMER   LEDC_TIMER_1
#define CAM_XCLK_CHANNEL LEDC_CHANNEL_1
#define CAM_XCLK_HZ      24000000

static void xclk_start(void)
{
    static bool on;
    if (on) return;
    const ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_1_BIT, .timer_num = CAM_XCLK_TIMER,
        .freq_hz = CAM_XCLK_HZ, .clk_cfg = LEDC_USE_PLL_DIV_CLK,     /* = the backlight timer's source */
    };
    esp_err_t err = ledc_timer_config(&t);
    if (err == ESP_OK) {
        const ledc_channel_config_t c = {
            .gpio_num = BOARD_CAM_XCLK, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = CAM_XCLK_CHANNEL,
            .timer_sel = CAM_XCLK_TIMER, .duty = 1, .hpoint = 0, .sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE,
        };
        err = ledc_channel_config(&c);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera clock on GPIO %d: %s", BOARD_CAM_XCLK, esp_err_to_name(err));
        return;
    }
    on = true;
    vTaskDelay(pdMS_TO_TICKS(20));      /* the sensor wakes on its clock */
}

const lx_camdrv_cfg_t *lx_camdrv_board_cfg(void)
{
    static lx_camdrv_cfg_t c;
    xclk_start();
    c = (lx_camdrv_cfg_t){
        .i2c = board_i2c_bus(), .sccb_hz = 400000,
        .probe_addr = 0x36, .probe_reg_hi = 0x3107, .probe_reg_lo = 0x3108, .probe_id = 0xEB52,
        .reset_pin = -1, .pwdn_pin = -1,
    };
    return &c;
}
