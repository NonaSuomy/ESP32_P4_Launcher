/*
 * ESP-NOW through the C6: the P4 side of the launcher's C6 firmware extension (lx_espnow_proto.h).
 * The ESPN interface (lx_loader/lx_svc_espn.c) is its user. The C6 must run the launcher's own build
 * of its firmware (tools/build_c6_fw.py: version "2.12.13-lx1"); lx_c6_query probes for it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "lx_espnow_proto.h"

/* LXEN_EV_RECV / LXEN_EV_SENT messages as the C6 sent them; called on esp_hosted's RPC task: be quick */
typedef void (*lx_espnow_event_cb_t)(const uint8_t *msg, size_t len);

/* Asks the C6 (HELLO). ESP_OK: it has the extension, *hello = the reply data (12 bytes, see
 * LXEN_CMD_HELLO); ESP_ERR_NOT_SUPPORTED: stock firmware. */
esp_err_t lx_espnow_probe(uint8_t hello[12]);
int       lx_espnow_ext_version(void);       /* 0 = not there (or not asked yet) */
/* A command and its reply: the C6's esp_err_t, reply data into reply (up to *rlen bytes, *rlen = got) */
esp_err_t lx_espnow_cmd(uint8_t cmd, const void *args, size_t n, uint8_t *reply, size_t *rlen, uint32_t timeout_ms);
/* One packet (no reply; an LXEN_EV_SENT comes for id). Blocks for the RPC to the C6 (~1 ms). */
esp_err_t lx_espnow_send(uint16_t id, const uint8_t mac[6], const void *data, size_t len);
void      lx_espnow_set_event_cb(lx_espnow_event_cb_t cb);
