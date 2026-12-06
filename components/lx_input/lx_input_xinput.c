/*
 * Xbox pads for the input manager, in both protocols they speak:
 *
 *   - XInput (Xbox 360): vendor interface class 0xFF/0x5D/0x01, which the HID driver never
 *     sees, so this is a second USB host client. Report:
 *     [0]=0x00 [1]=0x14 [2..3]=buttons [4]=LT [5]=RT [6..13]=LX LY RX RY (int16, Y up)
 *   - GIP (Xbox One / Series): class 0xFF/0x47/0xD0. The pad says hello and then stays
 *     silent until the host answers with the power-on packet on the interrupt OUT
 *     endpoint. Packet format in lx_gip.h, parsing in lx_gip.c.
 *
 * Only the gamepad interface is claimed; any HID interface of the same device is left
 * to the HID driver.
 */
#include "lx_input.h"
#include "lx_gip.h"
#include <inttypes.h>
#include "sdkconfig.h"

#include "esp_timer.h"
#include "lx_input_priv.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "usb/usb_host.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "lx_xinput";

#define MAX_PADS 4

/* Measured right-stick drift on the test pad is about 1400 at rest; the default leaves
 * margin for a worn stick without eating small deliberate movements. */
#ifdef CONFIG_LX_INPUT_GIP_DEADZONE
#define GIP_DEADZONE CONFIG_LX_INPUT_GIP_DEADZONE
#else
#define GIP_DEADZONE 3000
#endif

#ifdef CONFIG_LX_INPUT_GIP_VERBOSE
#define GIP_LOGV(...) ESP_LOGD(TAG, __VA_ARGS__)
#else
#define GIP_LOGV(...) ((void)0)
#endif

/* Where a pad is in the hello -> power-on -> input exchange. */
typedef enum {
    GIP_OFF = 0,        /* not a GIP pad */
    GIP_INIT_SENT,      /* power-on sent, waiting for the first INPUT packet */
    GIP_READY,          /* streaming input */
    GIP_SILENT,         /* gave up after a few attempts; retried slowly */
} gip_state_t;

typedef struct {
    usb_device_handle_t dev;
    uint8_t addr, iface;
    usb_transfer_t *in;
    uint16_t pid;
    bool gip;                       /* Xbox One / Series (class FF/47/D0) rather than 360 */
    gip_state_t state;              /* GIP handshake state */
    int64_t init_at;                /* GIP: when the power-on packet last went out */
    int64_t last_tick;              /* GIP: last packet from the pad, for the keepalive */
    uint8_t init_tries;             /* GIP: power-on attempts on this connection */
    uint32_t seen[8];               /* GIP: commands already logged, so each is reported once */
    uint32_t last_logged_b;         /* GIP: last button mask written to the log */
    uint32_t last_b;                /* GIP: last buttons/axes, so a guide-only packet keeps the rest */
    int16_t last_lx, last_ly, last_rx, last_ry;
    uint16_t last_lt, last_rt;
    int player;
    bool gone;
    bool failed;                    /* IN transfer failed: endpoint halted, client_task restarts it */
    uint8_t out_ep;                 /* interrupt OUT: LEDs, rumble */
} xpad_t;

static usb_host_client_handle_t s_client;
static xpad_t s_pads[MAX_PADS];

static uint8_t s_new[8];
static volatile int s_nnew;

