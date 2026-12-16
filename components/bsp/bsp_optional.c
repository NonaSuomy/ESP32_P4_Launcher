#include "bsp.h"

/* Optional board features. Board-specific strong definitions override these defaults. */
__attribute__((weak)) esp_err_t bsp_ethernet_init(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

__attribute__((weak)) bool bsp_ethernet_info(bsp_ethernet_info_t *out)
{
    if (out) *out = (bsp_ethernet_info_t){0};
    return false;
}

/* Boards without a microphone keep the optional capture path inert. */
__attribute__((weak)) esp_err_t bsp_audio_in_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

__attribute__((weak)) void bsp_audio_in_stop(void) {}

__attribute__((weak)) int bsp_audio_in_rate(void)
{
    return 0;
}

__attribute__((weak)) size_t bsp_audio_in_read(int16_t *mono, size_t frames, uint32_t timeout_ms)
{
    (void)mono;
    (void)frames;
    (void)timeout_ms;
    return 0;
}

__attribute__((weak)) void bsp_audio_in_gain(int db)
{
    (void)db;
}

__attribute__((weak)) bool bsp_touch_describe(char *buf, size_t len)
{
    if (buf && len) buf[0] = 0;
    return false;
}

/* No C6 on SDIO, or one wired as the build's esp_hosted settings say */
__attribute__((weak)) const bsp_c6_sdio_t *bsp_c6_sdio(void)
{
    return NULL;
}

__attribute__((weak)) int bsp_wifi_max_tx_qdbm(void)
{
    return 0;
}

__attribute__((weak)) int bsp_brownout_level(void)
{
    return -1;
}
