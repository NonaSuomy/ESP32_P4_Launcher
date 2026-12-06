/*
 * ESPN interface: ESP-NOW for apps, run by the C6 (its launcher firmware, lx_espnow.h).
 *
 * Every call to the C6 runs on the task "lx_espn" (internal stack; one at a time): the app's send()
 * only queues the packet (16 slots in PSRAM). Received packets and send reports come in on esp_hosted's
 * RPC task (lx_espnow's callback) into rings the app reads with recv() / sent(), whose waits give up when
 * the app is asked to exit. The first call holds the radio for the run (NET's hold); teardown stops
 * ESP-NOW on the C6 before NET's teardown lets the radio go.
 */
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lx_espnow.h"
#include "lx_net.h"
#include "lx_services.h"

static const char *TAG = "lx_espn";

#define TX_SLOTS   16
#define RX_SLOTS   64
#define SENT_SLOTS 32
#define SLICE_MS   100
#define WINDOW     6     /* sends in flight on the C6 (ESP-NOW's own queue is short: more come back failed) */

static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

typedef struct {
    uint8_t  mac[6];
    uint16_t len;
    uint16_t id;
    uint8_t  data[PAPP_ESPN_MAX_LEN];
} tx_slot_t;

typedef struct {
    papp_espn_rx_t hdr;
    uint8_t  data[PAPP_ESPN_MAX_LEN];
} rx_slot_t;

/* A call to run on the task: fn(arg) -> result */
typedef struct {
    int (*fn)(void *arg);
    void *arg;
    int result;
} job_t;

enum { MSG_TX = 0, MSG_JOB = 1 };
typedef struct {
    uint8_t type;
    int16_t slot;                    /* MSG_TX */
    job_t  *job;                     /* MSG_JOB */
} msg_t;

static SemaphoreHandle_t s_lock;     /* the service's state (one app call at a time) */
static SemaphoreHandle_t s_job_done;
static QueueHandle_t s_msgs, s_free_tx;
static tx_slot_t *s_tx;
static bool s_task;

static rx_slot_t *s_rx;              /* ring, s_rx_lock */
static int s_rx_head, s_rx_count;
static papp_espn_sent_t s_sent[SENT_SLOTS];
static int s_sent_head, s_sent_count;
static SemaphoreHandle_t s_rx_lock, s_rx_sem, s_sent_sem;
static SemaphoreHandle_t s_window;  /* a free place in the window: given by each send report */

static volatile bool s_started;
static uint8_t s_channel;
static uint8_t s_hello[12];
static bool s_have_hello;
static uint8_t s_peers[PAPP_ESPN_MAX_PEERS][6];
static int s_npeers;
static uint16_t s_next_id;
/* 24 Mbps: 1470 bytes in ~0.6 ms of air, and no packet lost between two 7" boards 2 m apart where 54 Mbps
 * lost 5..33 % (docs/ESPNOW.md); an app that needs ESP-NOW's full range sets PAPP_ESPN_RATE_1M */
#define DEFAULT_RATE PAPP_ESPN_RATE_24M
static uint8_t s_default_rate;      /* PAPP_ESPN_RATE_*: broadcast and peers without their own */
static papp_espn_stats_t s_stats;
static int64_t s_tx_us, s_tx_max_us;       /* time in the RPC to the C6 per send (log at stop) */

/* ── The C6 side's events (esp_hosted's RPC task) ───────────────────────── */