static void on_report(xpad_t *p, const uint8_t *r, int len)
{
    if (len < 14 || r[0] != 0x00) return;          /* 0x01 LED / 0x03 rumble status, ... */
    static const struct { uint8_t byte, bit; uint32_t btn; } k[] = {
        { 2, 0x01, PAPP_BTN_UP },   { 2, 0x02, PAPP_BTN_DOWN }, { 2, 0x04, PAPP_BTN_LEFT },
        { 2, 0x08, PAPP_BTN_RIGHT }, { 2, 0x10, PAPP_BTN_START }, { 2, 0x20, PAPP_BTN_SELECT },
        { 2, 0x40, PAPP_BTN_L3 },   { 2, 0x80, PAPP_BTN_R3 },   { 3, 0x01, PAPP_BTN_L1 },
        { 3, 0x02, PAPP_BTN_R1 },   { 3, 0x04, PAPP_BTN_HOME }, { 3, 0x10, PAPP_BTN_A },
        { 3, 0x20, PAPP_BTN_B },    { 3, 0x40, PAPP_BTN_X },    { 3, 0x80, PAPP_BTN_Y },
    };
    uint32_t b = 0;
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (r[k[i].byte] & k[i].bit) b |= k[i].btn;
    if (r[4] > 0x80) b |= PAPP_BTN_L2;              /* triggers also count as buttons */
    if (r[5] > 0x80) b |= PAPP_BTN_R2;
    int16_t lx = (int16_t)(r[6] | r[7] << 8), ly = (int16_t)(r[8] | r[9] << 8);
    int16_t rx = (int16_t)(r[10] | r[11] << 8), ry = (int16_t)(r[12] | r[13] << 8);
    /* Y is up-positive here, down-positive for apps; -32768 has no opposite */
    ly = ly == -32768 ? 32767 : -ly;
    ry = ry == -32768 ? 32767 : -ry;
    lx_input_pad_update(p->player, b, lx, ly, rx, ry, (uint16_t)(r[4] * 257), (uint16_t)(r[5] * 257));
}

static void on_gip_report(xpad_t *p, const uint8_t *d, int n);

static void in_done(usb_transfer_t *t)
{
    xpad_t *p = t->context;
    if (t->status != USB_TRANSFER_STATUS_COMPLETED)
        ESP_LOGW(TAG, "GIP IN ep %02X status %d, %d bytes", t->bEndpointAddress, t->status, t->actual_num_bytes);
    if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
        if (p->gip) on_gip_report(p, t->data_buffer, t->actual_num_bytes);
        else        on_report(p, t->data_buffer, t->actual_num_bytes);
    }
    if (p->gone || t->status == USB_TRANSFER_STATUS_NO_DEVICE || t->status == USB_TRANSFER_STATUS_CANCELED) return;
    if (t->status != USB_TRANSFER_STATUS_COMPLETED) {
        p->failed = true;           /* the endpoint is halted: a submit would fail */
        return;
    }
    if (usb_host_transfer_submit(t) != ESP_OK) ESP_LOGW(TAG, "resubmit failed");
}

static void ctrl_done(usb_transfer_t *t)
{
    ESP_LOGD(TAG, "start request: status %d, %d bytes", t->status, t->actual_num_bytes);
    usb_host_transfer_free(t);
}

/* Some third-party 360 pads (8BitDo among them) stay silent until this vendor
 * request, as Linux's xpad sends it: IN, vendor, interface, 0x01, 0x0100, 20 bytes */
static void start_request(usb_device_handle_t dev, uint8_t iface)
{
    usb_transfer_t *t;
    if (usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 20, 0, &t) != ESP_OK) return;
    usb_setup_packet_t *s = (usb_setup_packet_t *)t->data_buffer;
    s->bmRequestType = 0xC1;
    s->bRequest = 0x01;
    s->wValue = 0x0100;
    s->wIndex = iface;
    s->wLength = 20;
    t->num_bytes = sizeof(usb_setup_packet_t) + 20;
    t->device_handle = dev;
    t->bEndpointAddress = 0;
    t->callback = ctrl_done;
    t->context = NULL;
    if (usb_host_transfer_submit_control(s_client, t) != ESP_OK) usb_host_transfer_free(t);
}

static void out_done(usb_transfer_t *t)
{
    ESP_LOGD(TAG, "LED command: status %d", t->status);
    usb_host_transfer_free(t);
}

/* Player LED (1-4 lit): 360 pads, and clones that wait for it before reporting */
static void set_led(usb_device_handle_t dev, uint8_t ep, int player)
{
    usb_transfer_t *t;
    if (usb_host_transfer_alloc(32, 0, &t) != ESP_OK) return;
    t->data_buffer[0] = 0x01;
    t->data_buffer[1] = 0x03;
    t->data_buffer[2] = 0x06 + (player & 3);
    t->num_bytes = 3;
    t->device_handle = dev;
    t->bEndpointAddress = ep;
    t->callback = out_done;
    t->context = NULL;
    if (usb_host_transfer_submit(t) != ESP_OK) usb_host_transfer_free(t);
}

