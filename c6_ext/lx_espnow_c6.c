/*
 * The launcher's ESP-NOW extension in the C6's esp_hosted firmware (tools/build_c6_fw.py copies this
 * file and lx_espnow_proto.h into the slave project and calls lx_espnow_c6_init from app_main).
 * The P4 drives Wi-Fi as usual; this adds ESP-NOW on top: commands come as peer data messages
 * (LXEN_MSG_TO_C6, handled on esp_hosted's RPC task), received packets and send reports go back as
 * LXEN_MSG_TO_HOST from a task of their own (ESP-NOW's callbacks run on the Wi-Fi task and must not wait).
 */
#include <stdlib.h>
#include <string.h>

#include "esp_hosted_peer_data.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lx_espnow_proto.h"

static const char *TAG = "lx_espnow";

#define FWD_DEPTH    32          /* packets / reports on their way to the P4 */
#define FWD_GAP_US   4000        /* at least this between messages to the P4 */
#define SENT_DEPTH   32          /* sends waiting for ESP-NOW's report */

static QueueHandle_t s_fwd;      /* uint8_t *: [len u16][message] (malloc'd) */
static QueueHandle_t s_ids;      /* uint16_t: ids of sends in flight, in order */
static bool s_on;
static uint32_t s_fwd_lost;

static void forward(const uint8_t *head, size_t hn, const uint8_t *data, size_t dn)
{
    uint8_t *m = malloc(2 + hn + dn);
    if (!m) {
        s_fwd_lost++;
        return;
    }
    size_t n = hn + dn;
    m[0] = (uint8_t)n;
    m[1] = (uint8_t)(n >> 8);
    memcpy(m + 2, head, hn);
    if (dn) memcpy(m + 2 + hn, data, dn);
    if (xQueueSend(s_fwd, &m, 0) != pdTRUE) {
        free(m);
        s_fwd_lost++;
    }
}

/* Messages to the P4: at most one per FWD_GAP_US. A message after a quiet spell goes at once; under load
 * what comes in meanwhile is packed into one LXEN_EV_BATCH (esp_hosted's SDIO receive on the P4 falls
 * behind at a few hundred messages a second, and its error log then starves the P4's app). */
static void send_one_or_batch(uint8_t **ms, int count)
{
    static uint8_t batch[LXEN_BATCH_MAX];
    if (count == 1) {
        esp_hosted_send_custom_data(LXEN_MSG_TO_HOST, ms[0] + 2, ms[0][0] | ms[0][1] << 8);
    } else {
        size_t len = 2;
        batch[0] = LXEN_EV_BATCH;
        batch[1] = (uint8_t)count;
        for (int i = 0; i < count; i++) {
            size_t n = 2 + (ms[i][0] | ms[i][1] << 8);
            memcpy(batch + len, ms[i], n);
            len += n;
        }
        esp_hosted_send_custom_data(LXEN_MSG_TO_HOST, batch, len);
    }
    for (int i = 0; i < count; i++) free(ms[i]);
}

static void fwd_task(void *arg)
{
    (void)arg;
    uint8_t *ms[FWD_DEPTH], *carry = NULL;
    int64_t last = 0;
    for (;;) {
        uint8_t *m = carry;
        carry = NULL;
        if (!m) xQueueReceive(s_fwd, &m, portMAX_DELAY);
        int count = 0;
        size_t len = 2;
        int64_t due = last + FWD_GAP_US;
        for (;;) {
            size_t n = 2 + (m[0] | m[1] << 8);
            if (count && (len + n > LXEN_BATCH_MAX || count == FWD_DEPTH)) {
                carry = m;                      /* first of the next one */
                break;
            }
            ms[count++] = m;
            len += n;
            int64_t left = due - esp_timer_get_time();
            TickType_t t = left > 0 ? (TickType_t)((left + 999) / 1000) : 0;
            if (xQueueReceive(s_fwd, &m, t) != pdTRUE) break;
        }
        send_one_or_batch(ms, count);
        last = esp_timer_get_time();
    }
}

