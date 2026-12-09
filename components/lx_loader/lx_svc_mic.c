/* On-demand USB microphone capture for PAPP2 applications. */
#include "lx_services.h"

struct papp_mic_stream { uint32_t rate, magic; };
#define MIC_STREAM_MAGIC 0x4d494352u
static struct papp_mic_stream s_stream;
static bool s_owned;

static bool mic_available(void) { return lx_svc_usb_mic_available(NULL); }
static uint32_t mic_sample_rate(void)
{
    uint32_t rate = 0;
    return lx_svc_usb_mic_available(&rate) ? rate : 0;
}
static papp_mic_stream_t *mic_open(int gain_db)
{
    if (gain_db < 0 || gain_db > 42 || lx_svc_exit_flag ||
        __atomic_test_and_set(&s_owned, __ATOMIC_ACQUIRE)) return NULL;
    SVC_ENTER();
    uint32_t rate = 0;
    bool opened = lx_svc_usb_mic_open(gain_db, &rate);
    SVC_LEAVE();
    if (!opened) {
        __atomic_clear(&s_owned, __ATOMIC_RELEASE);
        return NULL;
    }
    s_stream.rate = rate;
    s_stream.magic = MIC_STREAM_MAGIC;
    return &s_stream;
}
static size_t mic_read(papp_mic_stream_t *stream, int16_t *mono, size_t frames,
                       uint32_t timeout_ms)
{
    if (stream != &s_stream || s_stream.magic != MIC_STREAM_MAGIC || !mono || !frames ||
        lx_svc_exit_flag) return 0;
    if (timeout_ms > 50) timeout_ms = 50;
    SVC_ENTER();
    size_t count = lx_svc_exit_flag ? 0 : lx_svc_usb_mic_read(mono, frames, timeout_ms);
    SVC_LEAVE();
    return count <= frames ? count : frames;
}
static void mic_close(papp_mic_stream_t *stream)
{
    if (stream != &s_stream || s_stream.magic != MIC_STREAM_MAGIC) return;
    SVC_ENTER();
    lx_svc_usb_mic_close();
    s_stream.magic = 0;
    s_stream.rate = 0;
    SVC_LEAVE();
    __atomic_clear(&s_owned, __ATOMIC_RELEASE);
}
void lx_svc_mic_end_run(void)
{
    if (!__atomic_load_n(&s_owned, __ATOMIC_ACQUIRE)) return;
    lx_svc_usb_mic_close();
    s_stream.magic = 0;
    s_stream.rate = 0;
    __atomic_clear(&s_owned, __ATOMIC_RELEASE);
}
const papp_if_micr_t lx_if_micr = {
    .hdr = { PAPP_IF_MICR, PAPP_IF_MICR_VER, sizeof(papp_if_micr_t) },
    .available = mic_available,
    .sample_rate = mic_sample_rate,
    .open = mic_open,
    .read = mic_read,
    .close = mic_close,
};
