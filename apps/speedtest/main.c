/*
 * Speedtest: a native PAPP2, single-stream network test against Ookla servers.
 *
 * Server discovery and the test endpoints follow the public Speedtest.net
 * client protocol: /api/js/servers, /speedtest/latency.txt,
 * /speedtest/randomNxN.jpg and /speedtest/upload.php. This is a compact
 * diagnostic for the P4, not Ookla's licensed CLI/SDK and not a multi-stream
 * replacement for the Speedtest.net browser test.
 */
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "papp/papp.h"
#include "edu_ui.h"

PAPP_MANIFEST(.id = "tool.speedtest", .name = "Speedtest", .version = PAPP_APP_VERSION,
              .main_stack = 16384);

#define DISCOVERY_URL "https://www.speedtest.net/api/js/servers?engine=js&https_functional=true&limit=12"
#define SERVER_LIMIT 12
#define LOCAL_DISCOVERY_PORT 8766
#define RESPONSE_MAX 32768
#define DOWNLOAD_URL_MAX 256
#define OOKLA_UPLOAD_BYTES (512u * 1024u)
#define LOCAL_UPLOAD_BYTES (8u * 1024u * 1024u)
#define DOWNLOAD_SECONDS 7
#define SPEED_SAMPLES 64
#define SPEED_SAMPLE_INTERVAL_US 500000LL
#define IO_BUFFER_BYTES 4096u
#define NET_SEND_CHUNK_BYTES (16u * 1024u)
#define SD_TEMP_PATH_MAX 48
#define DOWNLOAD_MAX_REQUESTS 8
#define FILE_DOWNLOAD_RING_BYTES (16u * 1024u * 1024u)
#define FILE_SPACE_MARGIN_BYTES  (1u * 1024u * 1024u)
#define FILE_REQUIRED_BYTES      (FILE_DOWNLOAD_RING_BYTES + FILE_SPACE_MARGIN_BYTES)
#define MIB_BYTES              (1024u * 1024u)
#define FILE_REQUIRED_MIB      (FILE_REQUIRED_BYTES / MIB_BYTES)
#define SRAM_TEST_BUFFER_BYTES (16u * 1024u)
#define SRAM_HEADROOM_BYTES    (8u * 1024u)
#define SRAM_REQUIRED_BYTES    (SRAM_TEST_BUFFER_BYTES + SRAM_HEADROOM_BYTES)
#define RETRY_COUNT_MAX 3

enum { ACT_START = 1, ACT_CANCEL, ACT_CHANGE, ACT_TOGGLE_SERVER, ACT_TOGGLE_TARGET, ACT_TOGGLE_MODE,
       ACT_TOGGLE_RETRIES };
enum { ST_IDLE, ST_DISCOVER, ST_LATENCY, ST_DOWNLOAD, ST_UPLOAD, ST_DONE, ST_ERROR, ST_CANCELLED };
enum { TARGET_PSRAM, TARGET_SD, TARGET_SRAM, TARGET_USB };

typedef struct {
    char url[192];
    char name[48];
    char sponsor[64];
    char id[20];
    double distance;
} server_t;

typedef struct {
    int state;
    int progress;                 /* 0..1000 */
    int64_t started_us;
    int64_t ended_us;
    double ping_ms;
    double download_mbps;
    double upload_mbps;
    char server[96];
    char network[24];
    char status[96];
} result_t;

static volatile int s_state = ST_IDLE;
static volatile int s_progress;
static int64_t s_test_start_us;
static int64_t s_test_end_us;
static volatile int s_cancel;
static volatile double s_ping_ms;
static volatile double s_download_mbps;
static volatile double s_upload_mbps;
static volatile double s_live_mbps;
static volatile int s_download_error;
static volatile int s_upload_error;
enum { UPLOAD_PHASE_NONE, UPLOAD_PHASE_FILE_READ, UPLOAD_PHASE_CONNECT,
       UPLOAD_PHASE_SEND, UPLOAD_PHASE_RESPONSE };
static int s_upload_failure_phase;
static double s_download_history[SPEED_SAMPLES];
static double s_upload_history[SPEED_SAMPLES];
static unsigned s_download_samples, s_upload_samples;
static server_t s_servers[SERVER_LIMIT];
static server_t s_selected_server;
static int s_server_count, s_selected_index;
static bool s_selected_valid;
static bool s_show_server = true;
static bool s_local_mode;
static char s_network_path[24] = "Network: checking";
enum {
    FOCUS_START = 0,
    FOCUS_TARGET,
    FOCUS_RETRIES,
    FOCUS_MODE,
    FOCUS_CHANGE_SERVER,
    FOCUS_SERVER_LABEL,
    FOCUS_CLOSE,
    FOCUS_COUNT,
};
static int s_focus_control = FOCUS_START;
static int s_io_target = TARGET_PSRAM;
static int s_retry_count = 2;
static double s_dial_mbps;
static int64_t s_dial_last_us;
static int64_t s_dial_test_start_us;
static bool s_file_space_known;
static bool s_file_space_enough;
static char s_server[96];
static char s_status[96] = "Ready to test";
static papp_thread_t *s_worker;
static papp_mutex_t *s_result_lock;
static papp_surface_t *s_surface;
static bool s_quit;
static uint32_t s_prev_pad_buttons;
static bool s_prev_enter;

static void graph_reset(void)
{
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    s_download_samples = s_upload_samples = 0;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
}

static void graph_add(int state, double mbps)
{
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    double *values = state == ST_DOWNLOAD ? s_download_history : s_upload_history;
    unsigned *count = state == ST_DOWNLOAD ? &s_download_samples : &s_upload_samples;
    if (*count == SPEED_SAMPLES) {
        memmove(values, values + 1, (SPEED_SAMPLES - 1) * sizeof(values[0]));
        (*count)--;
    }
    values[(*count)++] = mbps;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
}

static void set_status(int state, int progress, const char *status)
{
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    s_state = state;
    s_progress = progress;
    snprintf(s_status, sizeof(s_status), "%s", status);
    if ((state == ST_DONE || state == ST_ERROR || state == ST_CANCELLED) &&
        s_test_start_us > 0 && s_test_end_us == 0)
        s_test_end_us = papp_time_us();
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
}

static bool cancelled(void)
{
    return s_cancel || papp_exit_requested();
}

static bool transient_test_error(int error)
{
    return error == PAPP_E_TIMEOUT || error == PAPP_E_RESET ||
           error == PAPP_E_DNS || error == PAPP_E_REFUSED ||
           error == PAPP_E_NOT_CONNECTED || error == PAPP_E_LIMIT || error >= 500;
}

static uint32_t nonce(void);

static const char *target_name(void)
{
    if (s_io_target == TARGET_SD) return "SD card";
    if (s_io_target == TARGET_SRAM) return "SRAM";
    if (s_io_target == TARGET_USB) return "USB drive";
    return "PSRAM";
}

static const char *target_mount(void)
{
    return s_io_target == TARGET_USB ? "/usb" : "/sd";
}

static bool target_uses_file(void)
{
    return s_io_target == TARGET_SD || s_io_target == TARGET_USB;
}

static size_t upload_bytes(void)
{
    /* Local uploads are deliberately longer for sustained-path diagnostics;
     * keep Ookla's legacy endpoint request at its known-compatible size. */
    return s_local_mode ? LOCAL_UPLOAD_BYTES : OOKLA_UPLOAD_BYTES;
}

static size_t sram_free_bytes(void)
{
    return papp_mem_free_size(PAPP_MEM_FAST);
}

static bool sram_space_enough(void)
{
    return sram_free_bytes() >= SRAM_REQUIRED_BYTES;
}

static void check_sram_space(void)
{
    size_t free_bytes = sram_free_bytes();
    char status[96];
    if (free_bytes >= SRAM_REQUIRED_BYTES) {
        snprintf(status, sizeof(status), "SRAM test needs 16 KiB; %u KiB available",
                 (unsigned)(free_bytes / 1024));
        set_status(ST_IDLE, 0, status);
    } else {
        snprintf(status, sizeof(status), "SRAM test needs 24 KiB; only %u KiB free",
                 (unsigned)(free_bytes / 1024));
        set_status(ST_ERROR, 0, status);
    }
}

static bool make_temp_path(char *path, size_t cap)
{
    int n = snprintf(path, cap, "%s/.speedtest-%08lx.tmp", target_mount(), (unsigned long)nonce());
    return n > 0 && (size_t)n < cap;
}

static void remove_temp_file(const papp_if_fs_t *fs, const char *path)
{
    if (fs && path && path[0]) (void)fs->remove(path);
}

static bool file_write_all(const papp_if_fs_t *fs, papp_file_t *file,
                           const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        size_t n = fs->write(file, p, len);
        if (!n || n > len) return false;
        p += n;
        len -= n;
    }
    return true;
}

static bool file_read_exact(const papp_if_fs_t *fs, papp_file_t *file,
                            void *data, size_t len)
{
    uint8_t *p = data;
    while (len) {
        size_t n = fs->read(file, p, len);
        if (!n || n > len) return false;
        p += n;
        len -= n;
    }
    return true;
}

static bool file_write_ring(const papp_if_fs_t *fs, papp_file_t *file,
                            const void *data, size_t len, size_t *offset)
{
    const uint8_t *p = data;
    while (len) {
        size_t room = FILE_DOWNLOAD_RING_BYTES - *offset;
        size_t chunk = len < room ? len : room;
        if (!file_write_all(fs, file, p, chunk)) return false;
        p += chunk;
        len -= chunk;
        *offset += chunk;
        if (*offset == FILE_DOWNLOAD_RING_BYTES) {
            if (fs->seek(file, 0, SEEK_SET) != 0) return false;
            *offset = 0;
        }
    }
    return true;
}