static void sent_report(uint16_t id, const uint8_t *mac, uint8_t status)
{
    uint8_t h[10] = { LXEN_EV_SENT, (uint8_t)id, (uint8_t)(id >> 8) };
    if (mac) memcpy(h + 3, mac, 6);
    h[9] = status;
    forward(h, sizeof(h), NULL, 0);
}

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || len <= 0) return;
    uint8_t h[15] = { LXEN_EV_RECV };
    memcpy(h + 1, info->src_addr, 6);
    if (info->des_addr) memcpy(h + 7, info->des_addr, 6);
    else memset(h + 7, 0xFF, 6);
    h[13] = info->rx_ctrl ? (uint8_t)info->rx_ctrl->rssi : 0;
    h[14] = info->rx_ctrl ? (uint8_t)info->rx_ctrl->channel : 0;
    forward(h, sizeof(h), data, (size_t)len);
}

static void on_sent(const esp_now_send_info_t *tx, esp_now_send_status_t status)
{
    uint16_t id = 0;
    xQueueReceive(s_ids, &id, 0);
    sent_report(id, tx ? tx->des_addr : NULL, status == ESP_NOW_SEND_SUCCESS ? LXEN_SENT_OK : LXEN_SENT_NO_ACK);
}

static uint8_t channel_now(void)
{
    uint8_t ch = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&ch, &second) != ESP_OK) ch = 0;
    return ch;
}

static esp_err_t set_rate(const uint8_t *mac, uint8_t rate)
{
    static const struct { uint8_t mode, rate; } map[LXEN_RATE_COUNT] = {
        { WIFI_PHY_MODE_11B, WIFI_PHY_RATE_1M_L }, { WIFI_PHY_MODE_11B, WIFI_PHY_RATE_2M_L },
        { WIFI_PHY_MODE_11G, WIFI_PHY_RATE_6M },   { WIFI_PHY_MODE_11G, WIFI_PHY_RATE_12M },
        { WIFI_PHY_MODE_11G, WIFI_PHY_RATE_24M },  { WIFI_PHY_MODE_11G, WIFI_PHY_RATE_54M },
    };
    if (rate >= LXEN_RATE_COUNT) return ESP_ERR_INVALID_ARG;
    esp_now_rate_config_t c = { .phymode = (wifi_phy_mode_t)map[rate].mode, .rate = (wifi_phy_rate_t)map[rate].rate };
    return esp_now_set_peer_rate_config(mac, &c);
}

static esp_err_t add_peer(const uint8_t *mac, uint8_t channel, bool encrypt, const uint8_t *lmk)
{
    esp_now_peer_info_t p = { .channel = channel, .ifidx = WIFI_IF_STA, .encrypt = encrypt };
    memcpy(p.peer_addr, mac, 6);
    if (encrypt && lmk) memcpy(p.lmk, lmk, ESP_NOW_KEY_LEN);
    esp_err_t e = esp_now_add_peer(&p);
    if (e == ESP_ERR_ESPNOW_EXIST) e = esp_now_mod_peer(&p);
    return e;
}

static void stop(void)
{
    if (!s_on) return;
    esp_now_unregister_recv_cb();
    esp_now_unregister_send_cb();
    esp_now_deinit();
    xQueueReset(s_ids);
    s_on = false;
    esp_log_level_set("slave_rpc", ESP_LOG_INFO);
}

static void reply(uint8_t seq, uint8_t cmd, esp_err_t err, const uint8_t *data, size_t n)
{
    uint8_t m[7 + 16];
    m[0] = LXEN_EV_REPLY;
    m[1] = seq;
    m[2] = cmd;
    uint32_t e = (uint32_t)err;
    memcpy(m + 3, &e, 4);
    if (n > sizeof(m) - 7) n = sizeof(m) - 7;
    if (n) memcpy(m + 7, data, n);
    esp_hosted_send_custom_data(LXEN_MSG_TO_HOST, m, 7 + n);
}

