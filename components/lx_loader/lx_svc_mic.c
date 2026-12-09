/* On-demand microphone capture for PAPP2 apps. */
#include "lx_services.h"
#include "bsp.h"

struct papp_mic_stream {
    uint32_t rate;
    uint32_t magic;
    uint8_t source; /* 1 = board input, 2 = USB Audio Class input */
};

#define MIC_STREAM_MAGIC 0x4d494352u
static struct papp_mic_stream s_stream;
static volatile bool s_owned;
static bool mic_available(void);

static bool board_mic_available(void)
{
    const bsp_info_t *info = bsp_info();
    return info && (info->caps & BSP_CAP_MIC) && bsp_audio_in_rate() > 0;
}

static bool mic_claim(void)
{
    return !lx_svc_exit_flag && !__atomic_test_and_set(&s_owned, __ATOMIC_ACQUIRE);
}

/* Camera recording and direct PAPP capture share the same BSP RX channel. */
bool lx_svc_mic_claim(void)
{
    return !lx_svc_exit_flag && board_mic_available() &&
           !__atomic_test_and_set(&s_owned, __ATOMIC_ACQUIRE);
}

void lx_svc_mic_release(void)
{
    __atomic_clear(&s_owned, __ATOMIC_RELEASE);
}

static bool mic_available(void)
{
    return board_mic_available() || lx_svc_usb_mic_available(NULL);
}

static uint32_t mic_sample_rate(void)
{
    uint32_t usb_rate = 0;
    if (lx_svc_usb_mic_available(&usb_rate) && usb_rate != 0) return usb_rate;
    int rate = board_mic_available() ? bsp_audio_in_rate() : 0;
    return rate > 0 ? (uint32_t)rate : 0;
}

static papp_mic_stream_t *mic_open(int gain_db)
{
    if (gain_db < 0 || gain_db > 42) return NULL;
    SVC_ENTER();
    if (!mic_claim()) {
        SVC_LEAVE();
        return NULL;
    }
    uint32_t usb_rate = 0;
    if (lx_svc_usb_mic_available(&usb_rate) &&
        lx_svc_usb_mic_open(gain_db, &usb_rate)) {
        s_stream.rate = usb_rate;
        s_stream.source = 2;
        s_stream.magic = MIC_STREAM_MAGIC;
        SVC_LEAVE();
        return &s_stream;
    }
    esp_err_t err = board_mic_available() ? bsp_audio_in_start() : ESP_ERR_NOT_SUPPORTED;
    if (err == ESP_OK) {
        bsp_audio_in_gain(gain_db);
        s_stream.rate = (uint32_t)bsp_audio_in_rate();
        s_stream.source = 1;
        s_stream.magic = MIC_STREAM_MAGIC;
    }
    SVC_LEAVE();
    if (err != ESP_OK) {
        lx_svc_mic_release();
        return NULL;
    }
    return &s_stream;
}

static size_t mic_read(papp_mic_stream_t *stream, int16_t *mono, size_t frames,
                       uint32_t timeout_ms)
{
    if (stream != &s_stream || s_stream.magic != MIC_STREAM_MAGIC || !mono || !frames ||
        lx_svc_exit_flag) return 0;
    if (frames > SIZE_MAX / sizeof(*mono)) return 0;
    if (timeout_ms > 50) timeout_ms = 50; /* HOME must never wait behind an unbounded device read. */
    SVC_ENTER();
    size_t got = 0;
    if (!lx_svc_exit_flag) {
        got = stream->source == 2
            ? lx_svc_usb_mic_read(mono, frames, timeout_ms)
            : stream->source == 1 ? bsp_audio_in_read(mono, frames, timeout_ms) : 0;
    }
    SVC_LEAVE();
    return got <= frames ? got : frames;
}

static void mic_close(papp_mic_stream_t *stream)
{
    if (stream != &s_stream || s_stream.magic != MIC_STREAM_MAGIC) return;
    SVC_ENTER();
    if (stream->source == 2) lx_svc_usb_mic_close();
    else if (stream->source == 1) bsp_audio_in_stop();
    s_stream.magic = 0;
    s_stream.rate = 0;
    s_stream.source = 0;
    SVC_LEAVE();
    lx_svc_mic_release();
}

void lx_svc_mic_end_run(void)
{
    if (!__atomic_load_n(&s_owned, __ATOMIC_ACQUIRE)) return;
    if (s_stream.source == 2) lx_svc_usb_mic_close();
    else if (s_stream.source == 1) bsp_audio_in_stop();
    s_stream.magic = 0;
    s_stream.rate = 0;
    s_stream.source = 0;
    lx_svc_mic_release();
}

const papp_if_micr_t lx_if_micr = {
    .hdr = { PAPP_IF_MICR, PAPP_IF_MICR_VER, sizeof(papp_if_micr_t) },
    .available = mic_available,
    .sample_rate = mic_sample_rate,
    .open = mic_open,
    .read = mic_read,
    .close = mic_close,
};
