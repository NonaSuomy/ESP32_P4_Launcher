/* Small helpers shared by launcher components. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "sdkconfig.h"

#define LX_LAUNCHER_VERSION  "0.47.0"
#define LX_ABI_STRING        "2.0-preview"

/* The PSRAM (L2) cache line: 64 bytes, or 128 with CONFIG_CACHE_L2_CACHE_LINE_128B. esp_cache_msync()
 * refuses a range whose start or size is not a multiple of it (ESP_ERR_INVALID_ARG, nothing synced),
 * so every buffer the launcher syncs is aligned and sized with these. Internal SRAM's L1 line is 64,
 * which this always covers. */
#define LX_CACHE_LINE        CONFIG_CACHE_L2_CACHE_LINE_SIZE
#define LX_CACHE_ROUND(n)    (((size_t)(n) + LX_CACHE_LINE - 1) & ~(size_t)(LX_CACHE_LINE - 1))

#ifdef __cplusplus
extern "C" {
#endif

/* Standard CRC-32 (IEEE 802.3, same as zlib/binascii.crc32).
 * Chain calls by passing the previous result as `crc`; start with 0. */
uint32_t lx_crc32(uint32_t crc, const void *data, size_t len);

/* The first USB drive is mounted at "/usb" and the others at "/usb1".."/usb3"; apps may also call
 * it "/usb0". For "/usb0" or "/usb0/..." this returns a malloc'd copy with "/usb" in its place (free
 * it), else NULL (the path is used as it is). The services that take a path from an app use it:
 * USB0_ALIAS(path) at the start, USB0_ALIAS_FREE(path) before returning. */
char *lx_path_usb0(const char *path);
#define USB0_ALIAS(p)       char *p##_usb0 = lx_path_usb0(p); if (p##_usb0) (p) = p##_usb0
#define USB0_ALIAS_FREE(p)  free(p##_usb0)

#ifdef __cplusplus
}
#endif
