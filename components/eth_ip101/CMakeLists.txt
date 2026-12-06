# IP101 RMII Ethernet for boards that have it (bsp_ethernet_init / bsp_ethernet_info)
idf_component_register(SRCS "eth_ip101.c" INCLUDE_DIRS "include" REQUIRES bsp esp_eth esp_netif esp_event)
