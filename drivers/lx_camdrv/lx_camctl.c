/*
 * lx_camctl: the camera's picture controls (bsp_camera_control_*, BSP_CAM_CTRL_* = PAPP_CAM_CTRL_*).
 *
 * The ISP pipeline's image algorithms (esp_ipa: auto exposure, auto white balance, colour, sharpening)
 * decide every frame what the ISP and the sensor get. The controls are applied in esp_video's hook
 * (esp_video_lx_hook.h, a launcher patch) on the pipeline's task:
 *   - EV: the exposure statistics the algorithm sees are scaled (darker = it exposes more), so the closed
 *     loop settles at the brighter / darker level by itself; about a stop per 10 (gamma-encoded statistics).
 *   - manual exposure: the algorithm's exposure and gain are replaced by the set ones.
 *   - white balance: the algorithm's red / blue gains (remembered as the base) times the warmth; held = its
 *     gains are dropped, the last ones stay.
 *   - brightness / contrast / saturation / hue / sharpness: offsets / factors on the algorithm's values (or
 *     the ISP's defaults while it has given none), sent again when the setting changes.
 * Every stream (lx_camdrv_start) begins from the defaults.
 */
#include <math.h>
#include <string.h>

#include "bsp.h"
#include "esp_log.h"
#include "esp_video_lx_hook.h"
#include "freertos/FreeRTOS.h"
#include "lx_camdrv.h"

static const char *TAG = "lx_camctl";

#define N BSP_CAM_CTRL_COUNT

typedef struct {
    int32_t min, max, def;
} range_t;

static const range_t k_range[N] = {
    [BSP_CAM_CTRL_AUTO_EXPOSURE] = { 0, 1, 1 },
    [BSP_CAM_CTRL_EXPOSURE]      = { 0, 0, 0 },            /* from the sensor */
    [BSP_CAM_CTRL_GAIN]          = { 0, 0, 0 },
    [BSP_CAM_CTRL_EV]            = { -20, 20, 0 },
    [BSP_CAM_CTRL_AUTO_WB]       = { 0, 1, 1 },
    [BSP_CAM_CTRL_WARMTH]        = { -100, 100, 0 },
    [BSP_CAM_CTRL_BRIGHTNESS]    = { -100, 100, 0 },
    [BSP_CAM_CTRL_CONTRAST]      = { -100, 100, 0 },
    [BSP_CAM_CTRL_SATURATION]    = { -100, 100, 0 },
    [BSP_CAM_CTRL_HUE]           = { -180, 180, 0 },
    [BSP_CAM_CTRL_SHARPNESS]     = { -100, 100, 0 },
};

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int32_t s_val[N];                   /* the settings */
static uint32_t s_changed;                 /* bits: set since the hook last applied them */
static bool s_hooked;

/* What the pipeline task keeps (only it touches these, apart from the reads in get) */
static volatile uint32_t s_exp_min, s_exp_max, s_exp_cur;     /* the IPA's exposure unit (microseconds) */
static volatile float s_gain_min, s_gain_max, s_gain_cur;
static float s_wb_r, s_wb_b;
static bool s_have_wb;
static int32_t s_br = 0, s_cn = 128, s_st = 128, s_hue = 0;  /* the ISP's defaults until the IPA sets them */
static uint32_t s_col_pend;                /* IPA_METADATA_FLAGS_BR/CN/ST/HUE still to send */
static uint32_t s_col_tick;
static esp_ipa_sharpen_t s_sharp;
static bool s_have_sharp;

static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static void hook_stats(esp_ipa_stats_t *st)
{
    portENTER_CRITICAL(&s_mux);
    int32_t ev = s_val[BSP_CAM_CTRL_AUTO_EXPOSURE] ? s_val[BSP_CAM_CTRL_EV] : 0;
    portEXIT_CRITICAL(&s_mux);
    if (!ev || !(st->flags & IPA_STATS_FLAGS_AE)) return;
    /* The statistics are gamma-encoded (measured on the OV02C10: luma ~ light^0.42), so a stop of light is
     * ~2^(1/2.2) in luma; with a linear 2^ev the +2 EV target (4x the luma) was out of reach (> 255) */
    float k = exp2f(-ev / 10.0f / 2.2f);
    for (int i = 0; i < ISP_AE_REGIONS; i++) {
        float v = st->ae_stats[i].luminance * k;
        st->ae_stats[i].luminance = v > 255.0f ? 255 : (uint32_t)(v + 0.5f);
    }
    /* The algorithm reads the luma histogram too (16 bins of 16, esp_video_isp_device.c): each bin's
     * count goes to the bins its scaled range covers, in proportion (above 255: the last bin) */
    if (st->flags & IPA_STATS_FLAGS_HIST) {
        float out[ISP_HIST_SEGMENT_NUMS] = { 0 };
        const float bw = 256.0f / ISP_HIST_SEGMENT_NUMS;
        for (int i = 0; i < ISP_HIST_SEGMENT_NUMS; i++) {
            float a = i * bw * k, b = (i + 1) * bw * k, n = (float)st->hist_stats[i].value;
            for (int j = 0; j < ISP_HIST_SEGMENT_NUMS; j++) {
                float lo = j * bw, hi = j == ISP_HIST_SEGMENT_NUMS - 1 ? 1e9f : (j + 1) * bw;
                float ov = fminf(b, hi) - fmaxf(a, lo);
                if (ov > 0) out[j] += n * ov / (b - a);
            }
        }
        for (int j = 0; j < ISP_HIST_SEGMENT_NUMS; j++) st->hist_stats[j].value = (uint32_t)(out[j] + 0.5f);
    }
}

