/*
 * ESP-NOW through the C6 (lx_espnow.h): commands and packets as esp_hosted peer data messages to the
 * launcher's extension in the C6 firmware, replies and received packets back the same way.
 */
#include "esp_attr.h"
#include "lx_espnow.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#if LX_HOSTED_MAJOR >= 2 && (CONFIG_ESP_HOSTED_ENABLE_PEER_DATA_TRANSFER || CONFIG_ESP_HOSTED_HOST_FEAT_PEER_DATA)
#include "esp_hosted.h"
#define HAVE_PEER_DATA 1
#endif

static const char *TAG = "lx_espnow";

static int s_ext;                               /* the C6's LXEN_EXT_VERSION, 0 = none */
static volatile lx_espnow_event_cb_t s_cb;

void lx_espnow_set_event_cb(lx_espnow_event_cb_t cb) { s_cb = cb; }
int lx_espnow_ext_version(void) { return s_ext; }

#ifdef HAVE_PEER_DATA

static SemaphoreHandle_t s_cmd_lock, s_send_lock, s_reply;
static bool s_registered;
static uint8_t s_seq, s_want_seq, s_want_cmd;
static uint8_t s_rbuf[32];
static size_t s_rlen;
static esp_err_t s_rerr;
static EXT_RAM_BSS_ATTR uint8_t s_pkt[2 + 8 + LXEN_MAX_DATA];    /* one SEND being built (s_send_lock) */

static void on_msg(uint32_t msg_id, const uint8_t *d, size_t n, void *ctx)
{
    (void)msg_id;
    (void)ctx;
    if (!n) return;
    if (d[0] == LXEN_EV_REPLY) {
        if (n < 7 || d[1] != s_want_seq || d[2] != s_want_cmd) return;   /* a late reply to a given-up command */
        int32_t e;
        memcpy(&e, d + 3, 4);
        s_rerr = (esp_err_t)e;
        s_rlen = n - 7 < sizeof(s_rbuf) ? n - 7 : sizeof(s_rbuf);
        memcpy(s_rbuf, d + 7, s_rlen);
        xSemaphoreGive(s_reply);
        return;
    }
    lx_espnow_event_cb_t cb = s_cb;
    if (!cb) return;
    if (d[0] == LXEN_EV_BATCH && n >= 2) {      /* [n][len][message] x n */
        size_t p = 2;
        for (int i = 0; i < d[1] && p + 2 <= n; i++) {
            size_t l = d[p] | d[p + 1] << 8;
            if (p + 2 + l > n) break;
            if (l) cb(d + p + 2, l);
            p += 2 + l;
        }
        return;
    }
    cb(d, n);
}

static bool setup(void)
{
    if (s_registered) return true;
    if (!s_cmd_lock) s_cmd_lock = xSemaphoreCreateMutex();
    if (!s_send_lock) s_send_lock = xSemaphoreCreateMutex();
    if (!s_reply) s_reply = xSemaphoreCreateBinary();
    if (!s_cmd_lock || !s_send_lock || !s_reply) return false;
    esp_err_t e = esp_hosted_register_custom_callback(LXEN_MSG_TO_HOST, on_msg, NULL);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "register: %s", esp_err_to_name(e));
        return false;
    }
    s_registered = true;
    return true;
}

esp_err_t lx_espnow_cmd(uint8_t cmd, const void *args, size_t n, uint8_t *reply, size_t *rlen, uint32_t timeout_ms)
{
    if (!setup()) return ESP_ERR_NO_MEM;
    if (n > 30) return ESP_ERR_INVALID_SIZE;
    uint8_t m[32];
    xSemaphoreTake(s_cmd_lock, portMAX_DELAY);
    uint8_t seq = ++s_seq;
    m[0] = cmd;
    m[1] = seq;
    if (n) memcpy(m + 2, args, n);
    s_want_seq = seq;
    s_want_cmd = cmd;
    /* esp_hosted logs a line per RPC, here per packet: quieter while ESP-NOW is on, as it was otherwise */
    if (cmd == LXEN_CMD_START) esp_log_level_set("rpc_core", ESP_LOG_WARN);
    xSemaphoreTake(s_reply, 0);                 /* a stale one */
    esp_err_t e = esp_hosted_send_custom_data(LXEN_MSG_TO_C6, m, 2 + n);
    if (e == ESP_OK) {
        if (xSemaphoreTake(s_reply, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
            e = s_rerr;
            if (reply && rlen) {
                *rlen = *rlen < s_rlen ? *rlen : s_rlen;
                memcpy(reply, s_rbuf, *rlen);
            }
        } else {
            e = ESP_ERR_TIMEOUT;
        }
    } else if (e == ESP_ERR_NOT_FOUND || e == ESP_FAIL) {
        e = ESP_ERR_NOT_SUPPORTED;              /* stock firmware: nobody handles our messages */
    }
    s_want_seq = 0;
    if (cmd == LXEN_CMD_STOP) esp_log_level_set("rpc_core", ESP_LOG_INFO);
    xSemaphoreGive(s_cmd_lock);
    return e;
}

esp_err_t lx_espnow_probe(uint8_t hello[12])
{
    uint8_t r[12] = { 0 };
    size_t rl = sizeof(r);
    esp_err_t e = lx_espnow_cmd(LXEN_CMD_HELLO, NULL, 0, r, &rl, 500);
    if (e == ESP_OK && rl >= 12 && r[0] > 0) {
        s_ext = r[0];
        if (hello) memcpy(hello, r, 12);
        return ESP_OK;
    }
    s_ext = 0;
    return e == ESP_OK ? ESP_ERR_NOT_SUPPORTED : e;
}

esp_err_t lx_espnow_send(uint16_t id, const uint8_t mac[6], const void *data, size_t len)
{
    if (!setup()) return ESP_ERR_NO_MEM;
    if (!mac || !data || !len || len > LXEN_MAX_DATA) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_send_lock, portMAX_DELAY);
    s_pkt[0] = LXEN_CMD_SEND;
    s_pkt[1] = 0;
    s_pkt[2] = (uint8_t)id;
    s_pkt[3] = (uint8_t)(id >> 8);
    memcpy(s_pkt + 4, mac, 6);
    memcpy(s_pkt + 10, data, len);
    esp_err_t e = esp_hosted_send_custom_data(LXEN_MSG_TO_C6, s_pkt, 10 + len);
    xSemaphoreGive(s_send_lock);
    return e;
}

#else  /* esp_hosted 1.x (Waveshare 3.5"): no peer data messages */

esp_err_t lx_espnow_probe(uint8_t hello[12]) { (void)hello; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lx_espnow_cmd(uint8_t cmd, const void *args, size_t n, uint8_t *reply, size_t *rlen, uint32_t timeout_ms)
{
    (void)cmd; (void)args; (void)n; (void)reply; (void)rlen; (void)timeout_ms;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lx_espnow_send(uint16_t id, const uint8_t mac[6], const void *data, size_t len)
{
    (void)id; (void)mac; (void)data; (void)len;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