/* Rumble: [00][08][00][heavy][light][00][00][00] (the player LED was set at attach) */
static void xpad_out(void *ctx, const lx_pad_out_state_t *s)
{
    xpad_t *p = ctx;
    usb_transfer_t *t;
    if (!p->dev || !p->out_ep || usb_host_transfer_alloc(32, 0, &t) != ESP_OK) return;
    const uint8_t cmd[8] = { 0x00, 0x08, 0x00, (uint8_t)(s->strong >> 8), (uint8_t)(s->weak >> 8), 0, 0, 0 };
    memcpy(t->data_buffer, cmd, sizeof(cmd));
    t->num_bytes = sizeof(cmd);
    t->device_handle = p->dev;
    t->bEndpointAddress = p->out_ep;
    t->callback = out_done;
    t->context = NULL;
    if (usb_host_transfer_submit(t) != ESP_OK) usb_host_transfer_free(t);
}

static void gip_out_done(usb_transfer_t *t)
{
    if (t->status != USB_TRANSFER_STATUS_COMPLETED)
        ESP_LOGW(TAG, "GIP OUT ep %02X status %d, %d/%d bytes", t->bEndpointAddress, t->status,
                 t->actual_num_bytes, t->num_bytes);
    usb_host_transfer_free(t);
}

/* GIP sends on the interrupt OUT endpoint: init, and an ACK for anything carrying flag 0x10.
 * One small transfer per packet is fine — the pad only demands this during the handshake. */
static void gip_send(xpad_t *p, const uint8_t *data, int len)
{
    usb_transfer_t *t;
    if (!p->out_ep || usb_host_transfer_alloc(len < 8 ? 8 : len, 0, &t) != ESP_OK) return;
    memcpy(t->data_buffer, data, len);
    t->num_bytes = len;
    t->device_handle = p->dev;
    t->bEndpointAddress = p->out_ep;
    t->callback = gip_out_done;
    t->context = NULL;
    esp_err_t e = usb_host_transfer_submit(t);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "GIP OUT ep %02X submit failed: %s", p->out_ep, esp_err_to_name(e));
        usb_host_transfer_free(t);
    } else {
        GIP_LOGV("OUT ep %02X sent %d bytes", p->out_ep, len);
    }
}

/* Power-on, plus the Series variant where the pad needs it. Marks the handshake pending:
 * the pad answers with an INPUT packet once it has taken this. */
static void gip_handshake(xpad_t *p)
{
    static const uint8_t power_on[] = { 0x05, 0x20, 0x00, 0x01, 0x00 };
    static const uint8_t series[]   = { 0x05, 0x20, 0x00, 0x0f, 0x06 };
    gip_send(p, power_on, sizeof power_on);
    if (lx_gip_series_init(p->pid)) gip_send(p, series, sizeof series);
    p->state = GIP_INIT_SENT;
    p->init_at = esp_timer_get_time();
    if (p->init_tries < UINT8_MAX) p->init_tries++;
    ESP_LOGI(TAG, "player %d: power-on sent (attempt %u)", p->player + 1, p->init_tries);
}

/* Keeps a ready pad awake without disturbing the handshake state. */
static void gip_keepalive(xpad_t *p)
{
    static const uint8_t power_on[] = { 0x05, 0x20, 0x00, 0x01, 0x00 };
    gip_send(p, power_on, sizeof power_on);
    GIP_LOGV("player %d: keepalive", p->player + 1);
}

static bool gip_seen(xpad_t *p, uint8_t cmd)
{
    return (p->seen[cmd >> 5] >> (cmd & 31)) & 1u;
}

static void gip_mark_seen(xpad_t *p, uint8_t cmd)
{
    p->seen[cmd >> 5] |= 1u << (cmd & 31);
}

/* An unrecognised command is reported once, with its first bytes: that is how the next
 * one gets identified, rather than guessing at payloads the pads have not shown us. */
static void gip_log_unknown(xpad_t *p, const uint8_t *d, int n)
{
    if (gip_seen(p, d[0])) return;
    gip_mark_seen(p, d[0]);
    char hex[3 * 16 + 1];
    int len = n < 16 ? n : 16;
    for (int i = 0; i < len; i++) snprintf(hex + i * 3, 4, "%02X ", d[i]);
    hex[len * 3] = 0;
    ESP_LOGW(TAG, "player %d: unhandled GIP command 0x%02X (%d bytes): %s", p->player + 1, d[0], n, hex);
}