static void hook_meta(esp_ipa_metadata_t *m, const esp_ipa_sensor_t *sn)
{
    int32_t v[N];
    portENTER_CRITICAL(&s_mux);
    memcpy(v, s_val, sizeof(v));
    uint32_t ch = s_changed;
    s_changed = 0;
    portEXIT_CRITICAL(&s_mux);
#define CH(id) (ch & (1u << (id)))

    s_exp_min = sn->min_exposure;
    s_exp_max = sn->max_exposure;
    s_exp_cur = sn->cur_exposure;
    s_gain_min = sn->min_gain;
    s_gain_max = sn->max_gain;
    s_gain_cur = sn->cur_gain;

    /* Exposure */
    if (!v[BSP_CAM_CTRL_AUTO_EXPOSURE] &&
        ((m->flags & (IPA_METADATA_FLAGS_ET | IPA_METADATA_FLAGS_GN)) ||
         CH(BSP_CAM_CTRL_AUTO_EXPOSURE) || CH(BSP_CAM_CTRL_EXPOSURE) || CH(BSP_CAM_CTRL_GAIN))) {
        uint32_t e = (uint32_t)(v[BSP_CAM_CTRL_EXPOSURE] > 0 ? v[BSP_CAM_CTRL_EXPOSURE] : (int32_t)sn->cur_exposure);
        if (sn->max_exposure && e > sn->max_exposure) e = sn->max_exposure;
        if (e < sn->min_exposure) e = sn->min_exposure;
        float g = v[BSP_CAM_CTRL_GAIN] > 0 ? v[BSP_CAM_CTRL_GAIN] / 100.0f : sn->cur_gain;
        if (sn->max_gain > 0 && g > sn->max_gain) g = sn->max_gain;
        if (g < sn->min_gain) g = sn->min_gain;
        m->exposure = e;
        m->gain = g;
        m->flags |= IPA_METADATA_FLAGS_ET | IPA_METADATA_FLAGS_GN;
    }

    /* White balance */
    const uint32_t wb = IPA_METADATA_FLAGS_RG | IPA_METADATA_FLAGS_BG;
    if ((m->flags & wb) == wb && v[BSP_CAM_CTRL_AUTO_WB]) {
        s_wb_r = m->red_gain;
        s_wb_b = m->blue_gain;
        s_have_wb = true;
    } else if (!v[BSP_CAM_CTRL_AUTO_WB]) {
        m->flags &= ~wb;                    /* held: the last gains stay in the ISP */
    }
    if (s_have_wb && (((m->flags & wb) == wb && v[BSP_CAM_CTRL_WARMTH]) || CH(BSP_CAM_CTRL_WARMTH))) {
        float k = exp2f(v[BSP_CAM_CTRL_WARMTH] / 300.0f);     /* +100: red x1.26, blue / 1.26 */
        m->red_gain = s_wb_r * k;
        m->blue_gain = s_wb_b / k;
        m->flags |= wb;
    }

    /* Colour: the ISP latches its colour registers once per frame, so a second colour write in the same
     * frame fails (ESP_ERR_INVALID_STATE). Each write sends all four values (esp_video keeps them), so the
     * changed ones are queued and one goes out per frame. */
    const uint32_t col = IPA_METADATA_FLAGS_BR | IPA_METADATA_FLAGS_CN | IPA_METADATA_FLAGS_ST | IPA_METADATA_FLAGS_HUE;
    if (m->flags & IPA_METADATA_FLAGS_BR) s_br = (int32_t)m->brightness;
    if (m->flags & IPA_METADATA_FLAGS_CN) s_cn = (int32_t)m->contrast;
    if (m->flags & IPA_METADATA_FLAGS_ST) s_st = (int32_t)m->saturation;
    if (m->flags & IPA_METADATA_FLAGS_HUE) s_hue = (int32_t)m->hue;
    s_col_pend |= m->flags & col;
    if (CH(BSP_CAM_CTRL_BRIGHTNESS)) s_col_pend |= IPA_METADATA_FLAGS_BR;
    if (CH(BSP_CAM_CTRL_CONTRAST)) s_col_pend |= IPA_METADATA_FLAGS_CN | IPA_METADATA_FLAGS_BR;
    if (CH(BSP_CAM_CTRL_SATURATION)) s_col_pend |= IPA_METADATA_FLAGS_ST;
    if (CH(BSP_CAM_CTRL_HUE)) s_col_pend |= IPA_METADATA_FLAGS_HUE;
    m->flags &= ~col;
    /* The ISP's "contrast" is a gain on the luma (0 = black), its brightness an offset: contrast is that
     * gain (0.5x .. 1.5x) with the offset that keeps mid grey (128) where it was */
    int32_t cg = 200 + v[BSP_CAM_CTRL_CONTRAST];                        /* the gain x200: 100..300 */
    m->brightness = (uint32_t)clampi(s_br + v[BSP_CAM_CTRL_BRIGHTNESS] * 127 / 100 + 128 * (200 - cg) / 200, -128, 127);
    m->contrast = (uint32_t)clampi(s_cn * cg / 200, 0, 255);
    m->saturation = (uint32_t)clampi(s_st * (100 + v[BSP_CAM_CTRL_SATURATION]) / 100, 0, 255);
    m->hue = (uint32_t)((s_hue + v[BSP_CAM_CTRL_HUE] + 720) % 360);
    if (s_col_pend && !(s_col_tick++ & 1)) {          /* every other frame: the latch may take a frame more */
        uint32_t one = s_col_pend & -s_col_pend;             /* the lowest pending one */
        m->flags |= one;
        s_col_pend &= ~one;
    }

    /* Sharpness */
    if (m->flags & IPA_METADATA_FLAGS_SH) {
        s_sharp = m->sharpen;
        s_have_sharp = true;
    }
    if (s_have_sharp && ((m->flags & IPA_METADATA_FLAGS_SH) || CH(BSP_CAM_CTRL_SHARPNESS))) {
        float k = (100 + v[BSP_CAM_CTRL_SHARPNESS]) / 100.0f;
        m->sharpen = s_sharp;
        m->sharpen.h_coeff = s_sharp.h_coeff * k;
        m->sharpen.m_coeff = s_sharp.m_coeff * k;
        m->flags |= IPA_METADATA_FLAGS_SH;
    }
#undef CH
}

