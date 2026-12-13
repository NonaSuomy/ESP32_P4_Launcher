/*
 * No buttons or paddle on this board: input is USB (and touch). The battery: BAT+ through 68K / 100K into
 * GPIO 53 (ADC2), as on the 4.3" (#119, Guition's JC1060P470C_I_W_Y schematic V1.0; every Guition board has
 * the charger). The IP5306 charger has no line to the P4. Without a cell its BAT pin isn't empty: one of
 * our boards swings 2.8 - 3.4 V (the charger probing), another holds a steady 4.1 V, the same as a full
 * cell. So BSP_CAP_BATTERY_ASK: the launcher shows the battery only when Settings says one is fitted.
 * Readings below NO_CELL_MV still say "no battery" (a cell that low is empty: the IP5306 stops near 3.0 V).
 */
#include "board_internal.h"
#include "board_pins.h"

#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"

static const char *TAG = "bsp_btn";

static adc_oneshot_unit_handle_t s_adc;
static adc_channel_t s_ch_battery;
static bool s_battery;

#define NO_CELL_MV 3200

static int battery_pin_mv(void)
{
    int sum = 0, raw;
    for (int i = 0; i < 4; i++) sum += adc_oneshot_read(s_adc, s_ch_battery, &raw) == ESP_OK ? raw : 0;
    /* Scale and divider (168 : 100) as the 4.3" */
    return sum / 4 * 3861 / 4095 * 168 / 100;
}

esp_err_t bsp_buttons_init(void)
{
    adc_unit_t unit;
    adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = ADC_UNIT_2 };
    adc_oneshot_chan_cfg_t ccfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
    if (adc_oneshot_io_to_channel(BOARD_BATTERY_ADC, &unit, &s_ch_battery) == ESP_OK && unit == ADC_UNIT_2 &&
        adc_oneshot_new_unit(&ucfg, &s_adc) == ESP_OK &&
        adc_oneshot_config_channel(s_adc, s_ch_battery, &ccfg) == ESP_OK) {
        s_battery = true;
        board_set_cap(BSP_CAP_BATTERY | BSP_CAP_BATTERY_ASK);
        ESP_LOGI(TAG, "battery pin GPIO %d: %d mV%s", BOARD_BATTERY_ADC, battery_pin_mv(),
                 bsp_battery_mv() < 0 ? " (no cell)" : "");
    } else {
        ESP_LOGW(TAG, "battery ADC setup failed");
    }
    return ESP_ERR_NOT_FOUND;
}

uint32_t bsp_buttons_read(void)
{
    return 0;
}

int bsp_analog_read(int ch)
{
    return -1;
}

int bsp_battery_mv(void)
{
    if (!s_battery) return -1;
    int mv = battery_pin_mv();
    return mv < NO_CELL_MV ? -1 : mv;
}
