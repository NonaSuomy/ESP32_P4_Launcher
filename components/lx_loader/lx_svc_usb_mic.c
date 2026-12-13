/* UAC1 mono PCM capture for the PAPP microphone service.
 *
 * Capture runs from open to close without the app: lx_svc_usbh_iso_start keeps several
 * isochronous transfers queued on the mic's endpoint (USB audio is not resent, so a frame
 * with nothing queued is lost), and each packet goes into a ring here as it arrives, on the
 * lx_usbh task. read() only takes from the ring. When the app reads too slowly the oldest
 * samples are dropped and counted. */
#include "lx_services.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define UAC_MAX_DEVICES       8
#define UAC_MAX_CONFIG        1024
#define UAC_PACKET_COUNT      8          /* packets (1 ms each) per transfer */
#define UAC_MAX_PACKET_BYTES  1023
#define UAC_SAMPLE_QUEUE      16384      /* ring: 341 ms at 48 kHz */

static const char *TAG = "lx_usb_mic";

typedef struct {
    bool valid;
    bool sample_rate_control;
    uint8_t address;
    uint8_t interface_number;
    uint8_t alternate_setting;
    uint8_t endpoint;
    uint16_t max_packet;
    uint32_t rate;
} uac_candidate_t;

typedef struct {
    bool audio_stream;
    bool pcm;
    bool format;
    uint8_t interface_number;
    uint8_t alternate_setting;
    uint8_t endpoint;
    uint8_t endpoint_interval;
    uint16_t max_packet;
    uint32_t rate;
    bool sample_rate_control;
} uac_alt_t;

static uac_candidate_t s_candidate;
static uint32_t s_probe_generation;
static bool s_probe_valid;
static papp_usb_dev_t *s_device;
static uint32_t s_active_rate;
static uint32_t s_gain_q16;
static int16_t *s_samples;               /* ring, PSRAM */
static size_t s_head;
static size_t s_queued;
static uint32_t s_dropped;               /* samples lost to a full ring */
static volatile bool s_ended;            /* the stream stopped by itself (unplug, error) */
static SemaphoreHandle_t s_ring_mx;      /* s_samples, s_head, s_queued, s_dropped */
static SemaphoreHandle_t s_data;         /* given when samples arrive */

