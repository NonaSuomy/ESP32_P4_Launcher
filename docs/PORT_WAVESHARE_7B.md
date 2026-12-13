# Waveshare ESP32-P4-WIFI6-Touch-LCD-7B

Board id `waveshare_p4_7b`, image `launcher_waveshare_p4_7b`. **Community port: not tested by us.** It comes from
Mallow's (youkorr) fork, where it ran on the board; we took its display, touch and backlight settings, wrote the
rest from our Waveshare 3.5" and Guition 7" packages, and only build it.

```powershell
cd launcher; idf.py -B build_waveshare_p4_7b -DLX_BOARD=waveshare_p4_7b -p COMx build flash
```

## Hardware

| Part | Setting |
|---|---|
| Display | 7" 1024×600 EK79007, MIPI-DSI 2 lanes at 900 Mbps, 52 MHz pixel clock, HPW/HBP/HFP 10/160/160, VPW/VBP/VFP 1/23/12; reset GPIO 33; backlight PWM GPIO 32, active low (1 kHz); DSI PHY on LDO3 2.5 V. The panel's own init table (esp_lcd_ek79007's) + COLMOD 0x55 (RGB565), sent by `board_display.c` |
| Orientation | the panel sits upside down: `display_rot` 180 (the compositor, launcher screens and screenshots turn the picture) |
| Touch | GT911 on I2C1 (SDA 7, SCL 8), reset GPIO 23, polled; its points are used as they come (`BOARD_TP_FLIP 1` in `board_touch.c` mirrors both axes, if a board needs it) |
| Audio | ES8311 on I2C1, I2S0 MCLK 13, BCLK 12, WS 10, DOUT 9; amplifier enable GPIO 53; 48 kHz (as on the Waveshare 3.5") |
| SD | SDMMC slot 0, 4-bit, CLK 43, CMD 44, D0-D3 39-42, card supply LDO4 |
| Wi-Fi / BLE | ESP32-C6 over SDIO slot 1 at the P4 defaults: CLK 18, CMD 19, D0-D3 14-17, reset GPIO 54; esp_hosted 3.1.0 at 40 MHz |
| Flash / PSRAM | 16 MB DIO used (the board may have more), 32 MB hex PSRAM at 200 MHz, chip rev v1.x (`ESP32P4_SELECTS_REV_LESS_V3`) |
| Buttons, RTC, battery | none used; no pins offered to apps (IRQ) until the header is checked |

## To check on the board

1. The picture is upright and fills the screen; touch hits where you tap (else `BOARD_TP_FLIP`).
2. Sound from the speaker (Settings volume, the boot chime).
3. Wi-Fi joins; `python tools/papp_dev.py --port COMx net` passes; Settings → Update finds the release.
4. `python tests/board/smoke.py --port COMx`.