static void on_gip_report(xpad_t *p, const uint8_t *d, int n)
{
    lx_gip_hdr_t h;
    if (!lx_gip_header(d, (size_t)n, &h)) return;

    GIP_LOGV("player %d: cmd %02X flags %02X seq %u len %u (%d bytes)", p->player + 1, h.cmd, h.flags,
             h.seq, h.len, n);

    if (h.flags & LX_GIP_FLAG_ACK) {
        uint8_t ack[LX_GIP_ACK_LEN];
        size_t len = lx_gip_build_ack(&h, ack, sizeof ack);
        if (len) gip_send(p, ack, (int)len);
    }

    if (h.cmd == LX_GIP_CMD_HELLO) {
        gip_handshake(p);               /* the pad restarted, or has only now finished enumerating */
        return;
    }

    if (h.cmd == LX_GIP_CMD_DEVICE) {   /* device announcement, sent once per connect */
        GIP_LOGV("player %d: device packet (%d bytes)", p->player + 1, n);
        return;
    }

    if (h.cmd == LX_GIP_CMD_VKEY) {     /* the guide button arrives on its own */
        bool home = false;
        if (!lx_gip_parse_vkey(d, (size_t)n, &home)) return;
        p->last_tick = esp_timer_get_time();        /* the guide key counts as life */
        if (home) p->last_b |= PAPP_BTN_HOME;
        else      p->last_b &= ~PAPP_BTN_HOME;
        lx_input_pad_update(p->player, p->last_b, p->last_lx, p->last_ly, p->last_rx, p->last_ry,
                            p->last_lt, p->last_rt);
        return;
    }

    if (h.cmd == LX_GIP_CMD_INPUT) {
        lx_gip_input_t in;
        if (!lx_gip_parse_input(d, (size_t)n, GIP_DEADZONE, &in)) {
            if (!gip_seen(p, 0xFF)) {
                gip_mark_seen(p, 0xFF);
                ESP_LOGW(TAG, "player %d: INPUT packet of %d bytes is shorter than the %d parsed",
                         p->player + 1, n, LX_GIP_INPUT_LEN);
            }
            return;
        }
        if (p->state != GIP_READY) {
            p->state = GIP_READY;
            ESP_LOGI(TAG, "player %d: GIP handshake complete after %u attempt(s)", p->player + 1,
                     p->init_tries);
        }
        p->last_tick = esp_timer_get_time();
        if (in.buttons != p->last_logged_b) {
            GIP_LOGV("player %d: buttons %08" PRIx32, p->player + 1, in.buttons);
            p->last_logged_b = in.buttons;
        }
        p->last_b = in.buttons;
        p->last_lx = in.lx; p->last_ly = in.ly; p->last_rx = in.rx; p->last_ry = in.ry;
        p->last_lt = in.lt; p->last_rt = in.rt;
        lx_input_pad_update(p->player, in.buttons, in.lx, in.ly, in.rx, in.ry, in.lt, in.rt);
        return;
    }

    gip_log_unknown(p, d, n);
}

/* Progresses a GIP pad's handshake from the client task: one retry after 500 ms, three
 * attempts, then a slow retry; and a keepalive once it is streaming. */
static void gip_tick(xpad_t *p, int64_t now)
{
    switch (p->state) {
    case GIP_INIT_SENT:
        if (now - p->init_at < 500 * 1000) break;
        if (p->init_tries < 3) {
            gip_handshake(p);
        } else {
            p->state = GIP_SILENT;
            ESP_LOGW(TAG, "player %d: no input after %u power-on packets; retrying every 10 s. "
                          "The pad enumerates but is not speaking GIP — usually because it is on its "
                          "wireless link, where USB only charges it. Turn the pad off, then plug it in.",
                     p->player + 1, p->init_tries);
        }
        break;
    case GIP_READY:
        if (now - p->last_tick >= 2 * 1000 * 1000) {
            p->last_tick = now;         /* rate-limit to one nudge every 2 s */
            gip_keepalive(p);
        }
        break;
    case GIP_SILENT:
        if (now - p->init_at >= 10 * 1000 * 1000) {
            p->init_tries = 0;
            gip_handshake(p);
        }
        break;
    default:
        break;
    }
}

