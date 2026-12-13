/* Guition JC1060P470C (ESP32-P4 7" 1024x600 JD9165 MIPI-DSI, GT911, ES8311 + NS4150) pin map.
 * Taken from the ESP32_P4_Internet_Radio project, which runs on this board. */
#pragma once

#define BOARD_LCD_H_RES     1024
#define BOARD_LCD_V_RES     600
#define BOARD_LCD_BL_GPIO   23      /* PWM */
/* The 2026 "New Panel" (rear label "V2"; every board with a rev v3.x chip has it, some v1.x ones too)
 * needs its own JD9165 table and timing and resets on GPIO 0; the V1 panel resets on GPIO 27.
 * board_display.c tells them apart at start-up. */
#define BOARD_LCD_RST_GPIO_V1   27
#define BOARD_LCD_RST_GPIO_NEW  0
#define BOARD_DSI_PHY_LDO_CHAN 3
#define BOARD_DSI_PHY_LDO_MV   2500

#define BOARD_TP_I2C_SDA    7
#define BOARD_TP_I2C_SCL    8

#define BOARD_I2S_MCLK      13
#define BOARD_I2S_BCLK      12
#define BOARD_I2S_WS        10
#define BOARD_I2S_DOUT      9
/* NS4150 enable (high = on): GPIO 20 on the JC1060P470C_I_W, GPIO 11 on the newer JC1060P470C_I_W_Y
 * (Guition's _Y BSP: there GPIO 20 is USB D+ and the microphone input moved from 11 to 48). Every board
 * with the new panel is a _Y one, and some with the V1 panel (#119): board_is_y = panel reset on GPIO 0. */
#define BOARD_AUDIO_PA_I_W  20
#define BOARD_AUDIO_PA_Y    11
#define BOARD_AUDIO_MIC_I_W 11          /* I2S DIN = the ES8311's ADC */
#define BOARD_AUDIO_MIC_Y   48
#define BOARD_MIC_GAIN_DB   30

#define BOARD_SD_CLK        43
#define BOARD_SD_CMD        44
#define BOARD_SD_D0         39
#define BOARD_SD_D1         40
#define BOARD_SD_D2         41
#define BOARD_SD_D3         42
#define BOARD_SD_LDO_CHAN   4

#define BOARD_I2C_PORT      1       /* shared by GT911 and ES8311 */
#define BOARD_AUDIO_RATE    48000

/* RJ45: IP101 RMII PHY wired like Espressif's P4 Function EV board (RMII data pins 28-30, 34, 35, 49 are
 * the EMAC's own); its 50 MHz reference clock comes from the PHY */
#define BOARD_ETH_MDC       31
#define BOARD_ETH_MDIO      52
#define BOARD_ETH_RESET     51
#define BOARD_ETH_CLOCK     50
#define BOARD_ETH_PHY_ADDR  -1      /* found at start-up */

/* Battery divider 68K / 100K into this ADC2 pin (board_buttons.c) */
#define BOARD_BATTERY_ADC 53
