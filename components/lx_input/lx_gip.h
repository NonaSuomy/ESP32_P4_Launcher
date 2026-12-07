/*
 * MS-GIPUSB — the Xbox One / Series pad protocol — as pure data handling.
 *
 * Kept apart from the USB host plumbing in lx_input_xinput.c so the parsing can be
 * tested on a PC against captured packets, with no ESP-IDF and no pad attached.
 *
 * Packet layout:  [0] command  [1] flags  [2] sequence  [3] payload length  [4..] payload
 *
 * A GIP pad enumerates, announces itself with HELLO and then stays dark — the flashing
 * light means "waiting for the power-on packet", not "no USB". The host answers on the
 * interrupt OUT endpoint; only then does the pad stream INPUT packets. Any packet whose
 * flags carry LX_GIP_FLAG_ACK must be acknowledged, or the pad repeats it.
 *
 * Command numbers and payload offsets are the ones the project's test pads use, checked
 * against the captures in tests/host/. They are not a complete implementation of the
 * protocol: unknown commands are reported once by the driver rather than guessed at.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "papp_abi.h"

#define LX_GIP_CMD_ACK    0x01
#define LX_GIP_CMD_HELLO  0x02
/* Sent once after the handshake (045E:0B12 sends 03 20 02 04 83 01 00 00). Not interpreted
 * yet — logged, not warned about, so a normal connect stays quiet. */
#define LX_GIP_CMD_DEVICE 0x03
#define LX_GIP_CMD_VKEY   0x07
#define LX_GIP_CMD_INPUT  0x20
#define LX_GIP_FLAG_ACK   0x10

#define LX_GIP_HEADER_LEN 4
#define LX_GIP_INPUT_LEN  18    /* header + buttons, two triggers and four 16-bit axes */

typedef struct {
    uint8_t cmd, flags, seq, len;
} lx_gip_hdr_t;

typedef struct {
    uint32_t buttons;           /* PAPP_BTN_* bits */
    uint16_t lt, rt;            /* analog triggers, 0..65535 (the pad's 10-bit values scaled) */
    int16_t lx, ly, rx, ry;     /* sticks, deadzoned, Y down-positive like every other pad */
} lx_gip_input_t;

/* Header of any packet; false if there are not even four bytes. */
bool lx_gip_header(const uint8_t *d, size_t n, lx_gip_hdr_t *h);

/* Buttons and axes from an INPUT packet. False if it is not one, or too short. */
bool lx_gip_parse_input(const uint8_t *d, size_t n, int deadzone, lx_gip_input_t *out);

/* Guide button from a VKEY packet, which arrives on its own between INPUT packets. */
bool lx_gip_parse_vkey(const uint8_t *d, size_t n, bool *home);

/* Pads that need the second (Series) init packet after the power-on one. */
bool lx_gip_series_init(uint16_t pid);

/* The ACK for a packet that asked for one. Returns the length, 0 if it needs none.
 * out must hold at least LX_GIP_ACK_LEN bytes. */
#define LX_GIP_ACK_LEN 13
size_t lx_gip_build_ack(const lx_gip_hdr_t *h, uint8_t *out, size_t cap);