static void on_event(const uint8_t *m, size_t n)
{
    if (m[0] == LXEN_EV_RECV && n >= 15) {
        if (!s_started) return;
        size_t len = n - 15;
        if (len > PAPP_ESPN_MAX_LEN) len = PAPP_ESPN_MAX_LEN;
        xSemaphoreTake(s_rx_lock, portMAX_DELAY);
        if (s_rx_count >= RX_SLOTS) {
            s_stats.rx_dropped++;
            xSemaphoreGive(s_rx_lock);
            return;
        }
        rx_slot_t *r = &s_rx[(s_rx_head + s_rx_count) % RX_SLOTS];
        memset(&r->hdr, 0, sizeof(r->hdr));
        memcpy(r->hdr.mac, m + 1, 6);
        r->hdr.broadcast = memcmp(m + 7, BCAST, 6) == 0;
        r->hdr.rssi = (int8_t)m[13];
        r->hdr.channel = m[14];
        r->hdr.len = (uint16_t)(n - 15);
        r->hdr.time_us = esp_timer_get_time();
        memcpy(r->data, m + 15, len);
        s_rx_count++;
        s_stats.received++;
        xSemaphoreGive(s_rx_lock);
        xSemaphoreGive(s_rx_sem);
    } else if (m[0] == LXEN_EV_SENT && n >= 10) {
        papp_espn_sent_t s = { .id = m[1] | m[2] << 8, .status = m[9], .time_us = esp_timer_get_time() };
        xSemaphoreGive(s_window);
        memcpy(s.mac, m + 3, 6);
        xSemaphoreTake(s_rx_lock, portMAX_DELAY);
        if (s.status == PAPP_ESPN_SENT_OK) s_stats.delivered++;
        else if (s.status == PAPP_ESPN_SENT_NO_ACK) s_stats.no_ack++;
        else s_stats.failed++;
        if (s_sent_count == SENT_SLOTS) {           /* the oldest goes */
            s_sent_head = (s_sent_head + 1) % SENT_SLOTS;
            s_sent_count--;
        }
        s_sent[(s_sent_head + s_sent_count) % SENT_SLOTS] = s;
        s_sent_count++;
        xSemaphoreGive(s_rx_lock);
        xSemaphoreGive(s_sent_sem);
    }
}

/* ── The task ───────────────────────────────────────────────────────────── */

static int peer_index(const uint8_t *mac)
{
    for (int i = 0; i < s_npeers; i++)
        if (!memcmp(s_peers[i], mac, 6)) return i;
    return -1;
}

static int err_to_papp(esp_err_t e)
{
    switch (e) {
    case ESP_OK: return PAPP_E_OK;
    case ESP_ERR_NOT_SUPPORTED: return PAPP_E_UNSUPPORTED;
    case ESP_ERR_TIMEOUT: return PAPP_E_TIMEOUT;
    case 0x3000 + 100 + 4: return PAPP_E_LIMIT;     /* ESP_ERR_ESPNOW_FULL */
    case 0x3000 + 100 + 2:                         /* ESP_ERR_ESPNOW_ARG */
    case 0x3000 + 100 + 5:                         /* ESP_ERR_ESPNOW_NOT_FOUND */
    case 0x3000 + 100 + 9:                         /* ESP_ERR_ESPNOW_CHAN */
    case ESP_ERR_INVALID_ARG: return PAPP_E_ARG;
    case ESP_ERR_NO_MEM: return PAPP_E_NOMEM;
    default: return PAPP_E_IO;
    }
}

static int c6_peer_add(const uint8_t *mac, uint8_t channel, bool encrypt, const uint8_t *lmk, uint8_t rate)
{
    uint8_t a[25] = { 0 };
    memcpy(a, mac, 6);
    a[6] = channel;
    a[7] = encrypt;
    if (encrypt && lmk) memcpy(a + 8, lmk, 16);
    a[24] = rate ? rate : s_default_rate;
    int r = err_to_papp(lx_espnow_cmd(LXEN_CMD_PEER_ADD, a, sizeof(a), NULL, NULL, 1000));
    if (r == PAPP_E_OK && peer_index(mac) < 0 && s_npeers < PAPP_ESPN_MAX_PEERS)
        memcpy(s_peers[s_npeers++], mac, 6);
    return r;
}

