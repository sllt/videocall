/*
 * Screen brightness control implementation.
 * Uses LEDC PWM to drive the LCD backlight pin and stores the selected
 * brightness level in NVS so the setting survives reboots.
 */

#include "screen_brightness.h"

#include <stdbool.h>

#include "codec_board.h"
#include "esp_log.h"
#include "driver/ledc.h"
#include "nvs.h"

#define TAG "BRIGHTNESS"

#define BRIGHTNESS_NAMESPACE "lcd-bl"
#define BRIGHTNESS_KEY       "level"

#define LEDC_MODE_USED       LEDC_LOW_SPEED_MODE
#define LEDC_TIMER_USED      LEDC_TIMER_0
#define LEDC_CHANNEL_USED    LEDC_CHANNEL_0
#define LEDC_FREQ_HZ         5000
#define LEDC_DUTY_RES        LEDC_TIMER_13_BIT
#define LEDC_DUTY_MAX        ((1 << LEDC_DUTY_RES) - 1)

static bool    s_ledc_ready = false;
static int     s_backlight_gpio = -1;
static uint8_t s_cached_brightness = 100;

static esp_err_t ensure_ledc_ready(void)
{
    if (s_ledc_ready) {
        return ESP_OK;
    }

    lcd_cfg_t lcd_cfg = { 0 };
    if (get_lcd_cfg(&lcd_cfg) != 0 || lcd_cfg.ctrl_pin < 0) {
        ESP_LOGE(TAG, "Backlight control pin not defined");
        return ESP_FAIL;
    }
    s_backlight_gpio = lcd_cfg.ctrl_pin;

    ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_MODE_USED,
        .duty_resolution = LEDC_DUTY_RES,
        .timer_num = LEDC_TIMER_USED,
        .freq_hz = LEDC_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure LEDC timer: %s", esp_err_to_name(err));
        return err;
    }

    ledc_channel_config_t channel_cfg = {
        .gpio_num = s_backlight_gpio,
        .speed_mode = LEDC_MODE_USED,
        .channel = LEDC_CHANNEL_USED,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_USED,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&channel_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure LEDC channel: %s", esp_err_to_name(err));
        return err;
    }

    s_ledc_ready = true;
    return ESP_OK;
}

static uint32_t percent_to_duty(uint8_t percent)
{
    if (percent == 0) {
        return 0;
    }
    if (percent >= 100) {
        return LEDC_DUTY_MAX;
    }
    return (percent * LEDC_DUTY_MAX) / 100;
}

static void save_brightness_to_nvs(uint8_t percent)
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(BRIGHTNESS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open NVS namespace: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_u8(handle, BRIGHTNESS_KEY, percent);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to store brightness: %s", esp_err_to_name(err));
    }
    nvs_close(handle);
}

esp_err_t screen_brightness_set(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    esp_err_t err = ensure_ledc_ready();
    if (err != ESP_OK) {
        return err;
    }
    uint32_t duty = percent_to_duty(percent);
    err = ledc_set_duty(LEDC_MODE_USED, LEDC_CHANNEL_USED, duty);
    if (err == ESP_OK) {
        err = ledc_update_duty(LEDC_MODE_USED, LEDC_CHANNEL_USED);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to apply brightness: %s", esp_err_to_name(err));
        return err;
    }
    if (s_cached_brightness != percent) {
        s_cached_brightness = percent;
        save_brightness_to_nvs(percent);
    }
    ESP_LOGI(TAG, "Backlight brightness set to %u%% (duty=%lu)", (unsigned)percent, (unsigned long)duty);
    return ESP_OK;
}

esp_err_t screen_brightness_init(void)
{
    esp_err_t err = ensure_ledc_ready();
    if (err != ESP_OK) {
        return err;
    }

    nvs_handle_t handle = 0;
    uint8_t stored = s_cached_brightness;
    err = nvs_open(BRIGHTNESS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        esp_err_t get_err = nvs_get_u8(handle, BRIGHTNESS_KEY, &stored);
        if (get_err != ESP_OK) {
            stored = s_cached_brightness;
        }
        nvs_close(handle);
    } else {
        ESP_LOGI(TAG, "No stored brightness found: %s", esp_err_to_name(err));
    }
    if (stored > 100) {
        stored = 100;
    }
    s_cached_brightness = stored;
    return screen_brightness_set(stored);
}

uint8_t screen_brightness_get(void)
{
    return s_cached_brightness;
}
