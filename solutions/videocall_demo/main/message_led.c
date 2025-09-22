#include "message_led.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_check.h"

#include "settings.h"

#define MESSAGE_LED_BLINK_INTERVAL_US 300000

static const char *TAG = "MSG_LED";

static esp_timer_handle_t s_blink_timer = NULL;
static bool s_red_on = false;

static void message_led_set_high_z(void)
{
    gpio_set_direction(MESSAGE_LED_GPIO, GPIO_MODE_INPUT);
}

static void message_led_set_output_level(int level)
{
    gpio_set_direction(MESSAGE_LED_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(MESSAGE_LED_GPIO, level);
}

static void blink_timer_cb(void *arg)
{
    (void)arg;
    if (s_red_on) {
        message_led_set_high_z();
    } else {
        message_led_set_output_level(1);
    }
    s_red_on = !s_red_on;
}

esp_err_t message_led_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << MESSAGE_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "Failed to config message LED");

    message_led_set_output_level(0);
    s_red_on = false;

    if (s_blink_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = blink_timer_cb,
            .name = "msg_led",
        };
        ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_blink_timer), TAG, "Failed to create blink timer");
    }
    ESP_LOGI(TAG, "Message LED initialised (GPIO%d)", MESSAGE_LED_GPIO);
    return ESP_OK;
}

void message_led_set_blue(void)
{
    if (s_blink_timer) {
        esp_timer_stop(s_blink_timer);
    }
    message_led_set_output_level(0);
    s_red_on = false;
}

void message_led_start_red_blink(void)
{
    if (!s_blink_timer) {
        ESP_LOGW(TAG, "Blink timer not created, call message_led_init first");
        return;
    }
    message_led_set_output_level(1);
    s_red_on = true;
    esp_timer_stop(s_blink_timer);
    esp_timer_start_periodic(s_blink_timer, MESSAGE_LED_BLINK_INTERVAL_US);
}