static void check_file_space(void)
{
    uint64_t free_bytes = 0;
    const char *name = target_name();
    s_file_space_known = papp_fs_space(target_mount(), NULL, &free_bytes);
    s_file_space_enough = s_file_space_known && free_bytes >= FILE_REQUIRED_BYTES;
    if (!s_file_space_known) {
        char msg[96];
        if (s_io_target == TARGET_USB)
            snprintf(msg, sizeof(msg), "USB needs FAT32/exFAT; insert a supported drive");
        else
            snprintf(msg, sizeof(msg), "SD needs %u MiB; free space could not be checked",
                     (unsigned)FILE_REQUIRED_MIB);
        set_status(s_io_target == TARGET_USB ? ST_ERROR : ST_IDLE, 0, msg);
        return;
    }
    uint64_t free_mib = (free_bytes + MIB_BYTES - 1) / MIB_BYTES;
    char msg[96];
    if (s_file_space_enough) {
        snprintf(msg, sizeof(msg), "%.8s ready: needs %u MiB; %llu MiB free", name,
                 (unsigned)FILE_REQUIRED_MIB,
                 (unsigned long long)free_mib);
        set_status(ST_IDLE, 0, msg);
    } else {
        snprintf(msg, sizeof(msg), "%.8s needs %u MiB; only %llu MiB free", name,
                 (unsigned)FILE_REQUIRED_MIB,
                 (unsigned long long)free_mib);
        set_status(ST_ERROR, 0, msg);
    }
}

static uint32_t nonce(void)
{
    uint32_t v = 0;
    if (!papp_random(&v, sizeof(v))) v = (uint32_t)papp_time_us();
    return v;
}

static void short_server_label(const server_t *server, char *out, size_t cap)
{
    char sponsor[64];
    snprintf(sponsor, sizeof(sponsor), "%s", server->sponsor[0] ? server->sponsor : "Ookla");
    char *space = strpbrk(sponsor, " \t");
    if (space) *space = 0;
    snprintf(out, cap, "%.24s / %.24s", sponsor,
             server->name[0] ? server->name : server->id);
}

/* Decode the small, flat JSON string fields returned by Ookla's server API. */
static bool json_string(const char *begin, const char *end, const char *key, char *out, size_t cap)
{
    char pattern[40];
    if (snprintf(pattern, sizeof(pattern), "\"%s\"", key) >= (int)sizeof(pattern)) return false;
    const char *p = begin;
    while (p < end) {
        p = strstr(p, pattern);
        if (!p || p >= end) return false;
        p += strlen(pattern);
        while (p < end && isspace((unsigned char)*p)) p++;
        if (p >= end || *p++ != ':') continue;
        while (p < end && isspace((unsigned char)*p)) p++;
        if (p >= end || *p++ != '"') return false;
        size_t n = 0;
        while (p < end && *p != '"') {
            char c = *p++;
            if (c == '\\' && p < end) c = *p++;
            if (n + 1 < cap) out[n++] = c;
        }
        out[n] = 0;
        return p < end && *p == '"';
    }
    return false;
}

static double json_number(const char *begin, const char *end, const char *key, double fallback)
{
    char pattern[40];
    if (snprintf(pattern, sizeof(pattern), "\"%s\"", key) >= (int)sizeof(pattern)) return fallback;
    const char *p = strstr(begin, pattern);
    if (!p || p >= end) return fallback;
    p += strlen(pattern);
    while (p < end && (isspace((unsigned char)*p) || *p == ':')) p++;
    char *q = NULL;
    double d = strtod(p, &q);
    return q != p && q <= end ? d : fallback;
}

static int socket_send_all(const papp_if_net_t *net, papp_sock_t *sock, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        int n = net->send(sock, p, len, 10000);
        if (n <= 0) return n ? n : PAPP_E_RESET;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return PAPP_E_OK;
}

static int discover_servers(const papp_if_net_t *net, server_t *out, int max)
{
    int status = 0, len = 0;
    papp_http_req_t req = { .url = DISCOVERY_URL, .timeout_ms = 12000 };
    papp_http_t *h = net->http_open(&req, &status);
    if (!h || status != 200) {
        if (h) net->http_close(h);
        return -1;
    }
    char *body = malloc(RESPONSE_MAX);
    if (!body) { net->http_close(h); return -1; }
    while (len < RESPONSE_MAX - 1 && !cancelled()) {
        int n = net->http_read(h, body + len, RESPONSE_MAX - 1 - len);
        if (n <= 0) break;
        len += n;
    }
    net->http_close(h);
    body[len] = 0;

    int count = 0;
    const char *p = body;
    while (count < max && (p = strchr(p, '{')) != NULL) {
        const char *end = strchr(p, '}');
        if (!end) break;
        server_t *s = &out[count];
        memset(s, 0, sizeof(*s));
        bool ok = json_string(p, end, "url", s->url, sizeof(s->url)) &&
                  json_string(p, end, "id", s->id, sizeof(s->id));
        if (ok) {
            json_string(p, end, "name", s->name, sizeof(s->name));
            json_string(p, end, "sponsor", s->sponsor, sizeof(s->sponsor));
            s->distance = json_number(p, end, "d", 1e9);
            count++;
        }
        p = end + 1;
    }
    free(body);
    return count;
}

static bool server_url(const server_t *s, const char *leaf, char *out, size_t cap)
{
    size_t n = strlen(s->url);
    const char *suffix = strstr(s->url, "upload.php");
    if (!suffix) return false;
    size_t base = (size_t)(suffix - s->url);
    int wrote = snprintf(out, cap, "%.*s%s", (int)base, s->url, leaf);
    return wrote > 0 && (size_t)wrote < cap && base < n;
}

static const char *detect_network_path(const papp_if_net_t *net)
{
    if (!net || !net->info) return "Network: unknown";
    papp_net_info_t info = {0};
    net->info(&info);
    /* lx_net reports its selected interface here. The AIO Ethernet netif has
     * route priority 150 versus Wi-Fi 100, so this is the path used by sockets. */
    if (strcmp(info.ssid, "Ethernet") == 0) return "Network: Ethernet";
    if (info.state == PAPP_NET_CONNECTED || info.state == PAPP_NET_CONNECTING || info.ssid[0])
        return "Network: Wi-Fi";
    return "Network: unknown";
}

static void set_network_path(const char *path)
{
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    snprintf(s_network_path, sizeof(s_network_path), "%s", path);
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
}

static double latency_probe(const papp_if_net_t *net, const server_t *s)
{
    char url[DOWNLOAD_URL_MAX];
    if (!server_url(s, "latency.txt", url, sizeof(url))) return -1;
    size_t n = strlen(url);
    snprintf(url + n, sizeof(url) - n, "?x=%08lx", (unsigned long)nonce());
    papp_http_req_t req = { .url = url, .headers = "Cache-Control: no-cache\r\n",
                            .timeout_ms = 4000, .max_redirects = 2 };
    int status = 0;
    int64_t start = papp_time_us();
    papp_http_t *h = net->http_open(&req, &status);
    if (!h) return -1;
    char tiny[16];
    int got = net->http_read(h, tiny, sizeof(tiny));
    net->http_close(h);
    if (status != 200 || got <= 0) return -1;
    return (papp_time_us() - start) / 1000.0;
}

static bool discover_local_server(const papp_if_net_t *net, server_t *server)
{
    if (!net || !net->info || !net->socket || !net->set_opt || !net->sendto || !net->recvfrom)
        return false;

    papp_net_info_t info = {0};
    net->info(&info);
    bool have_ip = false;
    papp_addr_t broadcast = { .family = PAPP_AF_INET, .port = LOCAL_DISCOVERY_PORT };
    for (int i = 0; i < 4; i++) {
        have_ip |= info.ip[i] != 0;
        broadcast.ip[i] = (uint8_t)(info.ip[i] | (uint8_t)~info.mask[i]);
    }
    if (!have_ip) return false;

    int err = 0;
    papp_sock_t *sock = net->socket(PAPP_SOCK_UDP, &err);
    if (!sock) return false;
    bool found = false;
    static const char request[] = "P4_SPEEDTEST_DISCOVER/1";
    if (net->set_opt(sock, PAPP_SO_BROADCAST, 1) == PAPP_E_OK) {
        int64_t deadline = papp_time_us() + 5000000;
        int64_t next_request = 0;
        while (!cancelled() && papp_time_us() < deadline) {
            int64_t now = papp_time_us();
            if (now >= next_request) {
                net->sendto(sock, request, sizeof(request) - 1, &broadcast);
                next_request = now + 500000;
            }
            char reply[64] = {0};
            papp_addr_t from = {0};
            int n = net->recvfrom(sock, reply, sizeof(reply) - 1, &from, 200);
            if (n <= 0) continue;
            reply[n < (int)sizeof(reply) ? n : (int)sizeof(reply) - 1] = 0;
            unsigned port = 0;
            if (sscanf(reply, "P4_SPEEDTEST/1 %u", &port) != 1 || port == 0 || port > 65535 ||
                from.ip[0] == 0)
                continue;

            memset(server, 0, sizeof(*server));
            snprintf(server->url, sizeof(server->url), "http://%u.%u.%u.%u:%u/speedtest/upload.php",
                     from.ip[0], from.ip[1], from.ip[2], from.ip[3], port);
            snprintf(server->name, sizeof(server->name), "Local LAN server");
            snprintf(server->sponsor, sizeof(server->sponsor), "Python");
            snprintf(server->id, sizeof(server->id), "local");
            found = true;
            break;
        }
    }
    net->close(sock);
    return found;
}

