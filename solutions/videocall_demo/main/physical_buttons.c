#include "physical_buttons.h"

#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>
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

extern const uint8_t pair_success_start[] asm("_binary_pair_success_aac_start");
extern const uint8_t pair_success_end[] asm("_binary_pair_success_aac_end");
extern const uint8_t alarm_sound_start[] asm("_binary_alarm_aac_start");
extern const uint8_t alarm_sound_end[] asm("_binary_alarm_aac_end");

#define BUTTON_POLL_PERIOD_MS 20
#define BUTTON_DEBOUNCE_COUNT 3
#define FACTORY_RESET_HOLD_MS 5000
#define FACTORY_RESET_BUTTON_INDEX 0

#define PAIRING_BUTTON_INDEX 2
#define PAIRING_HOLD_MIN_MS 2000
#define PAIRING_HOLD_MAX_MS 8000
#define PAIRING_SESSION_TIMEOUT_MS 10000
#define RF_SIGNAL_MIN_DURATION_MS 500   // RF信号最短持续时间（避免误触发）
#define RF_SIGNAL_MAX_DURATION_MS 3000  // RF信号最长持续时间（超过说明是持续干扰）
#define PAIRING_VALID_WINDOW_MS 5000    // 配对有效窗口：进入配对模式后5秒内的信号才有效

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

static void play_pair_success_sound(void);

static void pairing_start(TickType_t now);
static void pairing_success(const char *source);
static void pairing_cancel(const char *reason);
static void pairing_process(TickType_t now, bool button_pressed, TickType_t press_tick);

static bool s_pairing_active = false;
static bool s_pairing_ignore_button = false;
static TickType_t s_pairing_started_ticks = 0;
static TickType_t s_pairing_deadline_ticks = 0;
static bool s_rf_signal_received = false;  // 记录是否收到过RF信号
static TickType_t s_rf_signal_press_tick = 0;  // 记录RF信号开始时间
static TickType_t s_alarm_playing_until = 0;  // 记录告警音播放结束时间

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

static void play_pair_success_sound(void)
{
    const int size = pair_success_end - pair_success_start;
    if (size <= 0) {
        ESP_LOGW(TAG, "Pair success sound asset invalid");
        return;
    }
    if (!sound_control_is_enabled()) {
        ESP_LOGI(TAG, "Sound disabled, skip pair success tone");
        return;
    }
    ESP_LOGI(TAG, "Playing 315 pair success tone");
    play_music(pair_success_start, size, 0);
}

static void play_alarm_sound(void)
{
    TickType_t now = xTaskGetTickCount();

    // 检查是否还在播放中（15秒内）
    if (s_alarm_playing_until != 0 && (int32_t)(now - s_alarm_playing_until) < 0) {
        ESP_LOGI(TAG, "Alarm already playing, skip duplicate trigger");
        return;
    }

    const int size = alarm_sound_end - alarm_sound_start;
    if (size <= 0) {
        ESP_LOGW(TAG, "Alarm sound asset invalid");
        s_alarm_playing_until = 0;  // 清除标记
        return;
    }
    if (!sound_control_is_enabled()) {
        ESP_LOGI(TAG, "Sound disabled, skip alarm");
        s_alarm_playing_until = 0;  // 清除标记
        return;
    }

    ESP_LOGI(TAG, "Playing alarm sound (15s)");
    int ret = play_music(alarm_sound_start, size, 15000);  // 循环播放15秒
    if (ret == 0) {
        s_alarm_playing_until = now + pdMS_TO_TICKS(15000);  // 只有播放成功才记录
    } else {
        ESP_LOGE(TAG, "Failed to play alarm sound");
        s_alarm_playing_until = 0;
    }
}

static void pairing_start(TickType_t now)
{
    if (s_pairing_active) {
        return;
    }
    s_pairing_active = true;
    s_pairing_ignore_button = true;
    s_pairing_started_ticks = now;
    s_pairing_deadline_ticks = now + pdMS_TO_TICKS(PAIRING_SESSION_TIMEOUT_MS);
    ESP_LOGI(TAG, "315 pairing mode started");
}

static void pairing_success(const char *source)
{
    if (!s_pairing_active) {
        return;
    }
    TickType_t now = xTaskGetTickCount();
    uint32_t elapsed_ms = s_pairing_started_ticks ? (uint32_t)((now - s_pairing_started_ticks) * portTICK_PERIOD_MS) : 0;
    ESP_LOGI(TAG, "315 pairing success via %s (elapsed %" PRIu32 "ms)", source ? source : "unknown", elapsed_ms);
    play_pair_success_sound();
    app_backlight_user_activity();
    s_pairing_active = false;
    s_pairing_ignore_button = false;
    s_pairing_started_ticks = 0;
    s_pairing_deadline_ticks = 0;
    s_rf_signal_received = false;  // 清除RF信号标记
    s_rf_signal_press_tick = 0;  // 清除RF按下时间
}