static void close_pad(xpad_t *p)
{
    if (p->player >= 0) lx_input_pad_detach(p->player);
    if (p->in) {
        usb_host_endpoint_halt(p->dev, p->in->bEndpointAddress);
        usb_host_endpoint_flush(p->dev, p->in->bEndpointAddress);
        usb_host_endpoint_clear(p->dev, p->in->bEndpointAddress);
    }
    usb_host_interface_release(s_client, p->dev, p->iface);
    if (p->in) usb_host_transfer_free(p->in);
    usb_host_device_close(s_client, p->dev);
    memset(p, 0, sizeof(*p));
}

static void product(usb_device_handle_t dev, char *out, size_t len)
{
    usb_device_info_t info;
    size_t n = 0;
    if (usb_host_device_info(dev, &info) == ESP_OK && info.str_desc_product) {
        const usb_str_desc_t *s = info.str_desc_product;
        for (int i = 0; i < (s->bLength - 2) / 2 && n + 1 < len; i++)
            out[n++] = s->wData[i] < 0x80 ? (char)s->wData[i] : '?';
    }
    out[n] = 0;
    if (!n) snprintf(out, len, "Xbox pad");
}

/* Finds the XInput gamepad interface and its interrupt IN endpoint */
static bool find_xinput(const usb_config_desc_t *cfg, uint8_t *iface, uint8_t *ep, uint16_t *mps, uint8_t *out,
                        bool *is_gip)
{
    const uint8_t *d = (const uint8_t *)cfg, *end = d + cfg->wTotalLength;
    bool in_xinput = false, found = false, this_gip = false;
    uint8_t cur_iface = 0;
    for (; d + 2 <= end && d[0]; d += d[0]) {
        if (d[1] == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *i = (const usb_intf_desc_t *)d;
            ESP_LOGD(TAG, "interface %d alt %d: class %02X/%02X/%02X", i->bInterfaceNumber, i->bAlternateSetting,
                     i->bInterfaceClass, i->bInterfaceSubClass, i->bInterfaceProtocol);
            bool x360 = i->bInterfaceClass == 0xFF && i->bInterfaceSubClass == 0x5D &&
                        i->bInterfaceProtocol == 0x01;
            bool gip  = i->bInterfaceClass == 0xFF && i->bInterfaceSubClass == 0x47 &&
                        i->bInterfaceProtocol == 0xD0;
            in_xinput = (x360 || gip) && i->bAlternateSetting == 0;
            this_gip = gip;
            cur_iface = i->bInterfaceNumber;
            /* NOTE: do not latch *iface here. An Xbox One pad publishes three interfaces with the
             * same class/subclass/protocol and only the one carrying the endpoints is usable;
             * claiming the last match instead of the endpoint owner fails with
             * "Get EP handle error: ESP_ERR_NOT_FOUND". */
        } else if (in_xinput && d[1] == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *e = (const usb_ep_desc_t *)d;
            if ((e->bmAttributes & 0x03) != USB_TRANSFER_TYPE_INTR) continue;
            if (e->bEndpointAddress & 0x80) {
                if (!found) {
                    *ep = e->bEndpointAddress;
                    *mps = e->wMaxPacketSize & 0x7FF;
                    *iface = cur_iface;              /* the interface that owns these endpoints */
                    if (is_gip) *is_gip = this_gip;
                    found = true;
                }
            } else if (!*out) {
                *out = e->bEndpointAddress;
            }
        }
    }
    return found;
}