static void on_cmd(uint32_t msg_id, const uint8_t *d, size_t n, void *ctx)
{
    (void)msg_id;
    (void)ctx;
    if (n < 2) return;
    uint8_t cmd = d[0], seq = d[1];
    const uint8_t *a = d + 2;
    size_t an = n - 2;
    esp_err_t e = ESP_OK;
    uint8_t out[16];
    size_t on = 0;
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    switch (cmd) {
    case LXEN_CMD_HELLO: {
        uint32_t ver = 1;
        if (s_on) esp_now_get_version(&ver);
        out[0] = LXEN_EXT_VERSION;
        out[1] = (uint8_t)ver;
        uint16_t max = LXEN_MAX_DATA;
        out[2] = (uint8_t)max;
        out[3] = (uint8_t)(max >> 8);
        if (esp_wifi_get_mac(WIFI_IF_STA, out + 4) != ESP_OK) esp_read_mac(out + 4, ESP_MAC_WIFI_STA);
        out[10] = channel_now();
        out[11] = s_on;
        on = 12;
        break;
    }
    case LXEN_CMD_START:
        if (an >= 1 && a[0]) {
            e = esp_wifi_set_channel(a[0], WIFI_SECOND_CHAN_NONE);
            if (e != ESP_OK) ESP_LOGW(TAG, "channel %u: %s", a[0], esp_err_to_name(e));
            e = ESP_OK;                         /* joined to a network: its channel stays */
        }
        if (!s_on) {
            /* esp_hosted logs every RPC at info level on the C6's 115200 baud console: ~9 ms a packet. Only
             * while ESP-NOW is on: Wi-Fi alone keeps the stock firmware's timing */
            esp_log_level_set("slave_rpc", ESP_LOG_WARN);
            e = esp_now_init();
            if (e == ESP_OK) {
                esp_now_register_recv_cb(on_recv);
                esp_now_register_send_cb(on_sent);
                s_on = true;
                e = add_peer(bcast, 0, false, NULL);
            }
        }
        out[0] = channel_now();
        on = 1;
        ESP_LOGI(TAG, "start: %s, channel %u", esp_err_to_name(e), out[0]);
        break;
    case LXEN_CMD_STOP:
        stop();
        break;
    case LXEN_CMD_PEER_ADD:
        e = an < 24 ? ESP_ERR_INVALID_ARG : !s_on ? ESP_ERR_ESPNOW_NOT_INIT : add_peer(a, a[6], a[7] != 0, a + 8);
        if (e == ESP_OK && an >= 25 && a[24]) e = set_rate(a, a[24]);
        break;
    case LXEN_CMD_RATE:
        e = an < 7 ? ESP_ERR_INVALID_ARG : !s_on ? ESP_ERR_ESPNOW_NOT_INIT : set_rate(a, a[6]);
        break;
    case LXEN_CMD_PEER_DEL:
        e = an < 6 ? ESP_ERR_INVALID_ARG : !s_on ? ESP_ERR_ESPNOW_NOT_INIT : esp_now_del_peer(a);
        break;
    case LXEN_CMD_SEND: {
        if (an < 8) return;
        uint16_t id = a[0] | a[1] << 8;
        const uint8_t *mac = a + 2;
        if (!s_on) {
            sent_report(id, mac, LXEN_SENT_FAILED);
            return;
        }
        /* the id goes in first: ESP-NOW may report before esp_now_send returns */
        if (xQueueSend(s_ids, &id, 0) != pdTRUE) {
            sent_report(id, mac, LXEN_SENT_FAILED);
            return;
        }
        e = esp_now_send(mac, a + 8, an - 8);
        if (e != ESP_OK) {
            /* no report will come: take the id back out (it is the newest one) */
            uint16_t ids[SENT_DEPTH], k = 0, x;
            while (xQueueReceive(s_ids, &x, 0) == pdTRUE) ids[k++] = x;
            for (int i = 0; i + 1 < k; i++) xQueueSend(s_ids, &ids[i], 0);
            sent_report(id, mac, LXEN_SENT_FAILED);
        }
        return;
    }
    case LXEN_CMD_CHANNEL:
        e = an < 1 ? ESP_ERR_INVALID_ARG : esp_wifi_set_channel(a[0], WIFI_SECOND_CHAN_NONE);
        out[0] = channel_now();
        on = 1;
        break;
    case LXEN_CMD_PMK:
        e = an < 16 ? ESP_ERR_INVALID_ARG : !s_on ? ESP_ERR_ESPNOW_NOT_INIT : esp_now_set_pmk(a);
        break;
    default:
        e = ESP_ERR_NOT_SUPPORTED;
        break;
    }
    reply(seq, cmd, e, out, on);
}

void lx_espnow_c6_init(void)
{
    s_fwd = xQueueCreate(FWD_DEPTH, sizeof(uint8_t *));
    s_ids = xQueueCreate(SENT_DEPTH, sizeof(uint16_t));
    if (!s_fwd || !s_ids) return;
    xTaskCreate(fwd_task, "lx_espnow", 3072, NULL, 5, NULL);
    esp_hosted_register_custom_callback(LXEN_MSG_TO_C6, on_cmd, NULL);
    ESP_LOGI(TAG, "ESP-NOW extension %d ready", LXEN_EXT_VERSION);
}
