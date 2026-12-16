/*
 * ESP32-P4 Launcher — entry point.
 *
 * Board init → display, touch, audio → SD → App Manager → input → DevLink →
 * home screen (home.c), from which apps are started; tools/papp_dev.py can
 * also upload and start them remotely.
 */
#include "bsp.h"
#include "lx_app.h"
#include "lx_bt.h"
#include "lx_devlink.h"
#include "lx_comp.h"
#include "lx_audio.h"
#include "lx_input.h"
#include "lx_usbdisk.h"
#include "lx_net.h"
#include "home.h"
#include "crash_report.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "hal/brownout_ll.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "launcher";

/* The board's brownout level (bsp_brownout_level), over the build's: IDF set CONFIG_ESP_BROWNOUT_DET_LVL at
 * start-up, before the board was known (docs/MULTI_BOARD_PLAN.md) */
static void board_brownout(void)
{
    int lvl = bsp_brownout_level();
    if (lvl < 0 || lvl > 7) return;
    brownout_ll_set_threshold((uint8_t)lvl);
    ESP_LOGI(TAG, "brownout level %d (build %d)", lvl, CONFIG_ESP_BROWNOUT_DET_LVL);
}

/* cJSON in PSRAM: a parsed tree is hundreds of small blocks, which malloc puts in internal RAM (under
 * SPIRAM_MALLOC_ALWAYSINTERNAL); the Store's catalogue alone took ~90 KB of it and ran it out */
#include "cJSON.h"
#include "esp_heap_caps.h"
static void *json_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

/* The last failed allocation, kept over a panic restart (in the log at the next boot) */
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
static RTC_NOINIT_ATTR struct { uint32_t magic, size, caps, free_int, largest_int, n; char task[16]; } s_failed;

/* Start-up breadcrumbs, kept over a reset: a boot that ends in a brownout or watchdog reset says at the next
 * boot which step it was in and how long after start (a timer keeps the time for the first 30 s) */
static RTC_NOINIT_ATTR struct { uint32_t magic; char step[20]; int32_t ms; } s_crumb;
static void crumb(const char *step)
{
    s_crumb.magic = 0x4352554D;
    snprintf(s_crumb.step, sizeof(s_crumb.step), "%s", step);
    s_crumb.ms = (int32_t)(esp_timer_get_time() / 1000);
}
static void crumb_tick(void *arg)
{
    s_crumb.ms = (int32_t)(esp_timer_get_time() / 1000);
    if (s_crumb.ms > 30000) esp_timer_stop(*(esp_timer_handle_t *)arg);
}
static void crumb_report(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    if (s_crumb.magic == 0x4352554D && r != ESP_RST_POWERON && r != ESP_RST_SW && r != ESP_RST_DEEPSLEEP) {
        s_crumb.step[sizeof(s_crumb.step) - 1] = 0;
        ESP_LOGW(TAG, "reset %d: the last boot was at \"%s\", %d ms after its start", (int)r, s_crumb.step,
                 (int)s_crumb.ms);
    }
    memset(&s_crumb, 0, sizeof(s_crumb));
    static esp_timer_handle_t t;
    const esp_timer_create_args_t a = { .callback = crumb_tick, .arg = &t, .name = "crumb" };
    if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_periodic(t, 50000);
    crumb("start");
}
static void failed_alloc(size_t size, uint32_t caps, const char *fn)
{
    (void)fn;
    s_failed.magic = 0x4641494C;
    s_failed.size = size;
    s_failed.caps = caps;
    s_failed.free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_failed.largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    s_failed.n++;
    const char *t = pcTaskGetName(NULL);
    strlcpy(s_failed.task, t ? t : "?", sizeof(s_failed.task));
}

static void on_app_exit(const char *path, int code, bool forced,
                        uint32_t leaked_allocs, uint32_t leaked_files)
{
    /* A Quit-to-home overlay keeps the mixer muted while the app's tasks and
     * streams stop. Restore it only after the App Manager has torn them down. */
    lx_audio_hold(false);
    lx_devlink_app_exited(path, code, forced, leaked_allocs, leaked_files);
}

/* Two short notes at boot. Timing the write checks the I2S clock: once the DMA
 * queue is full, writes can only proceed at the codec's sample rate. */
static void play_chime(void)
{
    const int rate = bsp_audio_rate(), note = rate / 8;     /* 125 ms per note */
    const int frames = note * 2 + rate / 10;                /* + 100 ms silence */
    int16_t *pcm = calloc(frames * 2, sizeof(int16_t));
    if (!pcm) return;
    static const float freq[2] = { 880.0f, 1318.5f };
    for (int i = 0; i < note * 2; i++) {
        float t = (float)(i % note) / rate;
        float env = 1.0f - (float)(i % note) / note;        /* plucked decay */
        int16_t v = (int16_t)(6000.0f * env * sinf(2.0f * (float)M_PI * freq[i / note] * t));
        pcm[i * 2] = pcm[i * 2 + 1] = v;
    }
    int64_t t0 = esp_timer_get_time();
    size_t done = bsp_audio_write(pcm, frames, 2000);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    free(pcm);

    ESP_LOGI(TAG, "audio: %d Hz, %d ms chime took %d ms", rate, (int)(done * 1000 / rate), ms);
}