static void open_pad(uint8_t addr)
{
    xpad_t *p = NULL;
    for (int i = 0; i < MAX_PADS; i++) if (s_pads[i].dev && s_pads[i].addr == addr) return;    /* already open */
    for (int i = 0; i < MAX_PADS; i++) if (!s_pads[i].dev) { p = &s_pads[i]; break; }
    usb_device_handle_t dev;
    esp_err_t e = p ? usb_host_device_open(s_client, addr, &dev) : ESP_ERR_NO_MEM;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "device %d: open failed: %s (slot %s)", addr, esp_err_to_name(e),
                 p ? "free" : "full");
        return;
    }
    const usb_config_desc_t *cfg;
    const usb_device_desc_t *dd;
    uint8_t iface = 0, ep = 0, out = 0;
    uint16_t mps = 0;
    bool gip = false;
    usb_device_info_t info;
    if (usb_host_get_device_descriptor(dev, &dd) == ESP_OK && usb_host_device_info(dev, &info) == ESP_OK) {
        static const char *const speed[] = { "low", "full", "high" };
        if (info.parent.dev_hdl) {
            usb_device_info_t up;
            ESP_LOGI(TAG, "USB device %d: %04X:%04X class %02X, %s speed, on port %d of hub %d", addr,
                     dd->idVendor, dd->idProduct, dd->bDeviceClass, speed[info.speed % 3], info.parent.port_num,
                     usb_host_device_info(info.parent.dev_hdl, &up) == ESP_OK ? up.dev_addr : 0);
        } else {
            ESP_LOGI(TAG, "USB device %d: %04X:%04X class %02X, %s speed, on the board's port", addr,
                     dd->idVendor, dd->idProduct, dd->bDeviceClass, speed[info.speed % 3]);
        }
    }
    if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK || usb_host_get_device_descriptor(dev, &dd) != ESP_OK ||
        !find_xinput(cfg, &iface, &ep, &mps, &out, &gip)) {
        ESP_LOGI(TAG, "device %d: no XInput/GIP interface, ignored", addr);
        usb_host_device_close(s_client, dev);           /* not ours */
        return;
    }
    *p = (xpad_t){ .dev = dev, .addr = addr, .iface = iface, .player = -1,
                   .gip = gip, .pid = dd->idProduct, .out_ep = out };
    if (usb_host_interface_claim(s_client, dev, iface, 0) != ESP_OK ||
        usb_host_transfer_alloc(mps < 32 ? 32 : mps, 0, &p->in) != ESP_OK) {
        ESP_LOGW(TAG, "%04X:%04X: cannot claim the XInput interface", dd->idVendor, dd->idProduct);
        p->in = NULL;
        close_pad(p);
        return;
    }
    p->in->device_handle = dev;
    p->in->bEndpointAddress = ep;
    p->in->callback = in_done;
    p->in->context = p;
    p->in->num_bytes = mps < 32 ? 32 : mps;
    char name[24];
    product(dev, name, sizeof(name));
    p->player = lx_input_pad_attach(name, dd->idVendor, dd->idProduct);
    if (p->gip)
        ESP_LOGI(TAG, "GIP endpoint map: iface %u, IN 0x%02X (%u byte), OUT 0x%02X", iface, ep, mps, out);
    ESP_LOGI(TAG, "%04X:%04X %s: %s pad, player %d", dd->idVendor, dd->idProduct, name,
             p->gip ? "GIP" : "XInput", p->player + 1);
    if (p->player >= 0) {
        p->out_ep = out;
        if (p->gip) {
            gip_handshake(p);             /* silent until this lands — the pad's light stays flashing */
        } else {
            start_request(dev, iface);
            if (out) set_led(dev, out, p->player);
            if (out) lx_input_pad_set_out(p->player, xpad_out, p);
        }
    }
    if (p->player < 0 || usb_host_transfer_submit(p->in) != ESP_OK) close_pad(p);
}

static void client_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        ESP_LOGI(TAG, "new device event: address %d", msg->new_dev.address);
        if (s_nnew < (int)sizeof(s_new)) s_new[s_nnew++] = msg->new_dev.address;
    } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        for (int i = 0; i < MAX_PADS; i++)
            if (s_pads[i].dev == msg->dev_gone.dev_hdl) s_pads[i].gone = true;
    }
}

#ifdef CONFIG_LX_INPUT_GIP_VERBOSE
static void dump_bus(void);     /* defined below, used by the client loop */
#endif

static void client_task(void *arg)
{
    uint8_t addrs[8];
    int n = 0;
    if (usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n) == ESP_OK)    /* plugged in before we registered */
        for (int i = 0; i < n; i++) open_pad(addrs[i]);
    for (;;) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(50));
        while (s_nnew) open_pad(s_new[--s_nnew]);   /* opening isn't allowed in the callback */
