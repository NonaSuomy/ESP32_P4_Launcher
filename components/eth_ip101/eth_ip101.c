/* An IP101 PHY on the P4's RMII EMAC (the Elecrow AIO and Guition 7" boards wire it like Espressif's
 * P4 Function EV board): DHCP, preferred over the hosted Wi-Fi when it has an address. The boards
 * implement bsp_ethernet_init / bsp_ethernet_info with these. */
#include "eth_ip101.h"

#include <stdio.h>
#include <string.h>
#include "esp_eth.h"
#include "esp_eth_netif_glue.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "eth_ip101";
static esp_eth_handle_t s_eth;
static esp_netif_t *s_netif;
static esp_eth_netif_glue_handle_t s_glue;
static bool s_eth_disconnected_handler;
static bool s_eth_connected_handler;
static bool s_got_ip_handler;
static bool s_lost_ip_handler;
static volatile bool s_link_up;

/* esp_eth_start waits for the link's auto-negotiation (up to 4 s with no cable): not at start-up */
static void start_task(void *arg)
{
    esp_err_t err = esp_eth_start((esp_eth_handle_t)arg);
    if (err == ESP_OK) ESP_LOGI(TAG, "IP101 Ethernet started");
    else ESP_LOGW(TAG, "IP101 Ethernet did not start: %s", esp_err_to_name(err));
    vTaskDelete(NULL);
}

static void ethernet_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == ETH_EVENT && id == ETHERNET_EVENT_CONNECTED) {
        s_link_up = true;
        ESP_LOGI(TAG, "Ethernet link up");
    } else if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) {
        s_link_up = false;
        ESP_LOGI(TAG, "Ethernet link down");
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_LOST_IP) {
        ESP_LOGI(TAG, "Ethernet address lost");
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        ESP_LOGI(TAG, "Ethernet address " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

esp_err_t eth_ip101_start(const eth_ip101_pins_t *pins)
{
    if (s_eth) return ESP_OK;

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num = pins->mdc;
    emac_cfg.smi_gpio.mdio_num = pins->mdio;
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac_cfg.clock_config.rmii.clock_gpio = pins->clock;

    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = pins->phy_addr;
    phy_cfg.reset_gpio_num = pins->reset;

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_cfg);
    if (!mac || !phy) {
        if (mac) mac->del(mac);
        if (phy) phy->del(phy);
        return ESP_ERR_NO_MEM;
    }

    esp_eth_handle_t candidate = NULL;
    esp_err_t err = esp_eth_driver_install(&(esp_eth_config_t)ETH_DEFAULT_CONFIG(mac, phy), &candidate);
    if (err != ESP_OK) goto fail;

    esp_netif_inherent_config_t inherent = ESP_NETIF_INHERENT_DEFAULT_ETH();
    inherent.route_prio = 150; /* prefer wired Ethernet over the hosted Wi-Fi STA (priority 100) */
    esp_netif_config_t net_cfg = {
        .base = &inherent,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
    };
    s_netif = esp_netif_new(&net_cfg);
    if (!s_netif) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    s_glue = esp_eth_new_netif_glue(candidate);
    if (!s_glue) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    err = esp_netif_attach(s_netif, s_glue);
    if (err != ESP_OK) goto fail;

    err = esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED, ethernet_event, NULL);
    if (err != ESP_OK) goto fail;
    s_eth_disconnected_handler = true;
    err = esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_CONNECTED, ethernet_event, NULL);
    if (err != ESP_OK) goto fail;
    s_eth_connected_handler = true;
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, ethernet_event, NULL);
    if (err != ESP_OK) goto fail;
    s_got_ip_handler = true;
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, ethernet_event, NULL);
    if (err != ESP_OK) goto fail;
    s_lost_ip_handler = true;

    if (xTaskCreate(start_task, "eth_start", 3072, candidate, 5, NULL) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    s_eth = candidate;
    return ESP_OK;

fail:
    if (s_eth_connected_handler) {
        esp_event_handler_unregister(ETH_EVENT, ETHERNET_EVENT_CONNECTED, ethernet_event);
        s_eth_connected_handler = false;
    }
    if (s_eth_disconnected_handler) {
        esp_event_handler_unregister(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED, ethernet_event);
        s_eth_disconnected_handler = false;
    }
    if (s_got_ip_handler) {
        esp_event_handler_unregister(IP_EVENT, IP_EVENT_ETH_GOT_IP, ethernet_event);
        s_got_ip_handler = false;
    }
    if (s_lost_ip_handler) {
        esp_event_handler_unregister(IP_EVENT, IP_EVENT_ETH_LOST_IP, ethernet_event);
        s_lost_ip_handler = false;
    }
    if (s_glue) {
        esp_eth_del_netif_glue(s_glue);
        s_glue = NULL;
    }
    if (s_netif) {
        esp_netif_destroy(s_netif);
        s_netif = NULL;
    }
    if (candidate) esp_eth_driver_uninstall(candidate);
    mac->del(mac);
    phy->del(phy);
    ESP_LOGW(TAG, "IP101 Ethernet unavailable: %s", esp_err_to_name(err));
    return err;
}

bool eth_ip101_info(bsp_ethernet_info_t *out)
{
    if (!out) return false;
    *out = (bsp_ethernet_info_t){0};
    if (!s_netif || !s_link_up) return false;

    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(s_netif, &ip) != ESP_OK || ip.ip.addr == 0) return false;
    snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
    out->address = ip.ip.addr;
    out->netmask = ip.netmask.addr;
    out->gateway = ip.gw.addr;
    esp_netif_dns_info_t dns;
    if (esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK)
        out->dns = dns.ip.u_addr.ip4.addr;
    return true;
}
