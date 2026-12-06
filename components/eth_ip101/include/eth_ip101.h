#pragma once
/* IP101 RMII Ethernet on the ESP32-P4's EMAC, for boards that have one (see eth_ip101.c) */
#include "bsp.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int mdc, mdio;      /* SMI */
    int reset;          /* PHY reset, -1 = none */
    int clock;          /* the 50 MHz RMII reference clock, from the PHY */
    int phy_addr;       /* -1 = find it */
} eth_ip101_pins_t;

esp_err_t eth_ip101_start(const eth_ip101_pins_t *pins);   /* bsp_ethernet_init's work */
bool      eth_ip101_info(bsp_ethernet_info_t *out);        /* bsp_ethernet_info's */

#ifdef __cplusplus
}
#endif
