/*
 * BSP implementation — Guition ESP32-P4 4.3" (reference board).
 * SD card, shared I2C bus and board info here; display, touch and audio in
 * their own files. Capability bits are set as each device comes up.
 */
#include <stdio.h>
#include "board_internal.h"
#include "esp_bit_defs.h"
#include "board_pins.h"

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bsp";

/* boards/guition_p4_43_v3 builds these sources for a rev v3.x chip, under its own id */
#ifdef BOARD_CHIP_V3
#define BOARD_ID   "guition_p4_43_v3"
#define BOARD_NAME "Guition ESP32-P4 4.3\" 480x800 (chip v3)"
#else
#define BOARD_ID   "guition_p4_43"
#define BOARD_NAME "Guition ESP32-P4 4.3\" 480x800"
#endif

static bsp_info_t s_info = {
    .id        = BOARD_ID,
    .name      = BOARD_NAME,
    .caps      = BSP_CAP_USB_HOST,      /* USB-A port on the OTG HS PHY; the rest is set at init */
    .display_w = BOARD_LCD_H_RES,
    .display_h = BOARD_LCD_V_RES,
    .display_rot = 270,
};

static bool s_sd_mounted;
static sdmmc_card_t *s_sd_card;          /* for bsp_sdcard_unmount */
static sd_pwr_ctrl_handle_t s_sd_pwr;
static char s_sd_mp[16];
static i2c_master_bus_handle_t s_i2c;

esp_err_t bsp_init(void)
{
    i2c_master_bus_config_t cfg = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_TP_I2C_SDA,
        .scl_io_num = BOARD_TP_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = 1,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &s_i2c);
    if (err != ESP_OK) ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
    return ESP_OK;      /* touch / audio report their own absence */
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_i2c;
}

void board_set_cap(uint32_t cap)
{
    s_info.caps |= cap;
}

const bsp_info_t *bsp_info(void)
{
    return &s_info;
}

esp_err_t bsp_sdcard_mount(const char *mount_point)
{
    if (s_sd_mounted) return ESP_OK;

    sd_pwr_ctrl_ldo_config_t ldo_cfg = { .ldo_chan_id = BOARD_SD_LDO_CHAN };
    sd_pwr_ctrl_handle_t pwr = NULL;
    esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo_cfg, &pwr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD LDO init failed: %s", esp_err_to_name(err));
        return err;
    }

    for (int attempt = 1; attempt <= 3; attempt++) {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.slot = SDMMC_HOST_SLOT_0;
        host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
        host.pwr_ctrl_handle = pwr;

        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 4;
        slot.clk = BOARD_SD_CLK;
        slot.cmd = BOARD_SD_CMD;
        slot.d0  = BOARD_SD_D0;
        slot.d1  = BOARD_SD_D1;
        slot.d2  = BOARD_SD_D2;
        slot.d3  = BOARD_SD_D3;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

        esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
            .format_if_mount_failed = false,
            .max_files = 16,
            .allocation_unit_size = 16 * 1024,
        };

        sdmmc_card_t *card = NULL;
        err = esp_vfs_fat_sdmmc_mount(mount_point, &host, &slot, &mount_cfg, &card);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "SD mounted at %s (%s, %llu MB)", mount_point, card->cid.name,
                     ((uint64_t)card->csd.capacity * card->csd.sector_size) >> 20);
            s_sd_mounted = true;
            s_sd_card = card;
            s_sd_pwr = pwr;
            snprintf(s_sd_mp, sizeof(s_sd_mp), "%s", mount_point);
            board_set_cap(BSP_CAP_SDCARD);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "SD mount attempt %d failed: %s", attempt, esp_err_to_name(err));

        /* Power-cycle the card through the LDO before retrying */
        sd_pwr_ctrl_del_on_chip_ldo(pwr);
        pwr = NULL;
        if (attempt == 3) break;
        vTaskDelay(pdMS_TO_TICKS(500));
        if (sd_pwr_ctrl_new_on_chip_ldo(&ldo_cfg, &pwr) != ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (pwr) sd_pwr_ctrl_del_on_chip_ldo(pwr);     /* free for a later try */
    return err;
}

bool bsp_sdcard_mounted(void)
{
    return s_sd_mounted;
}

/* The SDMMC host stays up: the C6 may be on its other slot (SDIO). Only the card goes. */
static esp_err_t sd_host_keep(void) { return ESP_OK; }

esp_err_t bsp_sdcard_unmount(void)
{
    if (!s_sd_mounted) return ESP_OK;
    s_sd_card->host.flags &= ~SDMMC_HOST_FLAG_DEINIT_ARG;
    s_sd_card->host.deinit = sd_host_keep;
    esp_err_t err = esp_vfs_fat_sdcard_unmount(s_sd_mp, s_sd_card);
    if (err != ESP_OK) ESP_LOGW(TAG, "SD unmount: %s", esp_err_to_name(err));
    s_sd_card = NULL;
    s_sd_mounted = false;
    if (s_sd_pwr) sd_pwr_ctrl_del_on_chip_ldo(s_sd_pwr);    /* card power off; the next mount turns it on */
    s_sd_pwr = NULL;
    ESP_LOGI(TAG, "SD unmounted");
    return err;
}

/* Pins for apps (IRQ interface): the 2x13 header JP1 (Guition's pinout picture; no schematic found).
 * 34/35 are on it too but are strapping pins (35 = BOOT): left out. With the launcher's GPIO gamepad
 * add-on fitted, its pins (board_pins.h BOARD_PAD_*, BOARD_PADDLE_ADC) are its, which leaves 31. */
uint64_t bsp_app_gpio_mask(void)
{
    uint64_t m = BIT64(28) | BIT64(29) | BIT64(30) | BIT64(31) | BIT64(32) | BIT64(33) | BIT64(49) | BIT64(50) | BIT64(51) | BIT64(52);
    if (bsp_info()->caps & (BSP_CAP_GPIO_PAD | BSP_CAP_PADDLE))
        m = BIT64(31);
    return m;
}

/* The C6 on SDIO (esp_hosted), the P4 Function EV board's pins (both 4.3" images) */
const bsp_c6_sdio_t *bsp_c6_sdio(void)
{
    static const bsp_c6_sdio_t c6 = {
        .slot = 1, .width = 4,
        .clk = 18, .cmd = 19, .d0 = 14, .d1 = 15, .d2 = 16, .d3 = 17,
        .reset = 54, .clock_khz = 40000, .queue = 12,
    };
    return &c6;
}

/* Brownout detector level (bsp.h): IDF's default */
int bsp_brownout_level(void)
{
    return 7;
}