#ifdef CONFIG_LX_INPUT_GIP_VERBOSE
        /* Dump at ~1 s, ~2 s and ~3 s: late enough for slow enumeration, early enough to catch a
         * device that is attached at boot rather than hot-plugged. */
        static int dumps = 0;
        static int64_t started_at;
        if (!started_at) started_at = esp_timer_get_time();
        if (dumps < 3 && esp_timer_get_time() - started_at > (int64_t)(dumps + 1) * 1000000LL) {
            dump_bus();
            dumps++;
        }
#endif
        const int64_t now = esp_timer_get_time();
        for (int i = 0; i < MAX_PADS; i++)
            if (s_pads[i].dev && s_pads[i].gip && !s_pads[i].gone) gip_tick(&s_pads[i], now);
        for (int i = 0; i < MAX_PADS; i++)
            if (s_pads[i].dev && s_pads[i].gone) {
                ESP_LOGI(TAG, "player %d: XInput pad gone", s_pads[i].player + 1);
                close_pad(&s_pads[i]);
            } else if (s_pads[i].dev && s_pads[i].failed) {
                /* A failed transfer (e.g. the BNA workaround in lx_input_usb.c) halts
                   the endpoint: clear it and poll again */
                xpad_t *p = &s_pads[i];
                uint8_t ep = p->in->bEndpointAddress;
                p->failed = false;
                usb_host_endpoint_halt(p->dev, ep);
                usb_host_endpoint_flush(p->dev, ep);
                usb_host_endpoint_clear(p->dev, ep);
                esp_err_t e = usb_host_transfer_submit(p->in);
                ESP_LOGW(TAG, "player %d: restarted after a transfer error: %s", p->player + 1, esp_err_to_name(e));
            }
    }
}

usb_device_handle_t lx_input_usb_dev_open(uint8_t addr)
{
    usb_device_handle_t dev;
    return s_client && usb_host_device_open(s_client, addr, &dev) == ESP_OK ? dev : NULL;
}

void lx_input_usb_dev_close(usb_device_handle_t dev)
{
    if (dev && s_client) usb_host_device_close(s_client, dev);
}

#ifdef CONFIG_LX_INPUT_GIP_VERBOSE
/* The bus as the host sees it: every enumerated address, its parent and port. A device that never
 * appears here did not enumerate at all, which is a wiring/power answer rather than a driver one. */
static void dump_bus(void)
{
    uint8_t addrs[16];
    int n = 0;
    if (usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n) != ESP_OK) {
        ESP_LOGW(TAG, "bus dump: address list failed");
        return;
    }
    ESP_LOGI(TAG, "bus dump: %d device(s)", n);
    for (int i = 0; i < n; i++) {
        usb_device_handle_t dev;
        if (usb_host_device_open(s_client, addrs[i], &dev) != ESP_OK) {
            ESP_LOGI(TAG, "  addr %d: cannot open (root hub or gone)", addrs[i]);
            continue;
        }
        const usb_device_desc_t *dd;
        usb_device_info_t info;
        if (usb_host_get_device_descriptor(dev, &dd) == ESP_OK && usb_host_device_info(dev, &info) == ESP_OK) {
            static const char *const speed[] = { "low", "full", "high" };
            if (info.parent.dev_hdl) {
                usb_device_info_t up;
                ESP_LOGI(TAG, "  addr %d: %04X:%04X class %02X %s speed, port %d of hub %d", addrs[i],
                         dd->idVendor, dd->idProduct, dd->bDeviceClass, speed[info.speed % 3],
                         info.parent.port_num,
                         usb_host_device_info(info.parent.dev_hdl, &up) == ESP_OK ? up.dev_addr : 0);
            } else {
                ESP_LOGI(TAG, "  addr %d: %04X:%04X class %02X %s speed, on a root port", addrs[i],
                         dd->idVendor, dd->idProduct, dd->bDeviceClass, speed[info.speed % 3]);
            }
        }
        usb_host_device_close(s_client, dev);
    }
}
#endif

esp_err_t lx_input_xinput_start(void)
{
    const usb_host_client_config_t cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 8,
        .async = { .client_event_callback = client_cb, .callback_arg = NULL },
    };
    esp_err_t e = usb_host_client_register(&cfg, &s_client);
    if (e != ESP_OK) return e;
    return xTaskCreatePinnedToCore(client_task, "lx_xinput", 4096, NULL, 6, NULL, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