static void tx_one(tx_slot_t *t)
{
    bool bcast = !memcmp(t->mac, BCAST, 6);
    if (!bcast && peer_index(t->mac) < 0) {
        int r = c6_peer_add(t->mac, 0, false, NULL, 0);
        if (r != PAPP_E_OK) ESP_LOGW(TAG, "peer %02x:%02x:..:%02x: %d", t->mac[0], t->mac[1], t->mac[5], r);
        /* on failure the C6 reports the send as failed (unknown peer) */
    }
    /* wait for a place in the window; a report lost on the way frees its place after 50 ms */
    xSemaphoreTake(s_window, pdMS_TO_TICKS(50));
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = lx_espnow_send(t->id, t->mac, t->data, t->len);
    int64_t dt = esp_timer_get_time() - t0;
    s_tx_us += dt;
    if (dt > s_tx_max_us) s_tx_max_us = dt;
    if (e != ESP_OK) {                         /* didn't reach the C6: no report would come */
        uint8_t m[10] = { LXEN_EV_SENT, (uint8_t)t->id, (uint8_t)(t->id >> 8) };
        memcpy(m + 3, t->mac, 6);
        m[9] = LXEN_SENT_FAILED;
        on_event(m, sizeof(m));
    }
}

static void espn_task(void *arg)
{
    (void)arg;
    msg_t m;
    for (;;) {
        xQueueReceive(s_msgs, &m, portMAX_DELAY);
        if (m.type == MSG_TX) {
            tx_one(&s_tx[m.slot]);
            int16_t slot = m.slot;
            xQueueSend(s_free_tx, &slot, 0);
        } else {
            m.job->result = m.job->fn(m.job->arg);
            xSemaphoreGive(s_job_done);
        }
    }
}

static bool setup(void)
{
    if (s_task) return true;
    if (!s_job_done) s_job_done = xSemaphoreCreateBinary();
    if (!s_rx_lock) s_rx_lock = xSemaphoreCreateMutex();
    if (!s_rx_sem) s_rx_sem = xSemaphoreCreateCounting(RX_SLOTS * 2, 0);
    if (!s_sent_sem) s_sent_sem = xSemaphoreCreateCounting(SENT_SLOTS * 4, 0);
    if (!s_msgs) s_msgs = xQueueCreate(TX_SLOTS + 2, sizeof(msg_t));
    if (!s_free_tx) s_free_tx = xQueueCreate(TX_SLOTS, sizeof(int16_t));
    if (!s_window) s_window = xSemaphoreCreateCounting(WINDOW, WINDOW);
    if (!s_tx) s_tx = heap_caps_calloc(TX_SLOTS, sizeof(tx_slot_t), MALLOC_CAP_SPIRAM);
    if (!s_rx) s_rx = heap_caps_calloc(RX_SLOTS, sizeof(rx_slot_t), MALLOC_CAP_SPIRAM);
    if (!s_job_done || !s_window || !s_rx_lock || !s_rx_sem || !s_sent_sem || !s_msgs || !s_free_tx || !s_tx || !s_rx)
        return false;
    for (int16_t i = 0; i < TX_SLOTS; i++) xQueueSend(s_free_tx, &i, 0);
    if (xTaskCreate(espn_task, "lx_espn", 4096, NULL, 5, NULL) != pdPASS) return false;
    lx_espnow_set_event_cb(on_event);
    s_task = true;
    return true;
}

/* fn(arg) on the task, waited for (the service lock is held: one job at a time) */
static int run_job(int (*fn)(void *), void *arg)
{
    job_t j = { .fn = fn, .arg = arg };
    msg_t m = { .type = MSG_JOB, .job = &j };
    xSemaphoreTake(s_job_done, 0);
    xQueueSend(s_msgs, &m, portMAX_DELAY);
    xSemaphoreTake(s_job_done, portMAX_DELAY);
    return j.result;
}

static int job_hello(void *arg)
{
    (void)arg;
    uint8_t h[12];
    if (lx_espnow_probe(h) != ESP_OK) return PAPP_E_UNSUPPORTED;
    memcpy(s_hello, h, sizeof(h));
    s_have_hello = true;
    return PAPP_E_OK;
}

static int job_start(void *arg)
{
    uint8_t ch = *(uint8_t *)arg, out[1] = { 0 };
    size_t ol = sizeof(out);
    int r = err_to_papp(lx_espnow_cmd(LXEN_CMD_START, &ch, 1, out, &ol, 2000));
    if (r == PAPP_E_OK) s_channel = out[0];
    return r;
}

static int job_stop(void *arg)
{
    (void)arg;
    return err_to_papp(lx_espnow_cmd(LXEN_CMD_STOP, NULL, 0, NULL, NULL, 1000));
}