static double select_local_server(const papp_if_net_t *net, server_t *selected)
{
    set_status(ST_DISCOVER, 60, "Finding local speedtest server");
    if (!discover_local_server(net, selected)) return -1;
    double ms = latency_probe(net, selected);
    if (ms < 0) return -1;
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    s_selected_server = *selected;
    s_selected_index = -1;
    s_selected_valid = true;
    short_server_label(selected, s_server, sizeof(s_server));
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    return ms;
}

static double select_server(const papp_if_net_t *net, server_t *selected)
{
    server_t servers[SERVER_LIMIT];
    int count = discover_servers(net, servers, SERVER_LIMIT);
    if (count <= 0) return -1;
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    memcpy(s_servers, servers, (size_t)count * sizeof(servers[0]));
    s_server_count = count;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    double best = 1e9;
    int best_i = -1;
    /* The endpoint returns nearby candidates first; probe a small set to choose by RTT. */
    for (int i = 0; i < count && i < 5 && !cancelled(); i++) {
        char label[96];
        snprintf(label, sizeof(label), "Finding a nearby server (%d/%d)", i + 1, count < 5 ? count : 5);
        int probes = count < 5 ? count : 5;
        set_status(ST_LATENCY, 80 + (i * 160) / probes, label);
        double ms = latency_probe(net, &servers[i]);
        if (ms >= 0 && ms < best) { best = ms; best_i = i; }
    }
    if (best_i < 0) return -1;
    *selected = servers[best_i];
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    s_selected_server = *selected;
    s_selected_index = best_i;
    s_selected_valid = true;
    short_server_label(selected, s_server, sizeof(s_server));
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    return best;
}

static double run_download(const papp_if_net_t *net, const server_t *server)
{
    char url[DOWNLOAD_URL_MAX];
    /* Ookla servers expose a fixed image-size ladder; arbitrary dimensions 404. */
    if (!server_url(server, "random2000x2000.jpg", url, sizeof(url))) return -1;
    size_t n = strlen(url);
    snprintf(url + n, sizeof(url) - n, "?x=%08lx", (unsigned long)nonce());
    int64_t start = papp_time_us();
    uint64_t total = 0;
    uint64_t sample_bytes = 0;
    int64_t sample_start = start;
    int requests = 0;
    int consecutive_resets = 0;
    const papp_if_fs_t *fs = NULL;
    papp_file_t *out = NULL;
    char temp_path[SD_TEMP_PATH_MAX] = {0};
    uint8_t *memory_sink = NULL;
    size_t memory_sink_bytes = IO_BUFFER_BYTES * 4;
    size_t memory_offset = 0;
    size_t sd_offset = 0;
    if (target_uses_file()) {
        fs = papp_fs();
        if (!fs || !make_temp_path(temp_path, sizeof(temp_path)) || !(out = fs->open(temp_path, "wb"))) {
            s_download_error = PAPP_E_IO;
            char msg[96];
            snprintf(msg, sizeof(msg), "%s unavailable for download test", target_name());
            set_status(ST_ERROR, 0, msg);
            return -1;
        }
    } else {
        uint32_t caps = s_io_target == TARGET_SRAM ? PAPP_MEM_FAST : PAPP_MEM_LARGE;
        if (s_io_target == TARGET_SRAM) memory_sink_bytes = SRAM_TEST_BUFFER_BYTES;
        memory_sink = papp_alloc(memory_sink_bytes, caps, s_io_target == TARGET_SRAM ? 16 : 64);
        if (!memory_sink) {
            s_download_error = PAPP_E_NOMEM;
            set_status(ST_ERROR, 0, s_io_target == TARGET_SRAM
                ? "Not enough internal SRAM for test" : "Not enough PSRAM for download test");
            return -1;
        }
    }
    do {
        if (cancelled()) break;
        if (requests++) {
            size_t z = strlen(url);
            snprintf(url + z, sizeof(url) - z, "&r=%08lx", (unsigned long)nonce());
        }
        int status = 0;
        papp_http_req_t req = { .url = url, .headers = "Cache-Control: no-cache\r\n",
                                .timeout_ms = 12000, .max_redirects = 2 };
        papp_http_t *h = net->http_open(&req, &status);
        if (!h || status != 200) {
            s_download_error = status ? status : PAPP_E_HTTP;
            papp_log("speedtest: download request failed: status=%d url=%s\n", status, url);
            if (h) net->http_close(h);
            break;
        }
        uint8_t buf[2048];
        int got = 0;
        while (!cancelled() && (got = net->http_read(h, buf, sizeof(buf))) > 0) {
            if (target_uses_file()) {
                if (!file_write_ring(fs, out, buf, (size_t)got, &sd_offset)) {
                    s_download_error = PAPP_E_IO;
                    got = -1;
                    break;
                }
            } else {
                size_t first = memory_sink_bytes - memory_offset;
                if (first > (size_t)got) first = (size_t)got;
                memcpy(memory_sink + memory_offset, buf, first);
                if (first < (size_t)got) memcpy(memory_sink, buf + first, (size_t)got - first);
                memory_offset = (memory_offset + (size_t)got) % memory_sink_bytes;
            }
            total += (uint32_t)got;
            int64_t elapsed = papp_time_us() - start;
            sample_bytes += (uint32_t)got;
            int64_t sample_elapsed = papp_time_us() - sample_start;
            if (sample_elapsed >= SPEED_SAMPLE_INTERVAL_US) {
                double rate = (double)sample_bytes * 8.0 / ((double)sample_elapsed / 1000000.0) / 1000000.0;
                s_live_mbps = rate;
                graph_add(ST_DOWNLOAD, rate);
                sample_bytes = 0;
                sample_start = papp_time_us();
            }
            int progress = 250 + (int)(elapsed * 350 / (DOWNLOAD_SECONDS * 1000000LL));
            if (progress > 600) progress = 600;
            char status_text[64];
            snprintf(status_text, sizeof(status_text), "Download to %s", target_name());
            set_status(ST_DOWNLOAD, progress, status_text);
        }
        net->http_close(h);
        if (got == 0) consecutive_resets = 0;
        if (got == PAPP_E_RESET && !s_download_error &&
            consecutive_resets < 2 && requests < DOWNLOAD_MAX_REQUESTS && !cancelled()) {
            consecutive_resets++;
            papp_log("speedtest: download connection reset; retrying (%d/2)\n", consecutive_resets);
            continue;
        }
        if (got < 0 && !s_download_error) s_download_error = got;
        if (cancelled() || got < 0) break;
    } while (papp_time_us() - start < DOWNLOAD_SECONDS * 1000000LL && requests < DOWNLOAD_MAX_REQUESTS);
    double seconds = (papp_time_us() - start) / 1000000.0;
    if (out && fs->close(out) != 0 && !s_download_error) s_download_error = PAPP_E_IO;
    remove_temp_file(fs, temp_path);
    if (memory_sink) papp_free(memory_sink);
    if (cancelled() || s_download_error || !total) return -1;
    return seconds > 0 ? (double)total * 8.0 / seconds / 1000000.0 : -1;
}

