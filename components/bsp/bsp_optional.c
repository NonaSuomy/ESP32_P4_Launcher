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

__attribute__((weak)) bool bsp_touch_describe(char *buf, size_t len)
{
    if (buf && len) buf[0] = 0;
    return false;
}