static int job_pmk(void *arg) { return err_to_papp(lx_espnow_cmd(LXEN_CMD_PMK, arg, 16, NULL, NULL, 1000)); }

static int job_peer_add(void *arg)
{
    const papp_espn_peer_t *p = arg;
    return c6_peer_add(p->mac, p->channel, p->encrypt != 0, p->lmk, p->rate);
}

static int job_rate(void *arg) { return err_to_papp(lx_espnow_cmd(LXEN_CMD_RATE, arg, 7, NULL, NULL, 1000)); }

static int job_peer_del(void *arg)
{
    const uint8_t *mac = arg;
    int r = err_to_papp(lx_espnow_cmd(LXEN_CMD_PEER_DEL, mac, 6, NULL, NULL, 1000));
    int i = peer_index(mac);
    if (i >= 0) {
        memmove(s_peers[i], s_peers[i + 1], (size_t)(s_npeers - i - 1) * 6);
        s_npeers--;
    }
    return r;
}

/* ── The interface ──────────────────────────────────────────────────────── */

static void lock(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

/* The radio for the run, the task, and whether the C6 can (asked once a run) */
static int ready(void)
{
    int r = lx_svc_net_hold();
    if (r != PAPP_E_OK) return r;
    if (!setup()) return PAPP_E_NOMEM;
    if (!s_have_hello) {
        r = run_job(job_hello, NULL);
        if (r != PAPP_E_OK) return r;
    }
    return PAPP_E_OK;
}

static void clear_queues(void)
{
    xSemaphoreTake(s_rx_lock, portMAX_DELAY);
    s_rx_head = s_rx_count = 0;
    s_sent_head = s_sent_count = 0;
    while (xSemaphoreTake(s_rx_sem, 0) == pdTRUE) {}
    while (xSemaphoreTake(s_sent_sem, 0) == pdTRUE) {}
    while (uxSemaphoreGetCount(s_window) < WINDOW) xSemaphoreGive(s_window);
    xSemaphoreGive(s_rx_lock);
}

static int espn_info(papp_espn_info_t *out)
{
    if (!out) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    memset(out, 0, sizeof(*out));
    int r = ready();
    if (r == PAPP_E_OK) {
        run_job(job_hello, NULL);               /* the channel now */
        out->present = 1;
        out->started = s_started;
        out->channel = s_hello[10];
        out->joined = lx_net_channel() != 0;
        memcpy(out->mac, s_hello + 4, 6);
        out->max_len = PAPP_ESPN_MAX_LEN;
        out->peers = (uint8_t)s_npeers;
    }
    unlock();
    SVC_LEAVE();
    return r == PAPP_E_UNSUPPORTED || r == PAPP_E_OK ? PAPP_E_OK : r;
}

static int espn_start(uint8_t channel)
{
    if (channel > 14) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    int r = ready();
    if (r == PAPP_E_OK) {
        bool fresh = !s_started;
        if (fresh) {
            clear_queues();
            s_npeers = 0;
            s_default_rate = DEFAULT_RATE;
            memset(&s_stats, 0, sizeof(s_stats));
        }
        /* scanning / joining / joined: the station's channel stays (a channel change would break the join) */
        lx_net_state_t ns = lx_net_state();
        uint8_t ch = ns == LX_NET_SCANNING || ns == LX_NET_CONNECTING || ns == LX_NET_CONNECTED ? 0 : channel;
        r = run_job(job_start, &ch);
        if (r == PAPP_E_OK && fresh) {          /* broadcast at the default rate (ESP-NOW's own is 1 Mbps) */
            uint8_t a[7];
            memcpy(a, BCAST, 6);
            a[6] = DEFAULT_RATE;
            if (run_job(job_rate, a) != PAPP_E_OK) ESP_LOGW(TAG, "broadcast rate not set");
        }
        if (r == PAPP_E_OK) {
            s_started = true;
            ESP_LOGI(TAG, "started on channel %u%s", s_channel, lx_net_channel() ? " (the network's)" : "");
        }
    }
    unlock();
    SVC_LEAVE();
    return r;
}

static void stop_locked(void)
{
    if (!s_started) return;
    s_started = false;
    run_job(job_stop, NULL);                    /* after the packets still queued */
    s_npeers = 0;
    clear_queues();
    ESP_LOGI(TAG, "stopped: %u sent (%u delivered, %u no ack, %u failed), %u received, %u dropped",
             (unsigned)s_stats.sent, (unsigned)s_stats.delivered, (unsigned)s_stats.no_ack,
             (unsigned)s_stats.failed, (unsigned)s_stats.received, (unsigned)s_stats.rx_dropped);
    if (s_stats.sent)
        ESP_LOGI(TAG, "send RPC to the C6: %lld us average, %lld us longest", s_tx_us / s_stats.sent, s_tx_max_us);
    s_tx_us = s_tx_max_us = 0;
}

static void espn_stop(void)
{
    SVC_ENTER();
    lock();
    stop_locked();
    unlock();
    SVC_LEAVE();
}

static int espn_set_pmk(const uint8_t pmk[16])
{
    if (!pmk) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    uint8_t k[16];
    memcpy(k, pmk, 16);
    int r = !s_started ? PAPP_E_UNSUPPORTED : run_job(job_pmk, k);
    unlock();
    SVC_LEAVE();
    return r;
}

static int espn_add_peer(const papp_espn_peer_t *peer)
{
    if (!peer || !memcmp(peer->mac, BCAST, 6) || (peer->mac[0] & 1) || peer->channel > 14) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    papp_espn_peer_t p = *peer;
    int r = !s_started ? PAPP_E_UNSUPPORTED
          : peer_index(p.mac) < 0 && s_npeers >= PAPP_ESPN_MAX_PEERS ? PAPP_E_LIMIT : run_job(job_peer_add, &p);
    unlock();
    SVC_LEAVE();
    return r;
}

static int espn_del_peer(const uint8_t mac[6])
{
    if (!mac || !memcmp(mac, BCAST, 6)) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    uint8_t m[6];
    memcpy(m, mac, 6);
    int r = !s_started ? PAPP_E_UNSUPPORTED : run_job(job_peer_del, m);
    unlock();
    SVC_LEAVE();
    return r;
}

static int espn_send(const uint8_t mac[6], const void *data, size_t len)
{
    if (!data || !len || len > PAPP_ESPN_MAX_LEN || (mac && (mac[0] & 1) && memcmp(mac, BCAST, 6)))
        return PAPP_E_ARG;
    if (!s_started) return PAPP_E_UNSUPPORTED;
    if (lx_svc_exit_flag) return PAPP_E_EXIT;
    SVC_ENTER();
    int16_t slot = -1;
    int r = PAPP_E_LIMIT;
    /* up to 100 ms for a free place, in short waits: an app sending in a loop that ignores the exit request
     * must not stay inside the call, or the forced stop can't catch it outside one */
    for (int i = 0; i < 10 && slot < 0; i++) {
        if (lx_svc_exit_flag) {
            r = PAPP_E_EXIT;
            break;
        }
        if (xQueueReceive(s_free_tx, &slot, pdMS_TO_TICKS(10)) != pdTRUE) slot = -1;
    }
    if (slot >= 0) {
        tx_slot_t *t = &s_tx[slot];
        memcpy(t->mac, mac ? mac : BCAST, 6);
        memcpy(t->data, data, len);
        t->len = (uint16_t)len;
        lock();                                 /* ids in order with the queue */
        if (++s_next_id == 0) s_next_id = 1;
        t->id = s_next_id;
        s_stats.sent++;
        msg_t m = { .type = MSG_TX, .slot = slot };
        xQueueSend(s_msgs, &m, portMAX_DELAY);
        r = t->id;
        unlock();
    }
    SVC_LEAVE();
    return r;
}

/* Waits for sem in slices that give up when the app is asked to exit */
static int wait_for(SemaphoreHandle_t sem, uint32_t timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        if (lx_svc_exit_flag) return PAPP_E_EXIT;
        int64_t left = (end - esp_timer_get_time()) / 1000;
        uint32_t slice = left <= 0 ? 0 : left > SLICE_MS ? SLICE_MS : (uint32_t)left;
        if (xSemaphoreTake(sem, pdMS_TO_TICKS(slice)) == pdTRUE) return PAPP_E_OK;
        if (left <= 0) return PAPP_E_TIMEOUT;
    }
}