static double run_upload(const papp_if_net_t *net, const server_t *server)
{
    s_upload_error = PAPP_E_OK;
    s_upload_failure_phase = UPLOAD_PHASE_NONE;
    char url[DOWNLOAD_URL_MAX], host[128], path[128];
    if (!server_url(server, "upload.php", url, sizeof(url))) return -1;
    size_t upload_size = upload_bytes();
    /* Local diagnostic servers use plain HTTP on the LAN. Ookla discovery is
     * filtered for HTTPS-capable hosts and keeps the legacy HTTPS upgrade. */
    bool tls = !s_local_mode;
    const char *authority = url + (strncmp(url, "https://", 8) == 0 ? 8 : 7);
    const char *slash = strchr(authority, '/');
    if (!slash || (size_t)(slash - authority) >= sizeof(host)) return -1;
    snprintf(host, sizeof(host), "%.*s", (int)(slash - authority), authority);
    snprintf(path, sizeof(path), "%s?x=%08lx", slash, (unsigned long)nonce());
    char *colon = strchr(host, ':');
    uint16_t port = tls ? 443 : 80;
    if (colon) { *colon++ = 0; int p = atoi(colon); if (p <= 0 || p > 65535) return -1; port = (uint16_t)p; }

    const papp_if_fs_t *fs = NULL;
    papp_file_t *payload_file = NULL;
    char temp_path[SD_TEMP_PATH_MAX] = {0};
    uint8_t *payload = NULL;
    size_t payload_capacity = upload_size;
    int64_t file_read_us = 0;
    if (target_uses_file()) {
        fs = papp_fs();
        if (!fs || !make_temp_path(temp_path, sizeof(temp_path)) || !(payload_file = fs->open(temp_path, "wb"))) {
            s_upload_error = PAPP_E_IO;
            char msg[96];
            snprintf(msg, sizeof(msg), "%s unavailable for upload test", target_name());
            set_status(ST_ERROR, 0, msg);
            return -1;
        }
    } else if (s_io_target == TARGET_SRAM) {
        payload_capacity = SRAM_TEST_BUFFER_BYTES;
        payload = papp_alloc(payload_capacity, PAPP_MEM_FAST, 16);
        if (!payload) { s_upload_error = PAPP_E_NOMEM; return -1; }
    } else {
        payload = papp_alloc(upload_size, PAPP_MEM_LARGE, 64);
        if (!payload) { s_upload_error = PAPP_E_NOMEM; return -1; }
    }
    static const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const char prefix[] = "content1=";
    uint32_t seed = nonce() | 1u;
    uint8_t generate_buffer[IO_BUFFER_BYTES];
    size_t prepared = 0;
    while (prepared < payload_capacity) {
        size_t chunk = payload_capacity - prepared;
        if (chunk > sizeof(generate_buffer)) chunk = sizeof(generate_buffer);
        for (size_t i = 0; i < chunk; i++) {
            size_t at = prepared + i;
            if (at < sizeof(prefix) - 1) generate_buffer[i] = (uint8_t)prefix[at];
            else {
                seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                generate_buffer[i] = (uint8_t)alphabet[seed % (sizeof(alphabet) - 1)];
            }
        }
        if (payload) memcpy(payload + prepared, generate_buffer, chunk);
        else if (!file_write_all(fs, payload_file, generate_buffer, chunk)) {
            fs->close(payload_file); remove_temp_file(fs, temp_path);
            s_upload_error = PAPP_E_IO;
            return -1;
        }
        prepared += chunk;
    }
    if (payload_file) {
        fs->close(payload_file);
        payload_file = fs->open(temp_path, "rb");
        if (!payload_file) {
            remove_temp_file(fs, temp_path);
            s_upload_error = PAPP_E_IO;
            return -1;
        }
        /* Read the whole small payload before opening the server connection.
         * USB mass storage can stall between reads long enough for some test
         * servers to reset an in-progress POST. Include this read in the
         * measured upload time, then send continuously from PSRAM. */
        payload = papp_alloc(upload_size, PAPP_MEM_LARGE, 64);
        if (!payload) {
            fs->close(payload_file);
            remove_temp_file(fs, temp_path);
            s_upload_error = PAPP_E_NOMEM;
            return -1;
        }
        s_upload_failure_phase = UPLOAD_PHASE_FILE_READ;
        int64_t file_read_start = papp_time_us();
        if (!file_read_exact(fs, payload_file, payload, upload_size)) {
            fs->close(payload_file);
            remove_temp_file(fs, temp_path);
            papp_free(payload);
            payload = NULL;
            s_upload_error = PAPP_E_IO;
            return -1;
        }
        file_read_us = papp_time_us() - file_read_start;
        fs->close(payload_file);
        payload_file = NULL;
        remove_temp_file(fs, temp_path);
    }
    int err = 0, transport_error = 0;
    papp_sock_t *sock;
    s_upload_failure_phase = UPLOAD_PHASE_CONNECT;
    papp_log("speedtest: upload connect server=%s id=%s host=%s port=%u tls=%d\n",
             server->name[0] ? server->name : server->sponsor,
             server->id, host, (unsigned)port, tls);
    if (tls) {
        sock = net->tls_connect(host, port, NULL, &err);
        if (!sock)
            papp_log("speedtest: upload TLS connect failed server=%s id=%s host=%s port=%u error=%d\n",
                     server->name[0] ? server->name : server->sponsor,
                     server->id, host, (unsigned)port, err);
    }
    else {
        papp_addr_t addr = { .family = PAPP_AF_INET };
        err = net->resolve(host, &addr, 8000);
        /* resolve() fills the address fields and clears the structure; set the
         * destination port after resolving or this connects to port zero. */
        if (!err) addr.port = port;
        sock = err ? NULL : net->socket(PAPP_SOCK_TCP, &err);
        if (sock) {
            int connect_result = net->connect(sock, &addr, 8000);
            if (connect_result != PAPP_E_OK) { err = connect_result; net->close(sock); sock = NULL; }
        }
    }
    int64_t payload_start_us = 0;
    int64_t payload_end_us = 0;
    int64_t response_start_us = 0;
    int64_t response_end_us = 0;
    int status = 0;
    size_t bytes_sent = 0;
    uint32_t send_calls = 0, partial_sends = 0, slow_sends = 0;
    uint64_t max_send_us = 0;
    if (sock) {
        int nodelay_result = PAPP_E_UNSUPPORTED;
        if (!tls && net->set_opt) nodelay_result = net->set_opt(sock, PAPP_SO_NODELAY, 1);
        papp_log("speedtest: upload TCP_NODELAY=%d\n", nodelay_result == PAPP_E_OK);
        s_upload_failure_phase = UPLOAD_PHASE_SEND;
        char header[512];
        char host_header[160];
        if (port != 80 && port != 443) snprintf(host_header, sizeof(host_header), "%s:%u", host, port);
        else snprintf(host_header, sizeof(host_header), "%s", host);
        int hn = snprintf(header, sizeof(header),
            "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: PAPP2-Speedtest/1.0\r\n"
            "Accept: */*\r\nConnection: close\r\n"
            "Content-Type: application/x-www-form-urlencoded\r\nCache-Control: no-cache\r\n"
            "Content-Length: %u\r\n\r\n", path, host_header, (unsigned)upload_size);
        int send_result = hn > 0 && (size_t)hn < sizeof(header)
            ? socket_send_all(net, sock, header, (size_t)hn) : PAPP_E_ARG;
        bool sent = send_result == PAPP_E_OK;
        if (!sent) transport_error = send_result;
        if (sent) payload_start_us = papp_time_us();
        size_t offset = 0;
        uint64_t sample_bytes = 0;
        int64_t sample_start = payload_start_us;
        while (sent && offset < upload_size && !cancelled()) {
            size_t remain = upload_size - offset;
            size_t chunk;
            const uint8_t *chunk_data;
            if (payload) {
                chunk = remain > NET_SEND_CHUNK_BYTES ? NET_SEND_CHUNK_BYTES : remain;
                if (s_io_target == TARGET_SRAM) {
                    size_t payload_offset = offset % payload_capacity;
                    size_t until_wrap = payload_capacity - payload_offset;
                    if (chunk > until_wrap) chunk = until_wrap;
                    chunk_data = payload + payload_offset;
                } else {
                    chunk_data = payload + offset;
                }
            } else {
                /* No file-backed target reaches this branch: SD/USB payloads
                 * were staged before connect. Keep this guard for safety. */
                sent = false; transport_error = PAPP_E_IO; break;
            }
            int64_t send_started = papp_time_us();
            int n = net->send(sock, chunk_data, chunk, 10000);
            uint64_t send_elapsed = (uint64_t)(papp_time_us() - send_started);
            send_calls++;
            if (n > 0 && (size_t)n < chunk) partial_sends++;
            if (send_elapsed >= 100000) slow_sends++;
            if (send_elapsed > max_send_us) max_send_us = send_elapsed;
            if (n <= 0) { sent = false; transport_error = n ? n : PAPP_E_RESET; break; }
            offset += (size_t)n;
            bytes_sent = offset;
            sample_bytes += (uint32_t)n;
            int64_t sample_elapsed = papp_time_us() - sample_start;
            if (sample_elapsed >= SPEED_SAMPLE_INTERVAL_US) {
                double rate = (double)sample_bytes * 8.0 / ((double)sample_elapsed / 1000000.0) / 1000000.0;
                s_live_mbps = rate;
                graph_add(ST_UPLOAD, rate);
                sample_bytes = 0;
                sample_start = papp_time_us();
            }
            int progress = 600 + (int)(offset * 380 / upload_size);
            char status_text[64];
            snprintf(status_text, sizeof(status_text), "Upload from %s", target_name());
            set_status(ST_UPLOAD, progress, status_text);
        }
        payload_end_us = papp_time_us();
        if (sample_bytes) {
            int64_t sample_elapsed = papp_time_us() - sample_start;
            if (sample_elapsed > 0) {
                double rate = (double)sample_bytes * 8.0 /
                    ((double)sample_elapsed / 1000000.0) / 1000000.0;
                s_live_mbps = rate;
                graph_add(ST_UPLOAD, rate);
            }
        }
        if (offset == upload_size && !cancelled()) {
            s_upload_failure_phase = UPLOAD_PHASE_RESPONSE;
            set_status(ST_UPLOAD, 990, "Waiting for test server");
            response_start_us = papp_time_us();
            char response[256] = {0};
            size_t used = 0;
            while (used < sizeof(response) - 1 && !strstr(response, "\r\n")) {
                int n = net->recv(sock, response + used, sizeof(response) - 1 - used, 1500);
                if (n <= 0) { if (n < 0) transport_error = n; else transport_error = PAPP_E_RESET; break; }
                used += (size_t)n;
                response[used] = 0;
            }
            if (used && sscanf(response, "HTTP/%*s %d", &status) != 1) status = 0;
            if (used) papp_log("speedtest: upload server response: %.96s\n", response);
            response_end_us = papp_time_us();
        }
        net->close(sock);
    }
    int64_t send_elapsed_us = payload_start_us > 0 && payload_end_us > payload_start_us
        ? payload_end_us - payload_start_us : 0;
    int64_t measured_elapsed_us = send_elapsed_us + file_read_us;
    int64_t response_elapsed_us = response_start_us > 0 && response_end_us >= response_start_us
        ? response_end_us - response_start_us : 0;
    papp_log("speedtest: upload trace target=%s bytes=%u/%u calls=%u partial=%u slow100ms=%u "
             "max_send_ms=%llu send_ms=%lld response_ms=%lld file_read_ms=%lld measured_ms=%lld\n",
             target_name(), (unsigned)bytes_sent, (unsigned)upload_size, (unsigned)send_calls,
             (unsigned)partial_sends, (unsigned)slow_sends,
             (unsigned long long)(max_send_us / 1000),
             (long long)(send_elapsed_us / 1000), (long long)(response_elapsed_us / 1000),
             (long long)(file_read_us / 1000), (long long)(measured_elapsed_us / 1000));
    if (payload_file) fs->close(payload_file);
    remove_temp_file(fs, temp_path);
    if (payload) papp_free(payload);
    if (!sock || status < 200 || status >= 300 || measured_elapsed_us <= 0) {
        s_upload_error = status ? status : (transport_error ? transport_error : (err ? err : PAPP_E_HTTP));
        papp_log("speedtest: upload request failed: phase=%d status=%d transport=%d connect=%d sent=%u/%u file_read_ms=%lld url=%s\n",
                 s_upload_failure_phase, status, transport_error, err,
                 (unsigned)bytes_sent, (unsigned)upload_size,
                 (long long)(file_read_us / 1000), url);
        return -1;
    }
    return (double)upload_size * 8.0 / ((double)measured_elapsed_us / 1000000.0) / 1000000.0;
}

