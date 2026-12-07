/*
 * MS-GIPUSB parsing. No USB, no ESP-IDF, no globals: everything here is a function of
 * the bytes handed in, which is what makes tests/host/test_gip_parse.py possible.
 */
#include "lx_gip.h"

#include <string.h>

bool lx_gip_header(const uint8_t *d, size_t n, lx_gip_hdr_t *h)
{
    if (!d || !h || n < LX_GIP_HEADER_LEN) return false;
    h->cmd = d[0];
    h->flags = d[1];
    h->seq = d[2];
    h->len = d[3];
    return true;
}

static int16_t deadzone(int16_t v, int dz)
{
    return (dz > 0 && v > -dz && v < dz) ? 0 : v;
}

/* The pad reports Y up-positive and apps expect down-positive. -32768 has no opposite
 * in int16_t, so it flips to the largest positive value rather than overflowing. */
static int16_t flip_y(int16_t v)
{
    return v == INT16_MIN ? INT16_MAX : (int16_t)-v;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* The pad's triggers are 10-bit (0..1023); apps get 0..65535 like the 360 path (r * 257). */
#define GIP_TRIGGER_MAX 1023
static uint16_t trigger(uint16_t raw)
{
    if (raw > GIP_TRIGGER_MAX) raw = GIP_TRIGGER_MAX;
    return (uint16_t)((raw << 6) | (raw >> 4));
}

bool lx_gip_parse_input(const uint8_t *d, size_t n, int dz, lx_gip_input_t *out)
{
    if (!d || !out || n < LX_GIP_INPUT_LEN || d[0] != LX_GIP_CMD_INPUT) return false;

    const uint8_t b0 = d[4], b1 = d[5];
    uint32_t b = 0;
    if (b0 & 0x10) b |= PAPP_BTN_A;
    if (b0 & 0x20) b |= PAPP_BTN_B;
    if (b0 & 0x40) b |= PAPP_BTN_X;
    if (b0 & 0x80) b |= PAPP_BTN_Y;
    /* 0x04 is Menu (START) and 0x08 is View (SELECT). The guide button is not in this report at
     * all: it arrives as a separate VKEY packet, which is why mapping 0x04 to HOME made START open
     * the launcher overlay and never reach the game. */
    if (b0 & 0x04) b |= PAPP_BTN_START;
    if (b0 & 0x08) b |= PAPP_BTN_SELECT;
    if (b1 & 0x01) b |= PAPP_BTN_UP;
    if (b1 & 0x02) b |= PAPP_BTN_DOWN;
    if (b1 & 0x04) b |= PAPP_BTN_LEFT;
    if (b1 & 0x08) b |= PAPP_BTN_RIGHT;
    if (b1 & 0x10) b |= PAPP_BTN_L1;
    if (b1 & 0x20) b |= PAPP_BTN_R1;
    if (b1 & 0x40) b |= PAPP_BTN_L3;
    if (b1 & 0x80) b |= PAPP_BTN_R3;

    /* Triggers also count as buttons past half travel, as on the 360 path (> 0x80 of 255). */
    const uint16_t lt = le16(d + 6), rt = le16(d + 8);
    if (lt > GIP_TRIGGER_MAX / 2) b |= PAPP_BTN_L2;
    if (rt > GIP_TRIGGER_MAX / 2) b |= PAPP_BTN_R2;

    out->buttons = b;
    out->lt = trigger(lt);
    out->rt = trigger(rt);
    out->lx = deadzone((int16_t)le16(d + 10), dz);
    out->ly = deadzone(flip_y((int16_t)le16(d + 12)), dz);
    out->rx = deadzone((int16_t)le16(d + 14), dz);
    out->ry = deadzone(flip_y((int16_t)le16(d + 16)), dz);
    return true;
}

bool lx_gip_parse_vkey(const uint8_t *d, size_t n, bool *home)
{
    if (!d || !home || n < 5 || d[0] != LX_GIP_CMD_VKEY) return false;
    /* The guide key arrives as a virtual-key code in the first payload byte; the pad sets
     * the low two bits while it is held. */
    *home = (d[4] & 0x03) != 0;
    return true;
}

/* Pads that answer the power-on packet but still need the Series init packet before they
 * stream input. Identified empirically on hardware; a pad that is not listed here simply
 * gets the power-on packet on its own. */
static const uint16_t SERIES_PIDS[] = { 0x0B00, 0x0B12, 0x02EA };

bool lx_gip_series_init(uint16_t pid)
{
    for (size_t i = 0; i < sizeof(SERIES_PIDS) / sizeof(SERIES_PIDS[0]); i++)
        if (SERIES_PIDS[i] == pid) return true;
    return false;
}

size_t lx_gip_build_ack(const lx_gip_hdr_t *h, uint8_t *out, size_t cap)
{
    if (!h || !out || cap < LX_GIP_ACK_LEN || !(h->flags & LX_GIP_FLAG_ACK)) return 0;
    /* Echoes the command it acknowledges; the trailing zeros are the empty payload the
     * pads we have tested expect. Changing these bytes needs a capture from a pad. */
    const uint8_t ack[LX_GIP_ACK_LEN] = {
        LX_GIP_CMD_ACK, 0x20, h->seq, 0x09, 0x00, h->cmd, h->flags, h->len, 0, 0, 0, 0, 0
    };
    memcpy(out, ack, sizeof ack);
    return sizeof ack;
}