static bool mic_buffers_alloc(void)
{
    if (!s_ring_mx) s_ring_mx = xSemaphoreCreateMutex();
    if (!s_data) s_data = xSemaphoreCreateBinary();
    if (!s_samples)
        s_samples = heap_caps_malloc(sizeof(*s_samples) * UAC_SAMPLE_QUEUE,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return s_samples && s_ring_mx && s_data;
}

static void mic_buffers_free(void)
{
    heap_caps_free(s_samples);
    s_samples = NULL;
}

static const papp_if_usbh_t *usbh(void)
{
    const papp_if_usbh_t *api = &lx_if_usbh;
    const size_t needed = offsetof(papp_if_usbh_t, transfer_iso) + sizeof(api->transfer_iso);
    return api->hdr.version >= 3 && api->hdr.size >= needed && api->list && api->open &&
           api->close && api->config_descriptor && api->claim && api->control &&
           api->claim_endpoint && api->transfer_iso ? api : NULL;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static uint32_t choose_rate(const uint8_t *descriptor, uint8_t length)
{
    if (length < 8) return 0;
    const uint8_t count = descriptor[7];
    if (count == 0) {
        if (length < 14) return 0;
        const uint32_t minimum = le24(descriptor + 8);
        const uint32_t maximum = le24(descriptor + 11);
        if (minimum > maximum) return 0;
        if (minimum <= 48000 && maximum >= 48000) return 48000;
        if (minimum <= 44100 && maximum >= 44100) return 44100;
        return maximum <= 48000 ? maximum : 0;
    }
    if ((size_t)length < 8u + (size_t)count * 3u) return 0;
    const uint32_t preferred[] = {48000, 44100, 22050, 16000, 11025, 8000};
    for (size_t p = 0; p < sizeof(preferred) / sizeof(preferred[0]); ++p)
        for (uint8_t i = 0; i < count; ++i)
            if (le24(descriptor + 8u + (size_t)i * 3u) == preferred[p]) return preferred[p];
    for (uint8_t i = 0; i < count; ++i) {
        const uint32_t rate = le24(descriptor + 8u + (size_t)i * 3u);
        if (rate > 0 && rate <= 48000) return rate;
    }
    return 0;
}

static void finish_alt(const uac_alt_t *alt, uac_candidate_t *found)
{
    if (found->valid || !alt->audio_stream || !alt->pcm || !alt->format ||
        !alt->endpoint || alt->endpoint_interval != 1 || !alt->rate || !alt->max_packet)
        return;
    const uint32_t max_samples = (alt->rate + 999u) / 1000u;
    if ((uint64_t)max_samples * sizeof(int16_t) > alt->max_packet) return;
    found->valid = true;
    found->sample_rate_control = alt->sample_rate_control;
    found->interface_number = alt->interface_number;
    found->alternate_setting = alt->alternate_setting;
    found->endpoint = alt->endpoint;
    found->max_packet = alt->max_packet;
    found->rate = alt->rate;
}

static bool parse_config(const uint8_t *data, size_t length, uac_candidate_t *found)
{
    uac_alt_t alt = {0};
    for (size_t offset = 0; offset + 2 <= length;) {
        const uint8_t size = data[offset];
        const uint8_t type = data[offset + 1];
        if (size < 2 || offset + size > length) break;
        const uint8_t *d = data + offset;
        if (type == 4 && size >= 9) {
            finish_alt(&alt, found);
            memset(&alt, 0, sizeof(alt));
            alt.interface_number = d[2];
            alt.alternate_setting = d[3];
            alt.audio_stream = d[5] == 1 && d[6] == 2 && d[3] != 0;
        } else if (type == 0x24 && size >= 3 && alt.audio_stream) {
            if (d[2] == 1 && size >= 7) { /* AS_GENERAL: PCM format tag */
                alt.pcm = le16(d + 5) == 1;
            } else if (d[2] == 2 && size >= 8 && d[3] == 1) { /* FORMAT_TYPE_I */
                alt.format = d[4] == 1 && d[5] == 2 && d[6] == 16;
                alt.rate = alt.format ? choose_rate(d, size) : 0;
            }
        } else if (type == 5 && size >= 7 && alt.audio_stream && alt.pcm && alt.format) {
            const uint8_t endpoint = d[2];
            if ((endpoint & 0x80) && (d[3] & 3u) == 1u) {
                alt.endpoint = endpoint;
                alt.max_packet = le16(d + 4) & 0x07ffu;
                alt.endpoint_interval = d[6];
            }
        } else if (type == 0x25 && size >= 4 && d[2] == 1 && alt.endpoint) {
            alt.sample_rate_control = (d[3] & 0x01u) != 0;
        }
        offset += size;
    }
    finish_alt(&alt, found);
    return found->valid;
}

static void probe_usb_mic(void)
{
    const papp_if_usbh_t *api = usbh();
    if (!api || !api->generation) {
        memset(&s_candidate, 0, sizeof(s_candidate));
        s_probe_valid = false;
        return;
    }
    const uint32_t generation = api->generation();
    if (s_probe_valid && generation == s_probe_generation) return;
    memset(&s_candidate, 0, sizeof(s_candidate));
    s_probe_generation = generation;
    s_probe_valid = true;

    papp_usb_info_t *devices = heap_caps_calloc(UAC_MAX_DEVICES, sizeof(*devices),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *descriptor = heap_caps_malloc(UAC_MAX_CONFIG, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!devices || !descriptor) {
        heap_caps_free(devices);
        heap_caps_free(descriptor);
        s_probe_valid = false;
        return;
    }
    int count = api->list(devices, UAC_MAX_DEVICES);
    if (count < 0) count = 0;
    if (count > UAC_MAX_DEVICES) count = UAC_MAX_DEVICES;
    for (int i = 0; i < count; ++i) {
        int error = 0;
        papp_usb_dev_t *device = api->open(devices[i].addr, &error);
        if (!device) continue;
        const int length = api->config_descriptor(device, descriptor, UAC_MAX_CONFIG);
        uac_candidate_t found = {0};
        if (length > 0 && length <= UAC_MAX_CONFIG &&
            parse_config(descriptor, (size_t)length, &found)) {
            found.address = devices[i].addr;
            s_candidate = found;
            ESP_LOGI(TAG, "found USB Audio Class 1 microphone %04x:%04x, mono PCM at %lu Hz",
                     devices[i].vid, devices[i].pid, (unsigned long)found.rate);
            api->close(device);
            break;
        }
        api->close(device);
    }
    heap_caps_free(descriptor);
    heap_caps_free(devices);
}

static void on_packet(void *ctx, const uint8_t *data, size_t bytes);

static uint32_t gain_q16(int gain_db)
{
    uint64_t gain = 65536;
    if (gain_db < 0) gain_db = 0;
    if (gain_db > 42) gain_db = 42;
    for (int i = 0; i < gain_db; ++i) gain = (gain * 73533u + 32768u) >> 16;
    return gain > UINT32_MAX ? UINT32_MAX : (uint32_t)gain;
}

bool lx_svc_usb_mic_open(int gain_db, uint32_t *rate)
{
    probe_usb_mic();
    const papp_if_usbh_t *api = usbh();
    if (rate) *rate = 0;
    if (!api || !s_candidate.valid || s_device || !mic_buffers_alloc()) return false;
    int error = 0;
    papp_usb_dev_t *device = api->open(s_candidate.address, &error);
    if (!device) {
        mic_buffers_free();
        return false;
    }
    if (api->claim_endpoint(device, s_candidate.interface_number, s_candidate.alternate_setting, s_candidate.endpoint) < 0) {
        api->close(device);
        mic_buffers_free();
        return false;
    }
    /* Claiming the host endpoint does not change the UAC streaming alternate setting. */
    int result = api->control(device, 0x01, 0x0B, s_candidate.alternate_setting,
                              s_candidate.interface_number, NULL, 0, 100);
    if (result < 0) {
        ESP_LOGW(TAG, "USB microphone could not select streaming alt %u (%d)",
                 s_candidate.alternate_setting, result);
        api->close(device);
        mic_buffers_free();
        return false;
    }
    if (s_candidate.sample_rate_control) {
        uint8_t sample_rate[3] = {
            (uint8_t)s_candidate.rate,
            (uint8_t)(s_candidate.rate >> 8),
            (uint8_t)(s_candidate.rate >> 16),
        };
        result = api->control(device, 0x22, 0x01, 0x0100,
                              s_candidate.endpoint, sample_rate,
                              sizeof(sample_rate), 100);
        if (result < 0) {
            ESP_LOGW(TAG, "USB microphone rejected %lu Hz sample rate (%d)",
                     (unsigned long)s_candidate.rate, result);
            api->control(device, 0x01, 0x0B, 0, s_candidate.interface_number,
                         NULL, 0, 100);
            api->close(device);
            mic_buffers_free();
            return false;
        }
    }
    s_active_rate = s_candidate.rate;
    s_gain_q16 = gain_q16(gain_db);
    s_head = 0;
    s_queued = 0;
    s_dropped = 0;
    s_ended = false;
    xSemaphoreTake(s_data, 0);
    uint16_t packet_bytes = s_candidate.max_packet;
    if (packet_bytes > UAC_MAX_PACKET_BYTES) packet_bytes = UAC_MAX_PACKET_BYTES;
    if (!lx_svc_usbh_iso_start(device, s_candidate.endpoint, packet_bytes, UAC_PACKET_COUNT,
                               on_packet, NULL)) {
        ESP_LOGW(TAG, "USB microphone stream could not start");
        api->control(device, 0x01, 0x0B, 0, s_candidate.interface_number, NULL, 0, 100);
        api->close(device);
        mic_buffers_free();
        s_active_rate = 0;
        return false;
    }
    s_device = device;
    if (rate) *rate = s_active_rate;
    ESP_LOGI(TAG, "USB microphone capture started at %lu Hz", (unsigned long)s_active_rate);
    return true;
}

static int16_t apply_gain(int16_t sample)
{
    int64_t value = ((int64_t)sample * s_gain_q16) >> 16;
    if (value > INT16_MAX) value = INT16_MAX;
    if (value < INT16_MIN) value = INT16_MIN;
    return (int16_t)value;
}

/* lx_usbh task: one packet of 16-bit mono PCM (or NULL: the stream ended) */
static void on_packet(void *ctx, const uint8_t *data, size_t bytes)
{
    (void)ctx;
    if (!data) {
        s_ended = true;
        ESP_LOGW(TAG, "USB microphone stream stopped");
        xSemaphoreGive(s_data);
        return;
    }
    const size_t n = bytes / sizeof(int16_t);
    xSemaphoreTake(s_ring_mx, portMAX_DELAY);
    if (s_samples) {
        if (n > UAC_SAMPLE_QUEUE - s_queued) {               /* full: drop the oldest */
            const size_t drop = n - (UAC_SAMPLE_QUEUE - s_queued);
            s_head = (s_head + drop) % UAC_SAMPLE_QUEUE;
            s_queued -= drop;
            s_dropped += (uint32_t)drop;
        }
        size_t tail = (s_head + s_queued) % UAC_SAMPLE_QUEUE;
        for (size_t i = 0; i < n; ++i) {
            int16_t sample;
            memcpy(&sample, data + i * sizeof(sample), sizeof(sample));
            s_samples[tail] = apply_gain(sample);
            tail = tail + 1 == UAC_SAMPLE_QUEUE ? 0 : tail + 1;
        }
        s_queued += n;
    }
    xSemaphoreGive(s_ring_mx);
    xSemaphoreGive(s_data);
}

size_t lx_svc_usb_mic_read(int16_t *mono, size_t frames, uint32_t timeout_ms)
{
    if (!s_device || !mono || !frames) return 0;
    if (frames > UAC_SAMPLE_QUEUE) frames = UAC_SAMPLE_QUEUE;
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        xSemaphoreTake(s_ring_mx, portMAX_DELAY);
        const size_t have = s_queued;
        xSemaphoreGive(s_ring_mx);
        if (have >= frames || s_ended || lx_svc_exit_flag) break;
        const int64_t remaining_us = deadline - esp_timer_get_time();
        if (remaining_us <= 0) break;
        uint32_t slice_ms = (uint32_t)((remaining_us + 999) / 1000);
        if (slice_ms > 50) slice_ms = 50;
        xSemaphoreTake(s_data, pdMS_TO_TICKS(slice_ms ? slice_ms : 1));
    }
    xSemaphoreTake(s_ring_mx, portMAX_DELAY);
    const size_t count = s_queued < frames ? s_queued : frames;
    for (size_t i = 0; i < count; ++i) {
        mono[i] = s_samples[s_head];
        s_head = s_head + 1 == UAC_SAMPLE_QUEUE ? 0 : s_head + 1;
    }
    s_queued -= count;
    xSemaphoreGive(s_ring_mx);
    return count;
}

void lx_svc_usb_mic_close(void)
{
    if (s_device) {
        const papp_if_usbh_t *api = usbh();
        lx_svc_usbh_iso_stop(s_device);                   /* (close() also stops it if this fails) */
        if (s_dropped)
            ESP_LOGW(TAG, "USB microphone: %lu samples dropped (the app read too slowly)",
                     (unsigned long)s_dropped);
        if (api) {
            /* Return the stream interface to its idle alt before releasing the device. */
            api->control(s_device, 0x01, 0x0B, 0, s_candidate.interface_number,
                         NULL, 0, 100);
            api->close(s_device);
        }
    }
    s_device = NULL;
    s_active_rate = 0;
    if (s_ring_mx) xSemaphoreTake(s_ring_mx, portMAX_DELAY);
    s_head = 0;
    s_queued = 0;
    mic_buffers_free();
    if (s_ring_mx) xSemaphoreGive(s_ring_mx);
}