static void pairing_cancel(const char *reason)
{
    if (!s_pairing_active) {
        return;
    }
    TickType_t now = xTaskGetTickCount();
    uint32_t elapsed_ms = s_pairing_started_ticks ? (uint32_t)((now - s_pairing_started_ticks) * portTICK_PERIOD_MS) : 0;
    ESP_LOGI(TAG, "315 pairing cancelled: %s (elapsed %" PRIu32 "ms)", reason ? reason : "unknown", elapsed_ms);
    s_pairing_active = false;
    s_pairing_ignore_button = false;
    s_pairing_started_ticks = 0;
    s_pairing_deadline_ticks = 0;
    s_rf_signal_received = false;  // 清除RF信号标记
    s_rf_signal_press_tick = 0;  // 清除RF按下时间
}

static void pairing_process(TickType_t now, bool button_pressed, TickType_t press_tick)
{
    if (button_pressed && press_tick != 0) {
        uint32_t held_ms = (uint32_t)((now - press_tick) * portTICK_PERIOD_MS);
        if (!s_pairing_active) {
            if (held_ms >= PAIRING_HOLD_MIN_MS && held_ms < PAIRING_HOLD_MAX_MS) {
                pairing_start(now);
            }
        } else if (held_ms > PAIRING_HOLD_MAX_MS && s_pairing_ignore_button) {
            pairing_cancel("button held too long");
        }
    }

    if (!button_pressed && s_pairing_ignore_button && s_pairing_active) {
        s_pairing_ignore_button = false;
    }

    if (s_pairing_active && s_pairing_deadline_ticks != 0) {
        if ((int32_t)(now - s_pairing_deadline_ticks) >= 0) {
            pairing_cancel("timeout");
        }
    }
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
        TickType_t now = xTaskGetTickCount();
        uint8_t raw = read_button_mask();
        for (size_t i = 0; i < BUTTON_COUNT; ++i) {
            bool current_level = (raw >> i) & 0x1;
            bool stable_level = (stable_state >> i) & 0x1;

            if (current_level != stable_level) {
                // RF告警通道（D0红外、D2燃气）和配对相关的信号需要快速响应
                if (i == INDEX_RF_D0 || i == INDEX_RF_D2) {
                    // 告警通道：始终立即触发，不等待debounce
                    if (!current_level) {
                        debounce_counters[i] = BUTTON_DEBOUNCE_COUNT;
                    }
                } else if (s_pairing_active) {
                    // 配对模式：RF通道和配对按钮快速响应
                    if (i >= INDEX_RF_D0 && !current_level) {
                        debounce_counters[i] = BUTTON_DEBOUNCE_COUNT;
                    } else if (i == PAIRING_BUTTON_INDEX && !current_level && !s_pairing_ignore_button) {
                        debounce_counters[i] = BUTTON_DEBOUNCE_COUNT;
                    }
                }

                if (debounce_counters[i] < BUTTON_DEBOUNCE_COUNT) {
                    debounce_counters[i]++;
                }
                if (debounce_counters[i] >= BUTTON_DEBOUNCE_COUNT) {
                    stable_state = (stable_state & ~(1U << i)) | (current_level << i);
                    debounce_counters[i] = 0;
                    if (!current_level) {
                        // GPIO变低 = 按下
                        press_ticks[i] = now;
                        long_triggered[i] = false;
                        app_backlight_user_activity();

                        if (i == PAIRING_BUTTON_INDEX) {
                            if (s_pairing_active && !s_pairing_ignore_button) {
                                pairing_success("pair button pulse");
                            }
                        }

                        // RF信号触发（D0/D1/D2/D3）
                        if (i == INDEX_RF_D0) {
                            // D0是红外报警器，无论是否在配对模式都只触发告警，不参与配对
                            // 告警期间取消配对模式，避免误触发"子设备已添加"
                            if (s_pairing_active) {
                                pairing_cancel("alarm triggered (D0)");
                            }
                            play_alarm_sound();
                            // 立即让出CPU，让播放线程有机会运行
                            vTaskDelay(pdMS_TO_TICKS(10));
                            iot_client_report_alarm(IOT_ALARM_SENSOR_INFRARED);
                            ESP_LOGI(TAG, "RF315 D0 (infrared) alarm triggered");
                        } else if (i == INDEX_RF_D1) {
                            // D1可以配对，也可以触发紧急告警
                            if (s_pairing_active) {
                                s_rf_signal_received = true;
                                s_rf_signal_press_tick = now;
                                ESP_LOGI(TAG, "RF315 D1 signal received (pairing), waiting for release...");
                            }
                            iot_client_report_alarm(IOT_ALARM_SENSOR_EMERGENCY);
                        } else if (i == INDEX_RF_D2) {
                            // D2可以配对，也可以触发燃气告警
                            // 告警期间取消配对模式，避免误触发"子设备已添加"
                            if (s_pairing_active) {
                                pairing_cancel("alarm triggered (D2)");
                            }
                            // 无论是否在配对模式，都要立即播放告警音
                            play_alarm_sound();
                            iot_client_report_alarm(IOT_ALARM_SENSOR_GAS);
                        } else if (i == INDEX_RF_D3) {
                            // D3只用于配对，不触发告警
                            if (s_pairing_active) {
                                s_rf_signal_received = true;
                                s_rf_signal_press_tick = now;
                                ESP_LOGI(TAG, "RF315 D3 signal received (pairing), waiting for release...");
                            }
                        }
                    } else {
                        // GPIO变高 = 松开（LED灭）
                        TickType_t pressed_at = press_ticks[i];
                        press_ticks[i] = 0;
                        long_triggered[i] = false;

                        // 如果是RF通道（D1/D2/D3，不包括D0红外）在配对模式下松开，且之前收到过信号
                        if (s_pairing_active && s_rf_signal_received &&
                            i >= INDEX_RF_D3 && i < INDEX_RF_D0 &&
                            s_rf_signal_press_tick != 0) {
                            // 计算RF信号持续时间
                            uint32_t duration_ms = (uint32_t)((now - s_rf_signal_press_tick) * portTICK_PERIOD_MS);

                            // 计算从进入配对模式到现在的时间
                            uint32_t pairing_elapsed_ms = s_pairing_started_ticks ?
                                (uint32_t)((now - s_pairing_started_ticks) * portTICK_PERIOD_MS) : 0;

                            // 多重检查确保是真正的设备配对，不是红外干扰：
                            // 1. 信号持续时间要在有效范围内（500ms-3000ms）
                            // 2. 必须在进入配对模式后的5秒内完成
                            if (duration_ms >= RF_SIGNAL_MIN_DURATION_MS &&
                                duration_ms <= RF_SIGNAL_MAX_DURATION_MS &&
                                pairing_elapsed_ms <= PAIRING_VALID_WINDOW_MS) {

                                const char *source = NULL;
                                if (i == INDEX_RF_D0) source = "RF315 D0";
                                else if (i == INDEX_RF_D1) source = "RF315 D1";
                                else if (i == INDEX_RF_D2) source = "RF315 D2";
                                else if (i == INDEX_RF_D3) source = "RF315 D3";

                                ESP_LOGI(TAG, "Valid pairing: signal=%" PRIu32 "ms, window=%" PRIu32 "ms",
                                         duration_ms, pairing_elapsed_ms);
                                pairing_success(source);
                            } else {
                                // 信号不符合配对条件，可能是干扰
                                if (duration_ms < RF_SIGNAL_MIN_DURATION_MS) {
                                    ESP_LOGW(TAG, "RF signal too short: %" PRIu32 "ms (ignored)", duration_ms);
                                } else if (duration_ms > RF_SIGNAL_MAX_DURATION_MS) {
                                    ESP_LOGW(TAG, "RF signal too long: %" PRIu32 "ms (likely interference)", duration_ms);
                                } else if (pairing_elapsed_ms > PAIRING_VALID_WINDOW_MS) {
                                    ESP_LOGW(TAG, "RF signal outside pairing window: %" PRIu32 "ms (too late)",
                                             pairing_elapsed_ms);
                                }
                                // 清除标记但不播放提示音
                                s_rf_signal_received = false;
                                s_rf_signal_press_tick = 0;
                            }
                        }

                        if (i == PAIRING_BUTTON_INDEX) {
                            if (pressed_at != 0 && !s_pairing_active) {
                                uint32_t held_ms = (uint32_t)((now - pressed_at) * portTICK_PERIOD_MS);
                                if (held_ms >= PAIRING_HOLD_MIN_MS && held_ms < PAIRING_HOLD_MAX_MS) {
                                    pairing_start(now);
                                }
                            }
                            if (s_pairing_ignore_button) {
                                s_pairing_ignore_button = false;
                            }
                        }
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
            TickType_t press_tick = press_ticks[FACTORY_RESET_BUTTON_INDEX];
            if (pressed && press_tick != 0) {
                if ((now - press_tick) >= pdMS_TO_TICKS(FACTORY_RESET_HOLD_MS)) {
                    long_triggered[FACTORY_RESET_BUTTON_INDEX] = true;
                    trigger_factory_reset();
                }
            }
        }

        bool pairing_pressed = ((stable_state >> PAIRING_BUTTON_INDEX) & 0x1) == 0;
        pairing_process(now, pairing_pressed, press_ticks[PAIRING_BUTTON_INDEX]);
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