static void format_server_label(const server_t *server)
{
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    short_server_label(server, s_server, sizeof(s_server));
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
}

static int change_server_thread(void *arg)
{
    (void)arg;
    s_cancel = 0;
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    s_test_start_us = 0;
    s_test_end_us = 0;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    const papp_if_net_t *net = papp_net();
    if (!net) { set_status(ST_ERROR, 0, "This launcher has no app networking"); return -1; }
    papp_log("speedtest: server change begin valid=%d count=%d index=%d\n",
             s_selected_valid, s_server_count, s_selected_index);
    set_status(ST_DISCOVER, 0, "Finding available servers");
    int network_result = net->up(15000);
    papp_log("speedtest: server change network ready result=%d\n", network_result);
    if (network_result != PAPP_E_OK) { set_status(ST_ERROR, 0, "No Wi-Fi connection"); return -1; }

    if (s_server_count <= 0) {
        server_t found[SERVER_LIMIT];
        int count = discover_servers(net, found, SERVER_LIMIT);
        papp_log("speedtest: server change discovery count=%d\n", count);
        if (count <= 0) { set_status(ST_ERROR, 0, "Could not find Speedtest servers"); return -1; }
        if (s_result_lock) papp_mutex_lock(s_result_lock);
        memcpy(s_servers, found, (size_t)count * sizeof(found[0]));
        s_server_count = count;
        if (s_result_lock) papp_mutex_unlock(s_result_lock);
    }
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    if (s_server_count <= 0) {
        if (s_result_lock) papp_mutex_unlock(s_result_lock);
        set_status(ST_ERROR, 0, "No servers available");
        return -1;
    }
    int next = s_selected_valid ? (s_selected_index + 1) % s_server_count : 0;
    s_selected_index = next;
    s_selected_server = s_servers[next];
    s_selected_valid = true;
    server_t selected = s_selected_server;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    papp_log("speedtest: server selected index=%d/%d name=%s id=%s url=%s\n",
             next + 1, s_server_count, selected.name, selected.id, selected.url);
    format_server_label(&selected);
    set_status(ST_DONE, 1000, "Server changed; ready to test");
    return 0;
}

static int test_thread(void *arg)
{
    (void)arg;
    s_cancel = 0;
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    s_test_start_us = papp_time_us();
    s_test_end_us = 0;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    s_ping_ms = s_download_mbps = s_upload_mbps = 0;
    s_live_mbps = 0;
    s_download_error = 0;
    s_upload_error = 0;
    graph_reset();
    const papp_if_net_t *net = papp_net();
    if (!net) { set_status(ST_ERROR, 0, "This launcher has no app networking"); return -1; }
    set_status(ST_DISCOVER, 0, "Connecting to Wi-Fi");
    if (net->up(15000) != PAPP_E_OK) { set_status(ST_ERROR, 0, "No Wi-Fi connection"); return -1; }
    if (cancelled()) { set_status(ST_CANCELLED, 0, "Cancelled"); return 0; }

    set_status(ST_DISCOVER, 40, "Discovering nearby Ookla servers");
    server_t server;
    bool selected_valid;
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    selected_valid = s_selected_valid;
    if (selected_valid) server = s_selected_server;
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    double ping = -1;
    for (int retry = 0; retry <= s_retry_count; retry++) {
        if (retry > 0) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Finding server retry %d/%d", retry, s_retry_count);
            set_status(ST_DISCOVER, 40, msg);
            papp_delay_ms(300);
        }
        if (s_local_mode) {
            ping = select_local_server(net, &server);
        } else if (selected_valid) {
            set_status(ST_LATENCY, 160, "Checking selected server");
            ping = latency_probe(net, &server);
            format_server_label(&server);
        } else {
            ping = select_server(net, &server);
        }
        if (ping >= 0 || cancelled() || retry == s_retry_count) break;
    }
    if (cancelled()) { set_status(ST_CANCELLED, 0, "Cancelled"); return 0; }
    if (ping < 0) { set_status(ST_ERROR, 0, "Could not find a Speedtest server"); return -1; }
    s_ping_ms = ping;
    set_network_path(detect_network_path(net));

    set_status(ST_DOWNLOAD, 250, "Measuring download (single stream)");
    s_live_mbps = 0;
    double down = -1;
    for (int retry = 0; retry <= s_retry_count; retry++) {
        s_download_error = 0;
        down = run_download(net, &server);
        if (down >= 0 || cancelled() || retry == s_retry_count ||
            !transient_test_error(s_download_error)) break;
        char msg[64];
        snprintf(msg, sizeof(msg), "Download retry %d/%d", retry + 1, s_retry_count);
        set_status(ST_DOWNLOAD, 250, msg);
        papp_delay_ms(300);
    }
    if (cancelled()) { set_status(ST_CANCELLED, 0, "Cancelled"); return 0; }
    if (down < 0) {
        char msg[96];
        if (s_download_error > 0) snprintf(msg, sizeof(msg), "Download failed (HTTP %d)", s_download_error);
        else if (s_download_error == PAPP_E_IO && target_uses_file())
            snprintf(msg, sizeof(msg), "%s write failed; check free space", target_name());
        else if (s_download_error == PAPP_E_RESET)
            snprintf(msg, sizeof(msg), "Download server reset the connection");
        else if (s_download_error == PAPP_E_NOMEM)
            snprintf(msg, sizeof(msg), s_io_target == TARGET_SRAM
                ? "Not enough internal SRAM for download test" : "Not enough PSRAM for download test");
        else snprintf(msg, sizeof(msg), "Download connection failed (%d)", s_download_error);
        set_status(ST_ERROR, 0, msg);
        return -1;
    }
    s_download_mbps = down;

    set_status(ST_UPLOAD, 600, "Measuring upload (single stream)");
    s_live_mbps = 0;
    double up = -1;
    for (int retry = 0; retry <= s_retry_count; retry++) {
        s_upload_error = 0;
        s_upload_failure_phase = UPLOAD_PHASE_NONE;
        up = run_upload(net, &server);
        if (up >= 0 || cancelled() || retry == s_retry_count ||
            !transient_test_error(s_upload_error)) break;
        char msg[64];
        snprintf(msg, sizeof(msg), "Upload retry %d/%d", retry + 1, s_retry_count);
        set_status(ST_UPLOAD, 600, msg);
        papp_delay_ms(300);
    }
    if (cancelled()) { set_status(ST_CANCELLED, 0, "Cancelled"); return 0; }
    if (up < 0) {
        char msg[96];
        if (s_upload_error > 0) snprintf(msg, sizeof(msg), "Upload failed (HTTP %d)", s_upload_error);
        else if (s_upload_error == PAPP_E_TIMEOUT && s_upload_failure_phase == UPLOAD_PHASE_CONNECT)
            snprintf(msg, sizeof(msg), "Upload timed out connecting to server");
        else if (s_upload_error == PAPP_E_TIMEOUT && s_upload_failure_phase == UPLOAD_PHASE_SEND)
            snprintf(msg, sizeof(msg), "Upload timed out sending data");
        else if (s_upload_error == PAPP_E_TIMEOUT && s_upload_failure_phase == UPLOAD_PHASE_RESPONSE)
            snprintf(msg, sizeof(msg), "Upload timed out waiting for server");
        else if (s_upload_error == PAPP_E_CERT) snprintf(msg, sizeof(msg), "Upload server certificate rejected");
        else if (s_upload_error == PAPP_E_TLS) snprintf(msg, sizeof(msg), "Upload TLS handshake failed");
        else if (s_upload_error == PAPP_E_DNS) snprintf(msg, sizeof(msg), "Upload DNS lookup failed");
        else if (s_upload_error == PAPP_E_REFUSED) snprintf(msg, sizeof(msg), "Upload server refused connection");
        else if (s_upload_error == PAPP_E_IO && target_uses_file())
            snprintf(msg, sizeof(msg), "%s read failed during upload", target_name());
        else if (s_upload_error == PAPP_E_RESET && s_upload_failure_phase == UPLOAD_PHASE_SEND)
            snprintf(msg, sizeof(msg), "Upload connection reset while sending");
        else if (s_upload_error == PAPP_E_RESET && s_upload_failure_phase == UPLOAD_PHASE_RESPONSE)
            snprintf(msg, sizeof(msg), "Upload server reset the connection");
        else if (s_upload_error == PAPP_E_NOMEM)
            snprintf(msg, sizeof(msg), s_io_target == TARGET_SRAM
                ? "Not enough internal SRAM for upload test" : "Not enough PSRAM for upload test");
        else snprintf(msg, sizeof(msg), "Upload network error (%d)", s_upload_error);
        set_status(ST_ERROR, 0, msg);
        return -1;
    }
    s_upload_mbps = up;
    set_status(ST_DONE, 1000, "Test complete - single-stream result");
    papp_log("speedtest: server=%s target=%s ping=%.2fms down=%.3fMbps up=%.3fMbps\n",
             s_server, target_name(), s_ping_ms, s_download_mbps, s_upload_mbps);
    return 0;
}

