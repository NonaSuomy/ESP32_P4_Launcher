/* Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (7" 1024x600 EK79007 MIPI-DSI, GT911, ES8311) pin map.
 * Display, backlight and touch from Mallow's (youkorr) port, which ran on the board; SD card, I2C and
 * audio as on the Waveshare 3.5" (Waveshare's BSP for that board), which Mallow's port also used. */
#pragma once

#define BOARD_LCD_H_RES     1024
#define BOARD_LCD_V_RES     600
#define BOARD_LCD_BL_GPIO   32      /* PWM, active low */
#define BOARD_LCD_RST       33
#define BOARD_DSI_PHY_LDO_CHAN 3
#define BOARD_DSI_PHY_LDO_MV   2500
#define BOARD_DSI_LANE_MBPS 900
#define BOARD_PCLK_MHZ      52
#define BOARD_HPW           10
#define BOARD_HBP           160
#define BOARD_HFP           160
#define BOARD_VPW           1
#define BOARD_VBP           23
#define BOARD_VFP           12

#define BOARD_I2C_PORT      1       /* shared by GT911 and ES8311 */
#define BOARD_I2C_SDA       7
#define BOARD_I2C_SCL       8

#define BOARD_TP_RST        23

#define BOARD_I2S_MCLK      13
#define BOARD_I2S_BCLK      12
#define BOARD_I2S_WS        10
#define BOARD_I2S_DOUT      9
#define BOARD_I2S_DIN       11
#define BOARD_AUDIO_PA      53
#define BOARD_AUDIO_RATE    48000

#define BOARD_SD_CLK        43
#define BOARD_SD_CMD        44
#define BOARD_SD_D0         39
#define BOARD_SD_D1         40
#define BOARD_SD_D2         41
#define BOARD_SD_D3         42
#define BOARD_SD_LDO_CHAN   4
