/*
 * I2S1 straight into the speaker amplifier (no codec): 16-bit stereo at BOARD_AUDIO_RATE, configured once.
 * I2S0 is reserved for the onboard PDM microphone, matching the Elecrow recording example.
 * The amplifier's enable (BOARD_AUDIO_PA) is active low; it is switched on only after the I2S clocks
 * run with silent DMA, so the boot makes no pop. Volume is applied to the samples here.
 */
#include "board_internal.h"
#include "board_pins.h"

#include "esp_log.h"
#include "esp_check.h"
#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "audio";

#define CHUNK_FRAMES 256

static i2s_chan_handle_t s_tx;
static i2s_chan_handle_t s_mic_rx;
static volatile int s_gain = 154;       /* 0..256 (60 %, like the codec boards' start volume) */
static int s_mic_gain_q8 = 256;

esp_err_t bsp_audio_init(void)
{
    if (s_tx) return ESP_OK;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;         /* underrun plays silence, not the last buffer */
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 480;       /* 10 ms per descriptor at 48 kHz */
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx, NULL), TAG, "i2s channel");

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(BOARD_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = BOARD_I2S_BCLK,
            .ws   = BOARD_I2S_WS,
            .dout = BOARD_I2S_DOUT,
            .din  = I2S_GPIO_UNUSED,
        },
    };
    esp_err_t err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err == ESP_OK) err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_tx);
        s_tx = NULL;
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(30));      /* a few silent DMA buffers out first */
    gpio_set_level(BOARD_AUDIO_PA, 0);  /* amplifier on */

    board_set_cap(BSP_CAP_AUDIO);
    ESP_LOGI(TAG, "I2S amplifier ready, %d Hz 16-bit stereo", BOARD_AUDIO_RATE);
    return ESP_OK;
}

int bsp_audio_rate(void)
{
    return BOARD_AUDIO_RATE;
}

size_t bsp_audio_write(const int16_t *stereo, size_t frames, uint32_t timeout_ms)
{
    if (!s_tx) return 0;
    static int16_t buf[CHUNK_FRAMES * 2];
    const int gain = s_gain;
    size_t done = 0;
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    while (done < frames) {
        size_t n = frames - done;
        if (n > CHUNK_FRAMES) n = CHUNK_FRAMES;
        const int16_t *src = stereo + done * 2;
        for (size_t i = 0; i < n * 2; i++) buf[i] = (int16_t)((src[i] * gain) >> 8);
        size_t written = 0;
        i2s_channel_write(s_tx, buf, n * 4, &written, ticks);
        done += written / 4;
        if (written < n * 4) break;     /* timed out */
    }
    return done;
}

void bsp_audio_volume(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_gain = percent * 256 / 100;
}

esp_err_t bsp_audio_in_start(void)
{
    if (s_mic_rx) return ESP_OK;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 256;
    chan_cfg.auto_clear = false;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, NULL, &s_mic_rx), TAG, "microphone I2S channel");

    i2s_pdm_rx_config_t pdm_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(BOARD_AUDIO_MIC_RATE),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .clk = BOARD_AUDIO_MIC_CLK,
            .din = BOARD_AUDIO_MIC_DIN,
            .invert_flags = { .clk_inv = false },
        },
    };
    /* The Elecrow V1 schematic straps the L/R select high (R133 populated,
     * R134 not populated). ESP-IDF maps a pulled-up PDM mic to the right slot. */
    pdm_cfg.slot_cfg.slot_mask = I2S_PDM_SLOT_RIGHT;
    pdm_cfg.slot_cfg.hp_en = true;
    pdm_cfg.slot_cfg.hp_cut_off_freq_hz = 35.5f;
    pdm_cfg.slot_cfg.amplify_num = 1;
    esp_err_t err = i2s_channel_init_pdm_rx_mode(s_mic_rx, &pdm_cfg);
    if (err == ESP_OK) err = i2s_channel_enable(s_mic_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PDM microphone init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_mic_rx);
        s_mic_rx = NULL;
    }
    return err;
}

void bsp_audio_in_stop(void)
{
    if (!s_mic_rx) return;
    i2s_channel_disable(s_mic_rx);
    i2s_del_channel(s_mic_rx);
    s_mic_rx = NULL;
    /* Camera audio uses the same input path but has no app-selected gain. */
    s_mic_gain_q8 = 256;
}

int bsp_audio_in_rate(void)
{
    return BOARD_AUDIO_MIC_RATE;
}

size_t bsp_audio_in_read(int16_t *mono, size_t frames, uint32_t timeout_ms)
{
    if (!s_mic_rx || !mono || !frames) return 0;
    int16_t raw[256];
    size_t done = 0;
    TickType_t start = xTaskGetTickCount();
    while (done < frames) {
        size_t n = frames - done;
        if (n > sizeof(raw) / sizeof(raw[0])) n = sizeof(raw) / sizeof(raw[0]);
        TickType_t elapsed_ticks = xTaskGetTickCount() - start;
        uint32_t elapsed_ms = (uint32_t)pdTICKS_TO_MS(elapsed_ticks);
        uint32_t wait_ms = elapsed_ms < timeout_ms ? timeout_ms - elapsed_ms : 0;
        if (wait_ms == 0 && elapsed_ms < timeout_ms) wait_ms = 1;
        size_t bytes = 0;
        esp_err_t err = i2s_channel_read(s_mic_rx, raw, n * sizeof(raw[0]), &bytes, wait_ms);
        size_t got = bytes / sizeof(raw[0]);
        for (size_t i = 0; i < got; i++) {
            int32_t sample = ((int32_t)raw[i] * s_mic_gain_q8) >> 8;
            if (sample > INT16_MAX) sample = INT16_MAX;
            if (sample < INT16_MIN) sample = INT16_MIN;
            mono[done + i] = (int16_t)sample;
        }
        done += got;
        if ((err != ESP_OK && got == 0) || got < n || wait_ms == 0) break;
    }
    return done;
}

void bsp_audio_in_gain(int db)
{
    if (db < 0) db = 0;
    if (db > 42) db = 42;
    int32_t gain = 256;
    for (int i = 0; i < db; i++) gain = (gain * 287 + 128) / 256;
    s_mic_gain_q8 = gain;
}