static void act(int id, int x)
{
    (void)x;
    if (id == UI_ID_CLOSE) { s_quit = true; s_focus_control = FOCUS_CLOSE; }
    else if (id == ACT_START) {
        s_focus_control = FOCUS_START;
        if (!s_worker) {
            if (target_uses_file()) {
                check_file_space();
                if (!s_file_space_known || !s_file_space_enough) return;
            } else if (s_io_target == TARGET_SRAM && !sram_space_enough()) {
                check_sram_space();
                return;
            }
            s_cancel = 0;
            s_worker = papp_thread_create(test_thread, NULL,
                &(papp_thread_cfg_t){ .name = "ookla_test", .stack_size = 32768, .prio = PAPP_PRIO_NORMAL, .core = -1 });
            if (!s_worker) set_status(ST_ERROR, 0, "Could not start the test worker");
        }
    } else if (id == ACT_CHANGE) {
        if (s_local_mode) {
            s_focus_control = FOCUS_MODE;
            set_status(ST_IDLE, 0, "Local server is found automatically when the test starts");
        } else {
            s_focus_control = FOCUS_CHANGE_SERVER;
            if (!s_worker) {
                s_cancel = 0;
                s_worker = papp_thread_create(change_server_thread, NULL,
                    &(papp_thread_cfg_t){ .name = "server_select", .stack_size = 12288, .prio = PAPP_PRIO_NORMAL, .core = -1 });
                if (!s_worker) set_status(ST_ERROR, 0, "Could not start server selection");
            }
        }
    } else if (id == ACT_TOGGLE_SERVER) {
        s_show_server = !s_show_server;
        s_focus_control = FOCUS_SERVER_LABEL;
    } else if (id == ACT_TOGGLE_TARGET) {
        bool running = s_state == ST_DISCOVER || s_state == ST_LATENCY ||
                       s_state == ST_DOWNLOAD || s_state == ST_UPLOAD;
        if (!running && !s_worker) {
            s_io_target = (s_io_target + 1) % 4;
            s_focus_control = FOCUS_TARGET;
            if (target_uses_file()) check_file_space();
            else if (s_io_target == TARGET_SRAM) check_sram_space();
            else set_status(ST_IDLE, 0, "Ready to test");
        }
    } else if (id == ACT_TOGGLE_MODE) {
        bool running = s_state == ST_DISCOVER || s_state == ST_LATENCY ||
                       s_state == ST_DOWNLOAD || s_state == ST_UPLOAD;
        if (!running && !s_worker) {
            s_local_mode = !s_local_mode;
            if (s_result_lock) papp_mutex_lock(s_result_lock);
            s_selected_valid = false;
            snprintf(s_server, sizeof(s_server), "%s", s_local_mode ? "Local server (auto)" : "Auto server");
            if (s_result_lock) papp_mutex_unlock(s_result_lock);
            set_status(ST_IDLE, 0, s_local_mode ? "Local mode: start the Python server on this LAN" : "Ookla mode ready");
            s_focus_control = FOCUS_MODE;
        }
    } else if (id == ACT_TOGGLE_RETRIES) {
        bool running = s_state == ST_DISCOVER || s_state == ST_LATENCY ||
                       s_state == ST_DOWNLOAD || s_state == ST_UPLOAD;
        if (!running && !s_worker) {
            s_retry_count = (s_retry_count + 1) % (RETRY_COUNT_MAX + 1);
            s_focus_control = FOCUS_RETRIES;
            char msg[64];
            snprintf(msg, sizeof(msg), "Retries: %d additional attempts per phase", s_retry_count);
            set_status(ST_IDLE, 0, msg);
        }
    } else if (id == ACT_CANCEL && s_worker) {
        s_cancel = 1;
        if (s_result_lock) papp_mutex_lock(s_result_lock);
        snprintf(s_status, sizeof(s_status), "Cancelling after current request...");
        if (s_result_lock) papp_mutex_unlock(s_result_lock);
    }
}

static void move_focus(uint32_t direction, bool running)
{
    static const int center_x[FOCUS_COUNT] = { 116, 313, 50, 500, 678, 712, 760 };
    static const int center_y[FOCUS_COUNT] = { 444, 444, 398, 444, 444, 400, 32 };
    if (direction != PAPP_BTN_LEFT && direction != PAPP_BTN_RIGHT &&
        direction != PAPP_BTN_UP && direction != PAPP_BTN_DOWN) return;

    int current = s_focus_control;
    int best = -1;
    long best_distance = LONG_MAX;
    for (int candidate = 0; candidate < FOCUS_COUNT; candidate++) {
        if (candidate == current || ((running || s_local_mode) && candidate == FOCUS_CHANGE_SERVER) ||
            (running && (candidate == FOCUS_MODE || candidate == FOCUS_RETRIES || candidate == FOCUS_TARGET))) continue;
        int dx = center_x[candidate] - center_x[current];
        int dy = center_y[candidate] - center_y[current];
        int primary, lateral;
        if (direction == PAPP_BTN_LEFT) { if (dx >= 0) continue; primary = -dx; lateral = dy; }
        else if (direction == PAPP_BTN_RIGHT) { if (dx <= 0) continue; primary = dx; lateral = dy; }
        else if (direction == PAPP_BTN_UP) { if (dy >= 0) continue; primary = -dy; lateral = dx; }
        else { if (dy <= 0) continue; primary = dy; lateral = dx; }

        /* Favor the requested direction while still choosing the nearest
         * target when controls are staggered (for example Server → Close). */
        long distance = (long)primary * primary + 4L * lateral * lateral;
        if (distance < best_distance) { best = candidate; best_distance = distance; }
    }
    if (best >= 0) s_focus_control = best;
}

static void draw_history_graph(int x, int y, int w, int h, const double *samples, unsigned count, uint16_t tint)
{
    ui_fill(x, y, w, h, ui_mix(C_PANEL, C_BG, 96));
    ui_line(x, y + h / 2, x + w, y + h / 2, 1, C_BORDER);
    if (count < 2) return;
    double max_value = 0;
    for (unsigned i = 0; i < count; i++) if (samples[i] > max_value) max_value = samples[i];
    if (max_value < 0.1) max_value = 1.0;
    max_value *= 1.12;
    for (unsigned i = 1; i < count; i++) {
        float x0 = x + (float)(i - 1) * (w - 1) / (float)(count - 1);
        float x1 = x + (float)i * (w - 1) / (float)(count - 1);
        float y0 = y + h - 2 - (float)(samples[i - 1] / max_value) * (h - 4);
        float y1 = y + h - 2 - (float)(samples[i] / max_value) * (h - 4);
        ui_line(x0, y0, x1, y1, 2, ui_mix(C_PANEL, tint, 150));
    }
}

static void draw_stat(int y, const char *label, const char *value, uint16_t tint,
                      const double *samples, unsigned count, bool graph)
{
    int h = graph ? 78 : 58;
    ui_rrect(440, y, 324, h, 14, C_PANEL);
    ui_rrect(440, y, 5, h, 2, tint);
    ui_text_l(ui_small, 460, y + 21, label, C_DIM);
    ui_text_r(ui_med, 744, y + 27, value, C_TEXT);
    if (graph) draw_history_graph(456, y + 38, 292, 34, samples, count, tint);
}

static void draw_gauge(double value, const char *phase, uint16_t tint)
{
    const float cx = 225, cy = 272, radius = 112;
    ui_disc(cx, cy, 129, C_PANEL, 255);
    (void)phase;
    /* A fixed, saturating scale avoids the abrupt needle reset caused by
     * switching linear ranges at 10/25/50 Mbps. The numeric readout remains
     * the exact measured rate; this curve is presentation-only. */
    double ratio = value > 0 ? value / (value + 20.0) : 0.0;
    if (ratio > 0.985) ratio = 0.985;
    for (int i = 0; i < 60; i++) {
        float a = (-135.0f + 270.0f * (float)i / 59.0f) * 0.01745329252f;
        float r0 = (i % 5 == 0) ? radius - 14 : radius - 7;
        uint16_t col = (i <= (int)(59.0 * ratio)) ? tint : C_BORDER;
        ui_line(cx + cosf(a) * r0, cy + sinf(a) * r0,
                cx + cosf(a) * radius, cy + sinf(a) * radius, i % 5 == 0 ? 3 : 1, col);
    }
    float needle = (-135.0f + (float)(270.0 * ratio)) * 0.01745329252f;
    ui_line(cx, cy, cx + cosf(needle) * 78, cy + sinf(needle) * 78, 5, C_TEXT);
    ui_disc(cx, cy, 9, tint, 255);
    char number[24];
    snprintf(number, sizeof(number), value > 0.05 ? "%.1f" : "—", value);
    ui_text_c(ui_med, (int)cx, 306, number, C_TEXT);
    ui_text_c(ui_small, (int)cx, 343, "Mbps", C_DIM);
}