static int espn_recv(papp_espn_rx_t *rx, void *buf, size_t size, uint32_t timeout_ms)
{
    if (!buf && size) return PAPP_E_ARG;
    if (!s_started) return PAPP_E_UNSUPPORTED;
    SVC_ENTER();
    int r = wait_for(s_rx_sem, timeout_ms);
    if (r == PAPP_E_OK) {
        xSemaphoreTake(s_rx_lock, portMAX_DELAY);
        if (!s_rx_count) {
            r = PAPP_E_TIMEOUT;                 /* cleared by a stop meanwhile */
        } else {
            rx_slot_t *s = &s_rx[s_rx_head];
            size_t n = s->hdr.len < size ? s->hdr.len : size;
            if (n > PAPP_ESPN_MAX_LEN) n = PAPP_ESPN_MAX_LEN;
            memcpy(buf, s->data, n);
            if (rx) *rx = s->hdr;
            s_rx_head = (s_rx_head + 1) % RX_SLOTS;
            s_rx_count--;
            r = (int)n;
        }
        xSemaphoreGive(s_rx_lock);
    }
    SVC_LEAVE();
    return r;
}

static int espn_sent(papp_espn_sent_t *out, uint32_t timeout_ms)
{
    if (!out) return PAPP_E_ARG;
    SVC_ENTER();
    int r;
    for (;;) {
        r = !s_sent_sem ? PAPP_E_TIMEOUT : wait_for(s_sent_sem, timeout_ms);
        if (r != PAPP_E_OK) break;
        xSemaphoreTake(s_rx_lock, portMAX_DELAY);
        bool got = s_sent_count > 0;
        if (got) {
            *out = s_sent[s_sent_head];
            s_sent_head = (s_sent_head + 1) % SENT_SLOTS;
            s_sent_count--;
        }
        xSemaphoreGive(s_rx_lock);
        if (got) {
            r = 1;
            break;
        }
        /* a report the ring dropped (its semaphore count stayed): try the next */
    }
    SVC_LEAVE();
    return r;
}

