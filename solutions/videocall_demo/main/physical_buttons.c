#include "physical_buttons.h"

#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "nvs_flash.h"
#include "esp_system.h"

#include "iot_client.h"
#include "common.h"

#include "settings.h"

#define BUTTON_POLL_PERIOD_MS 20
#define BUTTON_DEBOUNCE_COUNT 3
#define FACTORY_RESET_HOLD_MS 5000
#define FACTORY_RESET_BUTTON_INDEX 0

static const char *TAG = "PHYS_BUTTONS";

static const gpio_num_t s_button_pins[] = {
    PHYSICAL_BUTTON_GPIO_0,
    PHYSICAL_BUTTON_GPIO_1,
    PHYSICAL_BUTTON_GPIO_2,
    RF315_GPIO_D3,
    RF315_GPIO_D2,
    RF315_GPIO_D1,
    RF315_GPIO_D0,
};

static const char *s_button_labels[] = {
    "BTN0",
    "BTN1",
    "BTN2",
    "315_D3",
    "315_D2",
    "315_D1",
    "315_D0",
};

#define INDEX_RF_D3 3
#define INDEX_RF_D2 4
#define INDEX_RF_D1 5
#define INDEX_RF_D0 6

#define BUTTON_COUNT (sizeof(s_button_pins) / sizeof(s_button_pins[0]))

static TaskHandle_t s_button_task = NULL;
static void trigger_factory_reset(void);

static uint8_t read_button_mask(void)
{
    uint8_t mask = 0;
    for (size_t i = 0; i < BUTTON_COUNT; ++i) {
        int level = gpio_get_level(s_button_pins[i]);
        mask |= (level & 0x1) << i;
    }
    return mask;
}

static void button_task(void *arg)
{
    (void)arg;
    uint8_t stable_state = read_button_mask();
    uint8_t debounce_counters[BUTTON_COUNT];
    TickType_t press_ticks[BUTTON_COUNT];
    bool long_triggered[BUTTON_COUNT];
    memset(debounce_counters, 0, sizeof(debounce_counters));
    memset(press_ticks, 0, sizeof(press_ticks));
    memset(long_triggered, 0, sizeof(long_triggered));

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_PERIOD_MS));
        uint8_t raw = read_button_mask();
        for (size_t i = 0; i < BUTTON_COUNT; ++i) {
            bool current_level = (raw >> i) & 0x1;
            bool stable_level = (stable_state >> i) & 0x1;
            if (current_level != stable_level) {
                if (debounce_counters[i] < BUTTON_DEBOUNCE_COUNT) {
                    debounce_counters[i]++;
                }
                if (debounce_counters[i] >= BUTTON_DEBOUNCE_COUNT) {
                    stable_state = (stable_state & ~(1U << i)) | (current_level << i);
                    debounce_counters[i] = 0;
                    if (!current_level) {
                        press_ticks[i] = xTaskGetTickCount();
                        long_triggered[i] = false;
                        app_backlight_user_activity();
                        if (i == INDEX_RF_D2) {
                            iot_client_report_alarm(IOT_ALARM_SENSOR_GAS);
                        } else if (i == INDEX_RF_D1) {
                            iot_client_report_alarm(IOT_ALARM_SENSOR_EMERGENCY);
                        } else if (i == INDEX_RF_D0) {
                            iot_client_report_alarm(IOT_ALARM_SENSOR_INFRARED);
                        }
                    } else {
                        press_ticks[i] = 0;
                        long_triggered[i] = false;
                    }
                    ESP_LOGI(TAG, "%s (GPIO %d) %s", s_button_labels[i], s_button_pins[i],
                             current_level ? "released" : "pressed");
                }
            } else {
                debounce_counters[i] = 0;
            }
        }

        if (!long_triggered[FACTORY_RESET_BUTTON_INDEX]) {
            bool pressed = ((stable_state >> FACTORY_RESET_BUTTON_INDEX) & 0x1) == 0;
            if (pressed && press_ticks[FACTORY_RESET_BUTTON_INDEX] != 0) {
                TickType_t now = xTaskGetTickCount();
                if ((now - press_ticks[FACTORY_RESET_BUTTON_INDEX]) >= pdMS_TO_TICKS(FACTORY_RESET_HOLD_MS)) {
                    long_triggered[FACTORY_RESET_BUTTON_INDEX] = true;
                    trigger_factory_reset();
                }
            }
        }
    }
}

static void trigger_factory_reset(void)
{
    ESP_LOGW(TAG, "Factory reset triggered by %s (GPIO %d) long press",
             s_button_labels[FACTORY_RESET_BUTTON_INDEX],
             s_button_pins[FACTORY_RESET_BUTTON_INDEX]);
    esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Factory reset failed to erase NVS: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "NVS erased, restarting");
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

esp_err_t physical_buttons_init(void)
{
    if (s_button_task) {
        ESP_LOGW(TAG, "physical buttons already initialised");
        return ESP_OK;
    }

    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << PHYSICAL_BUTTON_GPIO_0) |
                        (1ULL << PHYSICAL_BUTTON_GPIO_1) |
                        (1ULL << PHYSICAL_BUTTON_GPIO_2) |
                        (1ULL << RF315_GPIO_D3) |
                        (1ULL << RF315_GPIO_D2) |
                        (1ULL << RF315_GPIO_D1) |
                        (1ULL << RF315_GPIO_D0),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "Failed to configure physical button GPIOs");

    if (xTaskCreate(button_task, "button_poll", 2048, NULL, 5, &s_button_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create button poll task");
        s_button_task = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Physical buttons initialised (GPIOs: %d, %d, %d, %d, %d, %d, %d)",
             PHYSICAL_BUTTON_GPIO_0, PHYSICAL_BUTTON_GPIO_1, PHYSICAL_BUTTON_GPIO_2,
             RF315_GPIO_D3, RF315_GPIO_D2, RF315_GPIO_D1, RF315_GPIO_D0);
    return ESP_OK;
}