static void draw_progress_dial(int progress, bool completed, bool running)
{
    const float cx = 370, cy = 360;
    const int ticks = 40;
    if (completed) progress = 1000;
    if (!running && !completed && progress < 0) progress = 0;
    if (progress > 1000) progress = 1000;
    if (progress < 0) progress = 0;
    int lit = progress * ticks / 1000;

    ui_disc(cx, cy, 37, C_PANEL, 255);
    for (int i = 0; i < ticks; i++) {
        float a = (-90.0f + 360.0f * (float)i / (float)ticks) * 0.01745329252f;
        float r0 = 29.0f, r1 = 33.0f;
        uint16_t color = i < lit ? C_OUT : C_BORDER;
        ui_line(cx + cosf(a) * r0, cy + sinf(a) * r0,
                cx + cosf(a) * r1, cy + sinf(a) * r1, i < lit ? 3 : 2, color);
    }
    /* Tiny 3x5 lettering keeps the label inside the inset progress ring. */
    static const uint8_t progress_glyphs[8][5] = {
        {6, 5, 6, 4, 4}, /* P */ {6, 5, 6, 5, 5}, /* R */
        {2, 5, 5, 5, 2}, /* O */ {3, 4, 5, 5, 3}, /* G */
        {6, 5, 6, 5, 5}, /* R */ {7, 4, 6, 4, 7}, /* E */
        {3, 4, 2, 1, 6}, /* S */ {3, 4, 2, 1, 6}, /* S */
    };
    int label_x = (int)cx - 15;
    int label_y = (int)cy - 17;
    for (int ch = 0; ch < 8; ch++)
        for (int row = 0; row < 5; row++)
            for (int col = 0; col < 3; col++)
                if (progress_glyphs[ch][row] & (1u << (2 - col)))
                    ui_fill(label_x + ch * 4 + col, label_y + row, 1, 1, C_DIM);
    char value[8];
    snprintf(value, sizeof(value), "%d%%", progress / 10);
    ui_text_c(ui_small, (int)cx, (int)cy + 3, value, C_TEXT);
}

static void draw_outline_arc(float cx, float cy, float radius, float start_deg, float end_deg, uint16_t color)
{
    float prev_x = cx + cosf(start_deg * 0.01745329252f) * radius;
    float prev_y = cy + sinf(start_deg * 0.01745329252f) * radius;
    for (int i = 1; i <= 12; i++) {
        float deg = start_deg + (end_deg - start_deg) * (float)i / 12.0f;
        float x = cx + cosf(deg * 0.01745329252f) * radius;
        float y = cy + sinf(deg * 0.01745329252f) * radius;
        ui_line(prev_x, prev_y, x, y, 2, color);
        prev_x = x;
        prev_y = y;
    }
}

static void draw_round_outline(int x, int y, int w, int h, uint16_t color)
{
    /* Trace the same outer pill geometry as ui_button(), with every arc
     * tangent sharing its endpoint with the adjoining straight segment. */
    float radius = (float)h / 2.0f;
    float left = (float)x, top = (float)y;
    float right = (float)(x + w), bottom = (float)(y + h);
    ui_line(left + radius, top, right - radius, top, 2, color);
    draw_outline_arc(x + w - radius, y + radius, radius, -90, 0, color);
    ui_line(right, top + radius, right, bottom - radius, 2, color);
    draw_outline_arc(x + w - radius, y + h - radius, radius, 0, 90, color);
    ui_line(right - radius, bottom, left + radius, bottom, 2, color);
    draw_outline_arc(x + radius, y + h - radius, radius, 90, 180, color);
    ui_line(left, bottom - radius, left, top + radius, 2, color);
    draw_outline_arc(x + radius, y + radius, radius, 180, 270, color);
    /* Raster line caps can round adjacent float endpoints in opposite
     * directions. Small joins close those sub-pixel seams cleanly. */
    ui_disc(right - radius, top, 1.5f, color, 255);
    ui_disc(right, top + radius, 1.5f, color, 255);
    ui_disc(right, bottom - radius, 1.5f, color, 255);
    ui_disc(right - radius, bottom, 1.5f, color, 255);
    ui_disc(left + radius, bottom, 1.5f, color, 255);
    ui_disc(left, bottom - radius, 1.5f, color, 255);
    ui_disc(left, top + radius, 1.5f, color, 255);
    ui_disc(left + radius, top, 1.5f, color, 255);
}

static void draw_close_outline(uint16_t color)
{
    float previous_x = 760 + 27;
    float previous_y = 32;
    for (int i = 1; i <= 32; i++) {
        float angle = (float)i * (6.28318530718f / 32.0f);
        float x = 760 + cosf(angle) * 27;
        float y = 32 + sinf(angle) * 27;
        ui_line(previous_x, previous_y, x, y, 2, color);
        previous_x = x;
        previous_y = y;
    }
}

static void ui_button_compact(int x, int y, int w, int h, const char *label, uint16_t bg, int id)
{
    ui_rrect(x, y, w, h, h / 2, bg);
    ui_text_c(ui_small, x + w / 2, y + h / 2, label, C_TEXT);
    ui_hit(x, y, w, h, id, UI_TAP);
}

static void ui_text_scroll(const ui_font_t *font, int x, int top, const char *text,
                           uint16_t color, int x_max, int64_t now_us)
{
    if (!text || !text[0] || x_max <= x) return;
    int text_width = ui_text_w(font, text);
    int visible_width = x_max - x;
    if (text_width <= visible_width) {
        ui_text_n(font, x, top, text, (int)strlen(text), color, x_max);
        return;
    }

    const int gap = 32;
    int cycle_width = text_width + gap;
    int offset = (int)(((now_us / 1000) * 30 / 1000) % cycle_width);
    if (offset >= text_width) {
        ui_text_n(font, x + cycle_width - offset, top, text, (int)strlen(text), color, x_max);
        return;
    }

    int start = 0;
    int boundary = 0;
    while (text[start]) {
        char glyph[2] = { text[start], '\0' };
        int glyph_width = ui_text_w(font, glyph);
        if (boundary + glyph_width > offset) break;
        boundary += glyph_width;
        start++;
    }
    ui_text_n(font, x, top, text + start, (int)strlen(text + start), color, x_max);
    int next_x = x + text_width - boundary + gap;
    ui_text_n(font, next_x, top, text, (int)strlen(text), color, x_max);
}