static int espn_set_rate(const uint8_t mac[6], uint8_t rate)
{
    if (rate > PAPP_ESPN_RATE_54M || (mac && (mac[0] & 1) && memcmp(mac, BCAST, 6))) return PAPP_E_ARG;
    SVC_ENTER();
    lock();
    uint8_t a[7];
    memcpy(a, mac ? mac : BCAST, 6);
    a[6] = rate;
    int r = PAPP_E_UNSUPPORTED;
    if (s_started) {
        if (mac && memcmp(mac, BCAST, 6) && peer_index(mac) < 0) {
            papp_espn_peer_t p = { .rate = rate };      /* not a peer yet: added with the rate */
            memcpy(p.mac, mac, 6);
            r = run_job(job_peer_add, &p);
        } else {
            r = run_job(job_rate, a);
            if (r == PAPP_E_OK && (!mac || !memcmp(mac, BCAST, 6))) s_default_rate = rate;
        }
    }
    unlock();
    SVC_LEAVE();
    return r;
}

static int espn_stats(papp_espn_stats_t *out)
{
    if (!out) return PAPP_E_ARG;
    *out = s_stats;
    return PAPP_E_OK;
}

void lx_svc_espn_end_run(void)
{
    if (!s_lock) return;
    lock();
    stop_locked();
    s_have_hello = false;                       /* asked again next run (the C6 may be updated by then) */
    unlock();
}

const papp_if_espn_t lx_if_espn = {
    .hdr = { PAPP_IF_ESPN, PAPP_IF_ESPN_VER, sizeof(papp_if_espn_t) },
    .info     = espn_info,
    .start    = espn_start,
    .stop     = espn_stop,
    .set_pmk  = espn_set_pmk,
    .add_peer = espn_add_peer,
    .del_peer = espn_del_peer,
    .send     = espn_send,
    .recv     = espn_recv,
    .sent     = espn_sent,
    .stats    = espn_stats,
    .set_rate = espn_set_rate,
};
