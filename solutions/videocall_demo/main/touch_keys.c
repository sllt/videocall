#include "touch_keys.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_check.h"

#include "settings.h"

#define TOUCH_KEY_POLL_INTERVAL_US 20000
#define TOUCH_KEY_DEBOUNCE_COUNT   3

static const char *TAG = "TOUCH_KEYS";

static touch_keys_callback_t s_callback = NULL;
static esp_timer_handle_t s_poll_timer = NULL;
static uint8_t s_candidate_code = TOUCH_KEY_CODE_NONE;
static uint8_t s_stable_code = TOUCH_KEY_CODE_NONE;
static int s_candidate_count = 0;

static uint8_t touch_keys_read_raw(void)
{
    uint8_t code = 0;
    code |= (gpio_get_level(TOUCH_KEY_GPIO_D0) & 0x1) << 0;
    code |= (gpio_get_level(TOUCH_KEY_GPIO_D1) & 0x1) << 1;
    code |= (gpio_get_level(TOUCH_KEY_GPIO_D2) & 0x1) << 2;
    code |= (gpio_get_level(TOUCH_KEY_GPIO_D3) & 0x1) << 3;
    return code;
}

static void touch_keys_timer_cb(void *arg)
{
    (void)arg;
    uint8_t raw = touch_keys_read_raw();
    if (raw != s_candidate_code) {
        s_candidate_code = raw;
        s_candidate_count = 1;
    } else if (s_candidate_count < TOUCH_KEY_DEBOUNCE_COUNT) {
        s_candidate_count++;
    }

    if (s_candidate_count >= TOUCH_KEY_DEBOUNCE_COUNT && raw != s_stable_code) {
        s_stable_code = raw;
        if (s_callback) {
            s_callback(raw);
        }
    }
}

esp_err_t touch_keys_init(touch_keys_callback_t cb)
{
    if (s_poll_timer) {
        ESP_LOGW(TAG, "touch keys already initialised");
        s_callback = cb;
        return ESP_OK;
    }

    s_callback = cb;

    const gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << TOUCH_KEY_GPIO_D0) |
                        (1ULL << TOUCH_KEY_GPIO_D1) |
                        (1ULL << TOUCH_KEY_GPIO_D2) |
                        (1ULL << TOUCH_KEY_GPIO_D3),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io_conf), TAG, "Failed to configure touch GPIOs");

    s_candidate_code = touch_keys_read_raw();
    s_stable_code = TOUCH_KEY_CODE_NONE;
    s_candidate_count = 0;

    const esp_timer_create_args_t timer_args = {
        .callback = touch_keys_timer_cb,
        .name = "touch_keys_poll",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_poll_timer), TAG, "Failed to create poll timer");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(s_poll_timer, TOUCH_KEY_POLL_INTERVAL_US), TAG, "Failed to start poll timer");

    ESP_LOGI(TAG, "Touch keys initialised (GPIOs D3..D0 = %d,%d,%d,%d)",
             TOUCH_KEY_GPIO_D3, TOUCH_KEY_GPIO_D2, TOUCH_KEY_GPIO_D1, TOUCH_KEY_GPIO_D0);
    return ESP_OK;
}
