/*
 * ESP-NOW over the C6 link: the launcher's own extension to the C6's esp_hosted firmware (c6_ext/,
 * built in by tools/build_c6_fw.py), carried by esp_hosted's peer data messages (custom RPC). Shared by
 * the C6 side (c6_ext/lx_espnow_c6.c) and the P4 side (lx_espnow.c); no ESP-IDF types.
 *
 * P4 -> C6, message LXEN_MSG_TO_C6:   [cmd][seq][arguments]
 * C6 -> P4, message LXEN_MSG_TO_HOST: [event][...]
 *   LXEN_EV_REPLY [seq][cmd][err: i32 LE, an esp_err_t][reply data]    every command but SEND
 *   LXEN_EV_RECV  [src 6][dst 6][rssi i8][channel][data]
 *   LXEN_EV_SENT  [id: u16 LE][mac 6][status: LXEN_SENT_*]             one per SEND, in order
 *   LXEN_EV_BATCH [n][len u16 LE][RECV or SENT message] x n           what queued up meanwhile, in order
 *                 (one message across the C6 link instead of n: esp_hosted's SDIO receive on the P4
 *                 overflows at a few hundred messages a second)
 */
#pragma once

#define LXEN_MSG_TO_C6      0x4C584E31u          /* "LXN1" */
#define LXEN_MSG_TO_HOST    0x4C584E32u          /* "LXN2" */
#define LXEN_EXT_VERSION    1                    /* the C6 firmware's version gets "-lx<this>" */

enum {
    LXEN_CMD_HELLO = 1,     /* -> [ext version][ESP-NOW version][max len: u16 LE][MAC 6][channel][started] */
    LXEN_CMD_START,         /* [channel, 0 = keep] -> [channel]: ESP-NOW on, the broadcast peer added */
    LXEN_CMD_STOP,          /* ESP-NOW off, every peer gone */
    LXEN_CMD_PEER_ADD,      /* [mac 6][channel][encrypt][lmk 16][rate: LXEN_RATE_*] (already there = updated) */
    LXEN_CMD_PEER_DEL,      /* [mac 6] */
    LXEN_CMD_SEND,          /* [id: u16 LE][mac 6][data]: no reply, an LXEN_EV_SENT instead */
    LXEN_CMD_CHANNEL,       /* [channel] -> [channel] (ESP_ERR_WIFI_* while joined to a network) */
    LXEN_CMD_PMK,           /* [pmk 16] */
    LXEN_CMD_RATE,          /* [mac 6][rate: LXEN_RATE_*] (FF:FF.. = broadcast) */
};

enum { LXEN_RATE_1M, LXEN_RATE_2M, LXEN_RATE_6M, LXEN_RATE_12M, LXEN_RATE_24M, LXEN_RATE_54M, LXEN_RATE_COUNT };

enum {
    LXEN_EV_REPLY = 0x81,
    LXEN_EV_RECV,
    LXEN_EV_SENT,
    LXEN_EV_BATCH,
};

#define LXEN_BATCH_MAX      4096                 /* bytes of one LXEN_EV_BATCH message */

enum {
    LXEN_SENT_OK = 0,       /* delivered (unicast: acknowledged; broadcast: on the air) */
    LXEN_SENT_NO_ACK = 1,   /* unicast: nobody acknowledged it */
    LXEN_SENT_FAILED = 2,   /* not sent (unknown peer, ESP-NOW off, its queue full) */
};

#define LXEN_MAX_DATA       1470                 /* ESP-NOW v2; v1 peers take 250 */