void lx_camctl_reset(void)
{
    portENTER_CRITICAL(&s_mux);
    for (int i = 1; i < N; i++) s_val[i] = k_range[i].def;
    s_changed = ~0u;                        /* send the defaults again (a previous run's colours) */
    portEXIT_CRITICAL(&s_mux);
    if (!s_hooked) {
        esp_video_lx_isp_hook.stats = hook_stats;
        esp_video_lx_isp_hook.meta = hook_meta;
        s_hooked = true;
    }
}

esp_err_t bsp_camera_control_set(int id, int32_t value)
{
    if (id <= 0 || id >= N) return ESP_ERR_NOT_SUPPORTED;
    if (id == BSP_CAM_CTRL_EXPOSURE) {
        if (value < 0 || (s_exp_max && (uint32_t)value > s_exp_max)) return ESP_ERR_INVALID_ARG;
    } else if (id == BSP_CAM_CTRL_GAIN) {
        if (value < 0 || (s_gain_max > 0 && value > (int32_t)(s_gain_max * 100.0f + 0.5f))) return ESP_ERR_INVALID_ARG;
    } else if (value < k_range[id].min || value > k_range[id].max) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_mux);
    s_val[id] = value;
    s_changed |= 1u << id;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGD(TAG, "control %d = %ld", id, (long)value);
    return ESP_OK;
}

esp_err_t bsp_camera_control_get(int id, int32_t *value, int32_t *min, int32_t *max, int32_t *def)
{
    if (id <= 0 || id >= N) return ESP_ERR_NOT_SUPPORTED;
    int32_t v, lo = k_range[id].min, hi = k_range[id].max, d = k_range[id].def;
    portENTER_CRITICAL(&s_mux);
    v = s_val[id];
    bool man = !s_val[BSP_CAM_CTRL_AUTO_EXPOSURE];
    portEXIT_CRITICAL(&s_mux);
    if (id == BSP_CAM_CTRL_EXPOSURE) {
        lo = (int32_t)s_exp_min;
        hi = (int32_t)s_exp_max;
        d = 0;
        if (!man || v <= 0) v = (int32_t)s_exp_cur;
    } else if (id == BSP_CAM_CTRL_GAIN) {
        lo = (int32_t)(s_gain_min * 100.0f + 0.5f);
        hi = (int32_t)(s_gain_max * 100.0f + 0.5f);
        d = 0;
        if (!man || v <= 0) v = (int32_t)(s_gain_cur * 100.0f + 0.5f);
    }
    if (value) *value = v;
    if (min) *min = lo;
    if (max) *max = hi;
    if (def) *def = d;
    return ESP_OK;
}
