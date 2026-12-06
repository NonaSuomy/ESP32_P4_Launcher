/*
 * DevLink — remote development service over USB-Serial-JTAG.
 * Protocol: docs/ARCHITECTURE.md §7.8 and devlink_proto.h; host side: tools/papp_dev.py.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Installs the configured DevLink transport(s), hooks ESP_LOG output, and
 * starts the command task(s). Call after SD mount and lx_app_init(). */
/* First thing in app_main: keep the boot log for DL_BOOTLOG */
void lx_devlink_early_init(void);
esp_err_t lx_devlink_start(void);
/* Stops (true) and restarts (false) DevLink while an app has USB-C as a device of its own (lx_usbd). */
void lx_devlink_pause(bool pause);
/* DevLink over the network (TCP, CONFIG_LX_DEVLINK_TCP): switched on and off in Settings -> Wi-Fi,
 * off by default, kept in /sd/config/devlink.txt. While it is on, Wi-Fi stays up while apps run so a
 * host can go on monitoring or stopping them. */
bool        lx_devlink_network_available(void);   /* compiled in and its task running */
bool        lx_devlink_network_enabled(void);     /* switched on */
void        lx_devlink_network_set(bool on);      /* from the UI task: writes the card */
const char *lx_devlink_network_pin(void);         /* the six-digit PIN */
uint16_t    lx_devlink_network_port(void);

/* Counts changes to /sd/apps made over DevLink (put, rm, mkdir, rename): the home screen rescans */
uint32_t lx_devlink_app_changes(void);

/* Log sink for app output (pass to lx_app_init). */
void lx_devlink_app_log(const char *text, size_t len);

/* App exit notification (pass to lx_app_init). */
void lx_devlink_app_exited(const char *path, int code, bool forced,
                           uint32_t leaked_allocs, uint32_t leaked_files);

#ifdef __cplusplus
}
#endif