static void draw_screen(void)
{
    if (!s_surface) return;
    result_t r;
    double download_history[SPEED_SAMPLES], upload_history[SPEED_SAMPLES];
    unsigned download_samples, upload_samples;
    if (s_result_lock) papp_mutex_lock(s_result_lock);
    r = (result_t){ .state = s_state, .progress = s_progress, .started_us = s_test_start_us,
                    .ended_us = s_test_end_us,
                    .ping_ms = s_ping_ms,
                    .download_mbps = s_download_mbps, .upload_mbps = s_upload_mbps };
    snprintf(r.server, sizeof(r.server), "%s", s_server);
    snprintf(r.network, sizeof(r.network), "%s", s_network_path);
    snprintf(r.status, sizeof(r.status), "%s", s_status);
    download_samples = s_download_samples;
    upload_samples = s_upload_samples;
    memcpy(download_history, s_download_history, download_samples * sizeof(double));
    memcpy(upload_history, s_upload_history, upload_samples * sizeof(double));
    if (s_result_lock) papp_mutex_unlock(s_result_lock);
    double live = s_live_mbps;
    int64_t now_us = papp_time_us();
    if (s_dial_test_start_us != r.started_us) {
        s_dial_test_start_us = r.started_us;
        s_dial_mbps = 0;
        s_dial_last_us = now_us;
    }
    int64_t frame_us = s_dial_last_us > 0 ? now_us - s_dial_last_us : 30000;
    if (frame_us < 0) frame_us = 0;
    if (frame_us > 200000) frame_us = 200000;
    double dial_alpha = (double)frame_us / (120000.0 + (double)frame_us);
    s_dial_mbps += (live - s_dial_mbps) * dial_alpha;
    s_dial_last_us = now_us;

    ui_begin(s_surface);
    ui_text_l(ui_large, 36, 48, "Network Speedtest", C_TEXT);
    ui_disc(760, 32, 22, ui_pressed_color(UI_ID_CLOSE, C_RAISED), 255);
    ui_line(752, 24, 768, 40, 3, C_TEXT);
    ui_line(768, 24, 752, 40, 3, C_TEXT);
    ui_hit(728, 0, 72, 64, UI_ID_CLOSE, UI_TAP);
    ui_text_l(ui_small, 38, 92, s_local_mode ? "Local LAN diagnostic - one connection per direction" :
              "Ookla-compatible server - one connection per direction", C_DIM);
    ui_text_r(ui_small, 764, 92, r.network, C_IN);
    ui_text_scroll(ui_small, 38, ui_line_top(ui_small, 120), r.status,
                   r.state == ST_ERROR ? C_RED : C_IN, 420, now_us);
    bool running = r.state == ST_DISCOVER || r.state == ST_LATENCY || r.state == ST_DOWNLOAD || r.state == ST_UPLOAD;
    int64_t elapsed_end_us = r.ended_us > 0 ? r.ended_us : papp_time_us();
    uint64_t elapsed_sec = r.started_us > 0 && elapsed_end_us > r.started_us
        ? (uint64_t)(elapsed_end_us - r.started_us) / 1000000u : 0;
    char elapsed_label[24];
    if (r.started_us > 0) {
        snprintf(elapsed_label, sizeof(elapsed_label), "%llu:%02llu elapsed",
                 (unsigned long long)(elapsed_sec / 60),
                 (unsigned long long)(elapsed_sec % 60));
    } else {
        snprintf(elapsed_label, sizeof(elapsed_label), "Ready");
    }
    ui_text_r(ui_small, 764, 120, elapsed_label, C_DIM);

    char value[32];
    snprintf(value, sizeof(value), r.ping_ms > 0 ? "%.0f ms" : "—", r.ping_ms);
    draw_gauge(s_dial_mbps,
               r.state == ST_DOWNLOAD ? "DOWNLOAD" : r.state == ST_UPLOAD ? "UPLOAD" : "LIVE SPEED", r.state == ST_UPLOAD ? C_GREEN : C_OUT);
    draw_progress_dial(r.progress, r.state == ST_DONE && r.started_us > 0, running);
    draw_stat(145, "Latency", value, C_ORANGE, NULL, 0, false);
    snprintf(value, sizeof(value), r.download_mbps > 0 ? "%.1f Mbps" : "—", r.download_mbps);
    draw_stat(207, "Download", value, C_OUT, download_history, download_samples, true);
    snprintf(value, sizeof(value), r.upload_mbps > 0 ? "%.1f Mbps" : "—", r.upload_mbps);
    draw_stat(291, "Upload", value, C_GREEN, upload_history, upload_samples, true);
    const char *server_label = s_show_server
        ? (r.server[0] ? r.server : "Auto server") : "Server hidden";
    ui_text_scroll(ui_small, 440, ui_line_top(ui_small, 401), server_label,
                   C_DIM, 648, now_us);
    ui_button(660, 382, 104, 36, s_show_server ? "Hide" : "Show", C_RAISED, ACT_TOGGLE_SERVER);

    if (!running) ui_button(28, 420, 177, 48, "Start Test", C_BLUE, ACT_START);
    else ui_button(28, 420, 177, 48, "Cancel", C_RED, ACT_CANCEL);
    char target_label[32];
    snprintf(target_label, sizeof(target_label), "I/O: %s",
             s_io_target == TARGET_USB ? "USB drive" : s_io_target == TARGET_SD ? "SD card" : target_name());
    ui_button_compact(218, 420, 190, 48, target_label, running ? C_PANEL : C_RAISED, ACT_TOGGLE_TARGET);
    char retry_label[24];
    snprintf(retry_label, sizeof(retry_label), "Retry: %d", s_retry_count);
    ui_button_compact(8, 382, 84, 30, retry_label, running ? C_PANEL : C_RAISED, ACT_TOGGLE_RETRIES);
    ui_button_compact(421, 420, 157, 48, s_local_mode ? "Mode: Local" : "Mode: Ookla",
                      running ? C_PANEL : C_RAISED, ACT_TOGGLE_MODE);
    if (!s_local_mode)
        ui_button_compact(591, 420, 173, 48, "Change Server",
                          running ? C_PANEL : C_RAISED, ACT_CHANGE);
    if (s_focus_control == FOCUS_CLOSE) {
        draw_close_outline(C_ORANGE);
    } else if (running && s_focus_control == FOCUS_START) {
        /* White stays distinct against the red Cancel button. */
        draw_round_outline(28, 420, 177, 48, C_TEXT);
    } else if (!running && s_focus_control == FOCUS_START) {
        draw_round_outline(28, 420, 177, 48, C_ORANGE);
    } else if (!running && s_focus_control == FOCUS_TARGET) {
        draw_round_outline(218, 420, 190, 48, C_ORANGE);
    } else if (!running && s_focus_control == FOCUS_RETRIES) {
        draw_round_outline(8, 382, 84, 30, C_ORANGE);
    } else if (!running && s_focus_control == FOCUS_MODE) {
        draw_round_outline(421, 420, 157, 48, C_ORANGE);
    } else if (!running && s_focus_control == FOCUS_CHANGE_SERVER) {
        draw_round_outline(591, 420, 173, 48, C_ORANGE);
    } else if (s_focus_control == FOCUS_SERVER_LABEL) {
        draw_round_outline(660, 382, 104, 36, C_ORANGE);
    }
    ui_end(s_surface);
}

int main(int argc, char **argv)
{
    bool autotest = false;
    bool autotest_local_usb = false;
    bool autotest_local_psram = false;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--autotest") == 0) autotest = true;
        else if (strcmp(argv[i], "--autotest-local-usb") == 0) {
            autotest = true;
            autotest_local_usb = true;
        } else if (strcmp(argv[i], "--autotest-local-psram") == 0) {
            autotest = true;
            autotest_local_psram = true;
        }
    }
    if (autotest_local_usb || autotest_local_psram) {
        s_local_mode = true;
        s_io_target = autotest_local_usb ? TARGET_USB : TARGET_PSRAM;
        snprintf(s_server, sizeof(s_server), "Local server (auto)");
    }
    s_result_lock = papp_mutex_create(false);
    s_surface = ui_open();
    if (!s_surface) { papp_ui_message("Speedtest", "This app needs a display."); return 1; }
    const papp_if_net_t *net = papp_net();
    uint64_t next_network_check = 0;
    papp_input_flush();
    papp_gamepad_t pad = { 0 };
    if (papp_input_gamepad(0, &pad)) s_prev_pad_buttons = pad.buttons;
    ui_touch_reset();
    if (autotest) act(ACT_START, 0);
    while (!papp_exit_requested() && !s_quit) {
        uint64_t now = papp_time_us();
        if (now >= next_network_check) {
            set_network_path(detect_network_path(net));
            next_network_check = now + 1000000;
        }
        ui_touch(s_surface, act);
        uint32_t buttons = papp_input_gamepad(0, &pad) ? pad.buttons : 0;
        uint32_t pressed = buttons & ~s_prev_pad_buttons;
        s_prev_pad_buttons = buttons;
        bool running = s_state == ST_DISCOVER || s_state == ST_LATENCY || s_state == ST_DOWNLOAD || s_state == ST_UPLOAD;
        if (pressed & PAPP_BTN_LEFT) move_focus(PAPP_BTN_LEFT, running);
        else if (pressed & PAPP_BTN_RIGHT) move_focus(PAPP_BTN_RIGHT, running);
        else if (pressed & PAPP_BTN_UP) move_focus(PAPP_BTN_UP, running);
        else if (pressed & PAPP_BTN_DOWN) move_focus(PAPP_BTN_DOWN, running);
        if (pressed & PAPP_BTN_A) {
            if (s_focus_control == FOCUS_CLOSE) act(UI_ID_CLOSE, 0);
            else if (s_focus_control == FOCUS_START) act(running ? ACT_CANCEL : ACT_START, 0);
            else if (s_focus_control == FOCUS_TARGET && !running) act(ACT_TOGGLE_TARGET, 0);
            else if (s_focus_control == FOCUS_RETRIES && !running) act(ACT_TOGGLE_RETRIES, 0);
            else if (s_focus_control == FOCUS_MODE && !running) act(ACT_TOGGLE_MODE, 0);
            else if (s_focus_control == FOCUS_CHANGE_SERVER && !running) act(ACT_CHANGE, 0);
            else if (s_focus_control == FOCUS_SERVER_LABEL) act(ACT_TOGGLE_SERVER, 0);
        }
        if (pressed & PAPP_BTN_B) act(ACT_CANCEL, 0);
        if (pressed & PAPP_BTN_X) s_quit = true;
        if (pressed & PAPP_BTN_Y) act(ACT_CHANGE, 0);
        bool enter = papp_input_key_down(0x28);  /* HID Enter */
        if (enter && !s_prev_enter) {
            if (s_focus_control == FOCUS_CLOSE) act(UI_ID_CLOSE, 0);
            else if (s_focus_control == FOCUS_START) act(running ? ACT_CANCEL : ACT_START, 0);
            else if (s_focus_control == FOCUS_TARGET && !running) act(ACT_TOGGLE_TARGET, 0);
            else if (s_focus_control == FOCUS_RETRIES && !running) act(ACT_TOGGLE_RETRIES, 0);
            else if (s_focus_control == FOCUS_MODE && !running) act(ACT_TOGGLE_MODE, 0);
            else if (s_focus_control == FOCUS_CHANGE_SERVER && !running) act(ACT_CHANGE, 0);
            else if (s_focus_control == FOCUS_SERVER_LABEL) act(ACT_TOGGLE_SERVER, 0);
        }
        s_prev_enter = enter;
        if (s_worker && (s_state == ST_DONE || s_state == ST_ERROR || s_state == ST_CANCELLED)) {
            papp_thread_join(s_worker, PAPP_WAIT_FOREVER, NULL);
            s_worker = NULL;
        }
        draw_screen();
        papp_delay_ms(30);
    }
    s_cancel = 1;
    if (s_worker) papp_thread_join(s_worker, PAPP_WAIT_FOREVER, NULL);
    if (s_result_lock) papp_mutex_destroy(s_result_lock);
    if (s_surface) papp_disp_surface_destroy(s_surface);
    return 0;
}