/* HOME (or Select+Start held): the in-game menu, or quit when it can't come up */
static void on_system_input(lx_input_sys_t ev)
{
    if (ev == LX_INPUT_SYS_HOME && lx_app_state() == LX_APP_RUNNING && !lx_app_overlay_request()) {
        ESP_LOGI(TAG, "HOME: stopping %s", lx_app_path());
        lx_app_stop(2000);
    }
}

/* No card at boot: keep trying, so a card inserted later is picked up (and the
 * reason it fails ends up in the DevLink log) */
static void sd_retry_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        esp_err_t err = bsp_sdcard_mount("/sd");
        if (err == ESP_OK) break;
        ESP_LOGW(TAG, "SD card still not mounted: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "SD card mounted");
    crash_report_save();
    vTaskDelete(NULL);
}

void app_main(void)
{
    lx_devlink_early_init();
    if (s_failed.magic == 0x4641494C && esp_reset_reason() == ESP_RST_PANIC)
        ESP_LOGW(TAG, "before the panic: %u failed allocation(s), last %u bytes caps 0x%x in %s; internal free %u, largest %u",
                 (unsigned)s_failed.n, (unsigned)s_failed.size, (unsigned)s_failed.caps, s_failed.task,
                 (unsigned)s_failed.free_int, (unsigned)s_failed.largest_int);
    if (s_failed.magic == 0x4641494C) {
        crash_alloc_t a = { s_failed.n, s_failed.size, s_failed.caps, s_failed.free_int, s_failed.largest_int, "" };
        memcpy(a.task, s_failed.task, sizeof(a.task));
        crash_report_note_alloc(&a);
    }
    memset(&s_failed, 0, sizeof(s_failed));
    crumb_report();
    heap_caps_register_failed_alloc_callback(failed_alloc);
    cJSON_InitHooks(&(cJSON_Hooks){ .malloc_fn = json_malloc, .free_fn = free });
    lx_lpram_claim();           /* before anything can land in the slow low-power RAM (#38) */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    crumb("bsp_init");
    ESP_ERROR_CHECK(bsp_init());
    ESP_LOGI(TAG, "board: %s", bsp_info()->name);
    board_brownout();
    crumb("hosted");
    lx_net_hosted_start();      /* the C6, with the board's wiring (bsp_init powered it); runs in the background */

    /* The clock before anything shows it: from the board's RTC when it has one */
    int64_t utc;
    if (bsp_rtc_init() == ESP_OK) {
        if (bsp_rtc_get(&utc) == ESP_OK) {
            struct timeval tv = { .tv_sec = (time_t)utc };
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "time from the RTC");
        } else {
            ESP_LOGW(TAG, "the RTC has no valid time: waiting for NTP or DevLink");
        }
    }

    crumb("display");
    if (bsp_display_init() != ESP_OK || lx_comp_init() != ESP_OK)
        ESP_LOGE(TAG, "display init failed — continuing headless");

    crumb("touch");
    if (bsp_touch_init() != ESP_OK)
        ESP_LOGW(TAG, "no touch");
    crumb("audio");
    if (bsp_audio_init() != ESP_OK)
        ESP_LOGW(TAG, "no audio");

    crumb("sd");
    bool sd_ok = bsp_sdcard_mount("/sd") == ESP_OK;
    if (!sd_ok) {
        ESP_LOGE(TAG, "no SD card — DevLink file commands will fail");
        xTaskCreate(sd_retry_task, "sd_retry", 6144, NULL, 2, NULL);   /* + crash_report_save */
    }

    crumb("app_init");
    ESP_ERROR_CHECK(lx_app_init(lx_devlink_app_log, on_app_exit));
    if (sd_ok) crash_report_save();     /* after lx_app_init: it reads the crash record */
    crumb("input");
    if (lx_input_init(on_system_input) != ESP_OK)
        ESP_LOGE(TAG, "input init failed — DevLink injection only");
    crumb("net");
    if (lx_net_init() != ESP_OK) ESP_LOGE(TAG, "network init failed");
    crumb("devlink");
    ESP_ERROR_CHECK(lx_devlink_start());
    if (bsp_info()->caps & BSP_CAP_AUDIO) {
        crumb("chime");
        play_chime();               /* straight to the BSP, before the mixer owns it */
        if (lx_audio_init() != ESP_OK) ESP_LOGE(TAG, "audio mixer init failed");
    }
    crumb("usb");
    if ((bsp_info()->caps & BSP_CAP_USB_HOST) && lx_usbdisk_start() != ESP_OK)
        ESP_LOGE(TAG, "USB drive support failed to start");
    crumb("bt");
    lx_bt_init();               /* USB Bluetooth dongles + the Bluetooth speaker (after the USB host) */
    crumb("home");
    if (home_start() != ESP_OK)
        ESP_LOGE(TAG, "home screen failed to start");
    crumb("ready");
    ESP_LOGI(TAG, "ready");
}
