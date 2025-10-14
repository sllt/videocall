/* Door Bell Demo

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <sys/param.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "esp_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "argtable3/argtable3.h"
#include "driver/gpio.h"
#include "esp_console.h"
#include "esp_webrtc.h"
#include "esp_capture.h"
#include "media_lib_adapter.h"
#include "media_lib_os.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "webrtc_utils_time.h"
#include "esp_cpu.h"
#include "settings.h"
#include "common.h"
#include "test_lcd_render.h"
#include "direct_lcd_test.h"
#include "ek79007_test.h"
#include "multi_gpio_test.h"
#include "simple_ek79007_test.h"
#include "lcd_diagnostic.h"
#include "lcd_reinit.h"
#include "codec_init.h"
#include "lvgl_home.h"
#include "intercom_ui/intercom_ui.h"
#include "av_render_default.h"
#include "touch_keys.h"
#include "message_led.h"
#include "intercom_ui/ui/ui_clock_logic.h"
#include "screen_brightness.h"
#include "nvs.h"
#include "iot_client.h"
#include "physical_buttons.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"


static const char *TAG = "Webrtc_Test";

#define SOUND_SETTINGS_NAMESPACE "doorbell-set"
#define SOUND_KEY_SOUND_ENABLED "soundEnabled"

static bool s_sound_enabled = true;
static bool s_sound_loaded = false;
static uint32_t s_diag_press_count = 0;
static int64_t s_diag_last_press_time = 0;
static int64_t s_call_answered_time = 0;  // 记录接通时间，用于防误触保护

/* Idle timeout (ms) before the LCD backlight re-enters sleep */
#define BACKLIGHT_IDLE_TIMEOUT_MS 15000

#define DIAG_TRIGGER_COUNT 5
#define DIAG_TRIGGER_TIMEOUT_MS 2000
#define HANGUP_PROTECTION_MS 3000  // 接通后3秒内禁止挂断

static TimerHandle_t s_backlight_timer = NULL;
static uint8_t s_user_brightness = 100;
static bool s_backlight_dim_paused = false;
static bool s_backlight_dimmed = false;
static bool s_backlight_sleeping = false;

static void backlight_enter_sleep(bool from_timer);
static void backlight_wake(void);

static void backlight_timer_cb(TimerHandle_t timer)
{
    if (BACKLIGHT_IDLE_TIMEOUT_MS == 0) {
        return;
    }
    (void)timer;
    if (s_backlight_dim_paused) {
        return;
    }
    ESP_LOGI(TAG, "Backlight idle timeout, entering sleep");
    backlight_enter_sleep(true);
}

static void backlight_schedule_dim(void)
{
    if (BACKLIGHT_IDLE_TIMEOUT_MS == 0 || !s_backlight_timer || s_backlight_dim_paused || s_backlight_sleeping) {
        return;
    }
    xTimerReset(s_backlight_timer, 0);
}

static esp_err_t backlight_set_level(uint8_t percent, bool store_user_level)
{
    if (percent > 100) {
        percent = 100;
    }
    if (store_user_level) {
        s_user_brightness = percent;
    }
    if (percent == 0) {
        backlight_enter_sleep(false);
        return ESP_OK;
    }

    if (s_backlight_sleeping) {
        if (!store_user_level) {
            s_user_brightness = percent;
        }
        backlight_wake();
        return ESP_OK;
    }

    esp_err_t err = screen_brightness_set(percent);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set brightness: %s", esp_err_to_name(err));
        return err;
    }
    s_backlight_dimmed = false;
    backlight_schedule_dim();
    return err;
}

static void backlight_on_activity_internal(void)
{
    ESP_LOGI(TAG, "Backlight internal activity (sleeping=%d, dimmed=%d, user=%u)",
             s_backlight_sleeping, s_backlight_dimmed, (unsigned)s_user_brightness);
    if (s_backlight_sleeping) {
        backlight_wake();
        return;
    }
    if (s_backlight_dimmed && s_user_brightness > 0) {
        ESP_LOGI(TAG, "Restoring backlight to %u%%", s_user_brightness);
        if (screen_brightness_set(s_user_brightness) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to restore backlight");
            return;
        }
        s_backlight_dimmed = false;
    }
    backlight_schedule_dim();
}

void app_backlight_user_activity(void)
{
    ESP_LOGI(TAG, "Backlight activity trigger (sleeping=%d, dimmed=%d, user=%u)",
             s_backlight_sleeping, s_backlight_dimmed, (unsigned)s_user_brightness);
    backlight_on_activity_internal();
}

static void backlight_pause_dim(bool pause)
{
    if (pause == s_backlight_dim_paused) {
        return;
    }
    s_backlight_dim_paused = pause;
    if (pause) {
        if (s_backlight_timer) {
            xTimerStop(s_backlight_timer, 0);
        }
    } else {
        backlight_on_activity_internal();
    }
}

void app_backlight_pause_dim(bool pause)
{
    backlight_pause_dim(pause);
}

static void backlight_enter_sleep(bool from_timer)
{
    if (s_backlight_sleeping) {
        return;
    }
    ESP_LOGI(TAG, "Backlight enter sleep (from_timer=%d)", from_timer);
    if (screen_brightness_set(0) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enter backlight sleep");
        return;
    }
    if (!from_timer && s_backlight_timer) {
        xTimerStop(s_backlight_timer, 0);
    }
    s_backlight_dimmed = true;
    s_backlight_sleeping = true;
}

static void backlight_wake(void)
{
    uint8_t target = s_user_brightness;
    if (target == 0) {
        target = 100;
    }
    ESP_LOGI(TAG, "Backlight wake -> %u%%", (unsigned)target);
    if (screen_brightness_set(target) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to wake backlight");
        return;
    }
    s_user_brightness = target;
    s_backlight_sleeping = false;
    s_backlight_dimmed = false;
    backlight_schedule_dim();
}

static struct {
    struct arg_str *room_id;
    struct arg_end *end;
} room_args;

static char room_url[128];

void sound_control_init(void)
{
    if (s_sound_loaded) {
        return;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(SOUND_SETTINGS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        uint8_t value = 1;
        err = nvs_get_u8(handle, SOUND_KEY_SOUND_ENABLED, &value);
        if (err == ESP_OK) {
            s_sound_enabled = (value != 0);
        }
        nvs_close(handle);
    }
    s_sound_loaded = true;
    ESP_LOGI(TAG, "Sound control initial state: %s", s_sound_enabled ? "enabled" : "disabled");
}

bool sound_control_is_enabled(void)
{
    sound_control_init();
    return s_sound_enabled;
}

esp_err_t sound_control_set_enabled(bool enable)
{
    sound_control_init();
    if (s_sound_enabled == enable) {
        ESP_LOGI(TAG, "Sound control already %s", enable ? "enabled" : "disabled");
        return ESP_OK;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(SOUND_SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open sound settings NVS: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_u8(handle, SOUND_KEY_SOUND_ENABLED, enable ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err == ESP_OK) {
        s_sound_enabled = enable;
        ESP_LOGI(TAG, "Sound control %s", enable ? "enabled" : "disabled");
    } else {
        ESP_LOGE(TAG, "Failed to persist sound setting: %s", esp_err_to_name(err));
    }
    return err;
}

static bool webrtc_utils_is_time_synced(void)
{
    time_t now = 0;
    time(&now);
    /* treat any timestamp after 2024-01-01 (UTC) as synced */
    return now > 1704067200;
}

#define RUN_ASYNC(name, body)           \
    void run_async##name(void *arg)     \
    {                                   \
        body;                           \
        media_lib_thread_destroy(NULL); \
    }                                   \
    media_lib_thread_create_from_scheduler(NULL, #name, run_async##name, NULL);

static int join_room(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&room_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, room_args.end, argv[0]);
        return 1;
    }
    static bool sntp_synced = false;
    if (!sntp_synced) {
        if (0 == webrtc_utils_time_sync_init()) {
            sntp_synced = true;
        }
    }
    if (!webrtc_utils_is_time_synced()) {
        ESP_LOGW(TAG, "Time not synchronized yet, but proceeding with room join");
    }
    const char *room_id = room_args.room_id->sval[0];
    stop_webrtc();
    int waited = 0;
    while (webrtc_is_closing() && waited < 5000) {
        media_lib_thread_sleep(10);
        waited += 10;
    }
    if (webrtc_is_closing()) {
        ESP_LOGW(TAG, "Previous WebRTC session still closing, join aborted");
        return 1;
    }
    snprintf(room_url, sizeof(room_url), "https://webrtc.uu-shequ.com/join/%s", room_id);
    ESP_LOGI(TAG, "Start to join in room %s", room_id);
    start_webrtc(room_url);
    return 0;
}

static int leave_room(int argc, char **argv)
{
    RUN_ASYNC(leave, { stop_webrtc(); });
    return 0;
}

static int assert_cli(int argc, char **argv)
{
    *(int *)0 = 0;
    return 0;
}

static int sys_cli(int argc, char **argv)
{
    sys_state_show();
    return 0;
}

static int wifi_cli(int argc, char **argv)
{
    if (argc < 1) {
        return -1;
    }
    char *ssid = argv[1];
    char *password = argc > 2 ? argv[2] : NULL;
    return network_connect_wifi(ssid, password);
}

static int wifi_auto_cli(int argc, char **argv)
{
    if (argc < 2) {
        bool enabled = network_get_auto_connect();
        ESP_LOGI(TAG, "Wi-Fi auto-connect is %s", enabled ? "ON" : "OFF");
        return 0;
    }
    bool enable = false;
    const char *opt = argv[1];
    if (strcasecmp(opt, "on") == 0 || strcasecmp(opt, "enable") == 0 || strcmp(opt, "1") == 0) {
        enable = true;
    } else if (strcasecmp(opt, "off") == 0 || strcasecmp(opt, "disable") == 0 || strcmp(opt, "0") == 0) {
        enable = false;
    } else {
        ESP_LOGW(TAG, "Usage: wifi_auto [on|off]");
        return -1;
    }
    if (network_set_auto_connect(enable) != 0) {
        ESP_LOGE(TAG, "Failed to update auto-connect setting");
        return -1;
    }
    ESP_LOGI(TAG, "Wi-Fi auto-connect %s", enable ? "enabled" : "disabled");
    if (!enable) {
        ESP_LOGI(TAG, "当前连接保持，下次启动不会自动连接 Wi-Fi");
    }
    return 0;
}

static int modem_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "Switching to 4G/Modem mode...");
    if (network_set_preferred_backend(NETWORK_BACKEND_MODEM) == 0) {
        ESP_LOGI(TAG, "Successfully switched to 4G mode");
        return 0;
    } else {
        ESP_LOGE(TAG, "Failed to switch to 4G mode (modem not available)");
        return -1;
    }
}

static int capture_to_player_cli(int argc, char **argv)
{
    return test_capture_to_player();
}

void key_pressed(void);

static int button_cli(int argc, char **argv)
{
    key_pressed();
    return 0;
}

static int measure_cli(int argc, char **argv)
{
    void measure_enable(bool enable);
    void show_measure(void);
    measure_enable(true);
    media_lib_thread_sleep(1500);
    measure_enable(false);
    return 0;
}

static int lcd_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动LCD渲染测试...");
    start_lcd_render_test();
    return 0;
}

static int lcd_direct_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动直接LCD硬件测试...");
    start_direct_lcd_test();
    return 0;
}

static int lcd_simple_direct_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动简单直接LCD测试...");
    // 声明外部函数
    extern void start_simple_direct_lcd_test(void);
    start_simple_direct_lcd_test();
    return 0;
}

static int backlight_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动背光控制测试...");
    extern void start_backlight_test(void);
    start_backlight_test();
    return 0;
}

static int backlight_manual_cli(int argc, char **argv)
{
    if (argc < 3) {
        ESP_LOGI(TAG, "用法: backlight <gpio> <level>");
        ESP_LOGI(TAG, "例如: backlight 45 1");
        return 0;
    }

    int pin = atoi(argv[1]);
    int level = atoi(argv[2]);

    extern void manual_backlight_test(int pin, int level);
    manual_backlight_test(pin, level);
    return 0;
}

static int brightness_cli(int argc, char **argv)
{
    if (argc < 2) {
        ESP_LOGI(TAG, "当前屏幕亮度: %u%%", (unsigned)screen_brightness_get());
        app_backlight_user_activity();
        return 0;
    }
    char *end = NULL;
    long value = strtol(argv[1], &end, 10);
    if (end == argv[1] || value < 0 || value > 100) {
        ESP_LOGW(TAG, "用法: brightness [0-100]");
        return -1;
    }
    if (backlight_set_level((uint8_t)value, true) != ESP_OK) {
        return -1;
    }
    if (value > 0) {
        app_backlight_user_activity();
    }
    ESP_LOGI(TAG, "屏幕亮度已设置为 %ld%%", value);
    return 0;
}

static const char *net_backend_to_string(network_backend_t backend)
{
    switch (backend) {
        case NETWORK_BACKEND_WIFI:
            return "Wi-Fi";
        case NETWORK_BACKEND_MODEM:
            return "4G";
        case NETWORK_BACKEND_ETHERNET:
            return "Ethernet";
        case NETWORK_BACKEND_NONE:
        default:
            return "None";
    }
}

static int wifi_level_from_rssi(int rssi)
{
    if (rssi >= -55) return 4;
    if (rssi >= -65) return 3;
    if (rssi >= -75) return 2;
    if (rssi >= -85) return 1;
    return 0;
}

static int modem_level_from_rssi(int rssi)
{
    if (rssi >= -70) return 4;
    if (rssi >= -80) return 3;
    if (rssi >= -90) return 2;
    if (rssi >= -105) return 1;
    return 0;
}

static int net_icon_cli(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: net_icon <wifi|cell|eth|off|auto> [level 0-4]\n");
        return 0;
    }

    const char *type = argv[1];
    if (strcasecmp(type, "auto") == 0 || strcasecmp(type, "clear") == 0) {
        lvgl_home_debug_clear_network_icon();
        printf("Network icon override cleared.\n");
        return 0;
    }

    int level = 4;
    if (argc > 2) {
        level = atoi(argv[2]);
    }
    if (argc > 3) {
        printf("Extra parameters ignored.\n");
    }

    esp_err_t err = lvgl_home_debug_set_network_icon(type, level, NULL);
    if (err != ESP_OK) {
        printf("Failed to set icon: %s\n", esp_err_to_name(err));
        return -1;
    }
    printf("Network icon override -> %s (level %d)\n", type, level);
    return 0;
}

static int net_signal_cli(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    bool connected = network_is_connected();
    network_backend_t active = network_get_active_backend();
    network_backend_t preferred = network_get_preferred_backend();

    printf("Connected: %s\n", connected ? "yes" : "no");
    printf("Active backend: %s\n", net_backend_to_string(active));
    printf("Preferred backend: %s\n", net_backend_to_string(preferred));

    if (!connected) {
        return 0;
    }

    switch (active) {
        case NETWORK_BACKEND_WIFI:
        {
            int rssi = 0;
            if (network_get_wifi_signal(&rssi) == 0) {
                int level = wifi_level_from_rssi(rssi);
                printf("Wi-Fi RSSI: %d dBm (level %d/4)\n", rssi, level);
            } else {
                printf("Wi-Fi RSSI: unavailable\n");
            }
            break;
        }
#ifdef CONFIG_NETWORK_USE_MODEM
        case NETWORK_BACKEND_MODEM:
        {
            int rssi = 0;
            int ber = 0;
            if (network_get_modem_signal(&rssi, &ber) == 0) {
                int level = modem_level_from_rssi(rssi);
                printf("4G RSSI: %d dBm (level %d/4), BER=%d\n", rssi, level, ber);
            } else {
                printf("4G signal: unavailable\n");
            }
            break;
        }
#endif
        case NETWORK_BACKEND_ETHERNET:
            printf("Ethernet link active (no RSSI).\n");
            break;
        default:
            printf("No active backend detected.\n");
            break;
    }

    return 0;
}

static int ek79007_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动EK79007面板测试...");
    start_ek79007_test();
    return 0;
}

static int multi_gpio_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动多GPIO背光测试...");
    start_multi_gpio_test();
    return 0;
}

static int simple_ek79007_test_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动简化EK79007测试...");
    start_simple_ek79007_test();
    return 0;
}

static int lcd_diagnostic_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动LCD详细诊断...");
    start_lcd_diagnostic();
    return 0;
}

static int lcd_reinit_cli(int argc, char **argv)
{
    ESP_LOGI(TAG, "启动LCD重新初始化...");
    start_lcd_reinit();
    return 0;
}

/* ui_manager UI test removed; LVGL home page is used instead */

// 音量控制命令实现
static int volume_up_cli(int argc, char **argv)
{
    printf("Increasing audio volume...\n");
    int ret = audio_volume_up();
    if (ret == 0) {
        printf("Volume increased successfully\n");
    } else {
        printf("Failed to increase volume\n");
    }
    return ret;
}

static int volume_down_cli(int argc, char **argv)
{
    printf("Decreasing audio volume...\n");
    int ret = audio_volume_down();
    if (ret == 0) {
        printf("Volume decreased successfully\n");
    } else {
        printf("Failed to decrease volume\n");
    }
    return ret;
}

static int volume_status_cli(int argc, char **argv)
{
    printf("Getting current audio volume...\n");
    return audio_get_volume();
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} http_resp_buf_t;

static esp_err_t sync_time_http_event_handler(esp_http_client_event_t *evt)
{
    if (!evt->user_data) {
        return ESP_OK;
    }
    http_resp_buf_t *ctx = (http_resp_buf_t *)evt->user_data;
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
            if (evt->data_len > 0) {
                size_t needed = ctx->len + evt->data_len + 1;
                if (needed > ctx->cap) {
                    size_t new_cap = ctx->cap ? ctx->cap : 512;
                    while (new_cap < needed) {
                        new_cap *= 2;
                    }
                    char *tmp = realloc(ctx->buf, new_cap);
                    if (!tmp) {
                        ESP_LOGE(TAG, "No memory expanding HTTP buffer");
                        return ESP_FAIL;
                    }
                    ctx->buf = tmp;
                    ctx->cap = new_cap;
                }
                memcpy(ctx->buf + ctx->len, evt->data, evt->data_len);
                ctx->len += evt->data_len;
            }
            break;
        default:
            break;
    }
    return ESP_OK;
}

static int sync_time_via_http(void)
{
    printf("Trying HTTP time sync...\n");

    http_resp_buf_t resp_buf = { 0 };
    esp_http_client_config_t config = {
        .url = "https://webrtc.uu-shequ.com/time",
        .method = HTTP_METHOD_GET,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .event_handler = sync_time_http_event_handler,
        .user_data = &resp_buf,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        printf("Failed to initialize HTTP client\n");
        return -1;
    }

    printf("Connecting to webrtc.uu-shequ.com...\n");
    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    printf("HTTP GET Status = %d, response_len = %zu\n", status_code, resp_buf.len);

    if (err == ESP_OK && status_code == 200 && resp_buf.len > 0) {
        resp_buf.buf[resp_buf.len] = '\0';
        printf("Response: %s\n", resp_buf.buf);

        // 解析响应: {"code":0,"message":"OK","data":{"timestamp":1759293517,"time":"2025-10-01 12:38:37"}}
        char *t_str = strstr(resp_buf.buf, "\"timestamp\":");
        if (!t_str) {
            t_str = strstr(resp_buf.buf, "\"timestamp\": ");
        }
        if (t_str) {
            // 跳过 "timestamp": 或 "timestamp":
            t_str = strchr(t_str, ':');
            if (t_str) {
                t_str++; // 跳过 ':'
                while (*t_str == ' ') t_str++; // 跳过空格
                time_t timestamp = atol(t_str);

                if (timestamp > 1000000000) {  // 验证时间戳合理性
                    struct timeval tv = {
                        .tv_sec = timestamp,
                        .tv_usec = 0
                    };
                    settimeofday(&tv, NULL);

                    struct tm timeinfo;
                    localtime_r(&timestamp, &timeinfo);
                    char strftime_buf[64];
                    strftime(strftime_buf, sizeof(strftime_buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
                    printf("Time synced via HTTP: %s\n", strftime_buf);
                    printf("Timestamp: %ld\n", (long)timestamp);

                    free(resp_buf.buf);
                    return 0;
                } else {
                    printf("Invalid timestamp: %ld\n", (long)timestamp);
                }
            }
        } else {
            printf("Failed to parse timestamp from response\n");
        }
    } else {
        printf("HTTP GET request failed: %s (0x%x), status=%d\n",
               esp_err_to_name(err), err, status_code);
    }

    if (resp_buf.buf) {
        free(resp_buf.buf);
    }
    return -1;
}

static int sync_time_cli(int argc, char **argv)
{
    printf("Syncing time...\n");

    // 首先尝试SNTP
    printf("Step 1: Trying SNTP...\n");

    // 重新初始化SNTP
    esp_sntp_stop();
    vTaskDelay(pdMS_TO_TICKS(100));

    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.tuna.tsinghua.edu.cn");
    esp_sntp_setservername(1, "ntp.aliyun.com");
    esp_sntp_init();

    printf("SNTP sync initiated. Waiting up to 10 seconds...\n");

    // 等待最多10秒看SNTP是否同步
    int wait_count = 0;
    while (wait_count < 10) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        wait_count++;

        sntp_sync_status_t sync_status = esp_sntp_get_sync_status();

        if (sync_status == SNTP_SYNC_STATUS_COMPLETED) {
            time_t now = 0;
            time(&now);
            struct tm timeinfo;
            localtime_r(&now, &timeinfo);
            char strftime_buf[64];
            strftime(strftime_buf, sizeof(strftime_buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
            printf("\nTime synced via SNTP: %s\n", strftime_buf);
            printf("Timestamp: %ld\n", (long)now);
            return 0;
        } else if (sync_status == SNTP_SYNC_STATUS_IN_PROGRESS) {
            printf(".");
            fflush(stdout);
        } else {
            printf("x");
            fflush(stdout);
        }
    }

    printf("\nSNTP sync failed or timeout.\n");

    // SNTP失败，尝试HTTP
    printf("\nStep 2: Falling back to HTTP time sync...\n");
    return sync_time_via_http();
}

static int test_mic_cli(int argc, char **argv)
{
    int duration = 3;  // 默认3秒
    if (argc >= 2) {
        duration = atoi(argv[1]);
    }
    return test_microphone(duration);
}

static int mic_gain_up_cli(int argc, char **argv)
{
    return audio_record_gain_up();
}

static int mic_gain_down_cli(int argc, char **argv)
{
    return audio_record_gain_down();
}

static int mic_gain_set_cli(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: mic_gain <0-100>\n");
        return -1;
    }
    float gain = atof(argv[1]);
    return audio_set_record_gain(gain);
}

static int record_playback_cli(int argc, char **argv)
{
    int duration = 3;  // 默认3秒
    if (argc >= 2) {
        duration = atoi(argv[1]);
    }
    return record_and_playback(duration);
}

static int noise_gate_cli(int argc, char **argv)
{
    if (argc < 2) {
        return audio_get_noise_gate();
    }
    int threshold = atoi(argv[1]);
    return audio_set_noise_gate(threshold);
}

static int init_console()
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "esp>";
    repl_config.task_stack_size = 10 * 1024;
    repl_config.task_priority = 22;
    repl_config.max_cmdline_length = 1024;
    // install console REPL environment
#if CONFIG_ESP_CONSOLE_UART
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uart_config, &repl_config, &repl));
#elif CONFIG_ESP_CONSOLE_USB_CDC
    esp_console_dev_usb_cdc_config_t cdc_config = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_cdc(&cdc_config, &repl_config, &repl));
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t usbjtag_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&usbjtag_config, &repl_config, &repl));
#endif

    room_args.room_id = arg_str1(NULL, NULL, "<w123456>", "room name");
    room_args.end = arg_end(2);
    esp_console_cmd_t cmds[] = {
        {
            .command = "join",
            .help = "Please enter a room name.\r\n",
            .func = join_room,
            .argtable = &room_args,
        },
        {
            .command = "leave",
            .help = "Leave from room\n",
            .func = leave_room,
        },
        {
            .command = "i",
            .help = "Show system status\r\n",
            .func = sys_cli,
        },
        {
            .command = "assert",
            .help = "Assert system\r\n",
            .func = assert_cli,
        },
        {
            .command = "rec2play",
            .help = "Play capture content\n",
            .func = capture_to_player_cli,
        },
        {
            .command = "wifi",
            .help = "wifi ssid psw\r\n",
            .func = wifi_cli,
        },
        {
            .command = "wifi_auto",
            .help = "wifi_auto [on|off]\r\n",
            .func = wifi_auto_cli,
        },
        {
            .command = "modem",
            .help = "Switch to 4G/Modem mode\r\n",
            .func = modem_cli,
        },
        {
            .command = "net_icon",
            .help = "net_icon <wifi|cell|eth|off|auto> [level]\r\n",
            .func = net_icon_cli,
        },
        {
            .command = "net_signal",
            .help = "Show current network signal strength\r\n",
            .func = net_signal_cli,
        },
        {
            .command = "m",
            .help = "measure system loading\r\n",
            .func = measure_cli,
        },
        {
            .command = "b",
            .help = "Click button\r\n",
            .func = button_cli,
        },
        {
            .command = "lcd_test",
            .help = "Test LCD render directly\r\n",
            .func = lcd_test_cli,
        },
        {
            .command = "lcd_direct",
            .help = "Test LCD hardware directly\r\n",
            .func = lcd_direct_test_cli,
        },
        {
            .command = "lcd_simple",
            .help = "Simple direct LCD test\r\n",
            .func = lcd_simple_direct_test_cli,
        },
        {
            .command = "backlight_test",
            .help = "Test LCD backlight control\r\n",
            .func = backlight_test_cli,
        },
        {
            .command = "backlight",
            .help = "Manual backlight control: backlight <gpio> <level>\r\n",
            .func = backlight_manual_cli,
        },
        {
            .command = "brightness",
            .help = "brightness [0-100]\r\n",
            .func = brightness_cli,
        },
        {
            .command = "ek79007_test",
            .help = "Test EK79007 panel directly\r\n",
            .func = ek79007_test_cli,
        },
        {
            .command = "multi_gpio_test",
            .help = "Test multiple GPIO pins for backlight\r\n",
            .func = multi_gpio_test_cli,
        },
        {
            .command = "simple_ek79007",
            .help = "Simple EK79007 test with correct GPIO\r\n",
            .func = simple_ek79007_test_cli,
        },
        {
            .command = "lcd_diagnostic",
            .help = "Detailed LCD diagnostic\r\n",
            .func = lcd_diagnostic_cli,
        },
        {
            .command = "lcd_reinit",
            .help = "Reinitialize LCD with correct GPIO\r\n",
            .func = lcd_reinit_cli,
        },
        {
            .command = "vol_up",
            .help = "Increase audio volume\r\n",
            .func = volume_up_cli,
        },
        {
            .command = "vol_down",
            .help = "Decrease audio volume\r\n",
            .func = volume_down_cli,
        },
        {
            .command = "vol_status",
            .help = "Show current audio volume\r\n",
            .func = volume_status_cli,
        },
        {
            .command = "sync_time",
            .help = "Sync time with NTP server\r\n",
            .func = sync_time_cli,
        },
        {
            .command = "test_mic",
            .help = "Test microphone: test_mic [duration_sec] (1-10, default 3)\r\n",
            .func = test_mic_cli,
        },
        {
            .command = "mic_gain_up",
            .help = "Increase microphone gain by 5%%\r\n",
            .func = mic_gain_up_cli,
        },
        {
            .command = "mic_gain_down",
            .help = "Decrease microphone gain by 5%%\r\n",
            .func = mic_gain_down_cli,
        },
        {
            .command = "mic_gain",
            .help = "Set microphone gain: mic_gain <0-100>\r\n",
            .func = mic_gain_set_cli,
        },
        {
            .command = "rec_play",
            .help = "Record and playback: rec_play [duration_sec] (1-10, default 3)\r\n",
            .func = record_playback_cli,
        },
        {
            .command = "noise_gate",
            .help = "Noise gate: noise_gate [threshold] (0=off, 200-800 recommended)\r\n",
            .func = noise_gate_cli,
        },
    };
    for (int i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
    return 0;
}

static void thread_scheduler(const char *thread_name, media_lib_thread_cfg_t *schedule_cfg)
{
    if (strcmp(thread_name, "venc") == 0 || strcmp(thread_name, "venc_0") == 0) {
#if CONFIG_IDF_TARGET_ESP32S3
        schedule_cfg->stack_size = 20 * 1024;
#endif
        schedule_cfg->priority = 10;
    }
#ifdef WEBRTC_SUPPORT_OPUS
    else if (strcmp(thread_name, "aenc") == 0 || strcmp(thread_name, "aenc_0") == 0) {
        schedule_cfg->stack_size = 40 * 1024;
        schedule_cfg->priority = 10;
        schedule_cfg->core_id = 1;
    }
    else if (strcmp(thread_name, "Adec") == 0 || strcmp(thread_name, "adec") == 0 || strcmp(thread_name, "adec_0") == 0) {
        schedule_cfg->stack_size = 40 * 1024;
        schedule_cfg->priority = 10;
        schedule_cfg->core_id = 0;
    }
#endif
    else if (strcmp(thread_name, "AUD_SRC") == 0) {
        schedule_cfg->priority = 15;
    } else if (strcmp(thread_name, "pc_task") == 0) {
        schedule_cfg->stack_size = 25 * 1024;
        schedule_cfg->priority = 18;
        schedule_cfg->core_id = 1;
    }
    if (strcmp(thread_name, "start") == 0) {
        schedule_cfg->stack_size = 6 * 1024;
    }
}

static void capture_scheduler(const char *name, esp_capture_thread_schedule_cfg_t *schedule_cfg)
{
    media_lib_thread_cfg_t cfg = {
        .stack_size = schedule_cfg->stack_size,
        .priority = schedule_cfg->priority,
        .core_id = schedule_cfg->core_id,
    };
    schedule_cfg->stack_in_ext = true;
    thread_scheduler(name, &cfg);
    schedule_cfg->stack_size = cfg.stack_size;
    schedule_cfg->priority = cfg.priority;
    schedule_cfg->core_id = cfg.core_id;
}

static int network_event_handler(bool connected)
{
    ESP_LOGI(TAG, "Network event: %s", connected ? "connected" : "disconnected");
    lvgl_home_update_network_status();
    if (!connected) {
        stop_webrtc();
        iot_client_stop();
        return 0;
    }
    if (!s_backlight_sleeping) {
        app_backlight_user_activity();
    }

    static bool sntp_started = false;
    if (!sntp_started) {
        if (webrtc_utils_time_sync_init() == ESP_OK) {
            sntp_started = true;
            webrtc_utils_wait_for_time_sync(10000);
        } else {
            ESP_LOGW(TAG, "Failed to init SNTP time sync");
        }
    }

    static bool tz_set = false;
    if (!tz_set) {
        ui_clock_set_timezone("CST-8");
        tz_set = true;
    }
    iot_client_start();
    return 0;
}

static esp_timer_handle_t s_beeper_timer = NULL;

// 嵌入按键音文件
extern const uint8_t beep_sound_start[] asm("_binary_beep_aac_start");
extern const uint8_t beep_sound_end[] asm("_binary_beep_aac_end");

static void beeper_stop_cb(void *arg)
{
    (void)arg;
    gpio_set_level(BEEPER_GPIO, 1);
}

static esp_err_t power_control_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << POWER_CTRL_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "Failed to config power GPIO");
    gpio_set_level(POWER_CTRL_GPIO, 0);
    ESP_LOGI(TAG, "Power control GPIO %d set LOW", POWER_CTRL_GPIO);
    return ESP_OK;
}

static esp_err_t beeper_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BEEPER_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "Failed to config beeper GPIO");
    gpio_set_level(BEEPER_GPIO, 1);

    if (s_beeper_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = beeper_stop_cb,
            .name = "beeper",
        };
        ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_beeper_timer), TAG, "Failed to create beeper timer");
    }
    return ESP_OK;
}

static void beeper_pulse(uint32_t duration_ms)
{
    if (!sound_control_is_enabled()) {
        return;
    }

    // Check if WebRTC call is active to avoid audio sample rate conflict
    video_call_state_t state = video_call_get_state();
    if (state >= VIDEO_CALL_STATE_RINGING) {
        ESP_LOGD(TAG, "Skipping beep sound - call in progress (state=%d)", state);
        return;
    }

    // 播放音频文件按键音
    int size = (int)(beep_sound_end - beep_sound_start);
    if (size > 0) {
        play_music(beep_sound_start, size, 0);
    } else {
        // 如果音频文件不存在，降级使用GPIO蜂鸣器
        if (!s_beeper_timer) {
            return;
        }
        gpio_set_level(BEEPER_GPIO, 0);
        esp_timer_stop(s_beeper_timer);
        esp_timer_start_once(s_beeper_timer, duration_ms * 1000);
    }
}

// 异步开门任务，避免阻塞蜂鸣器
static void open_door_task(void *arg)
{
    (void)arg;
    if (iot_client_request_open_door() != ESP_OK) {
        ESP_LOGW(TAG, "Open door request failed to send");
    }
    vTaskDelete(NULL);
}

// 异步接听任务，避免阻塞蜂鸣器
static void answer_call_task(void *arg)
{
    (void)arg;
    s_call_answered_time = esp_timer_get_time();  // 记录接通时间
    ESP_LOGI(TAG, "Call answered, 3-second hangup protection enabled");
    intercom_ui_handle_answer();
    vTaskDelete(NULL);
}

// 异步挂断任务，避免阻塞蜂鸣器
static void hangup_call_task(void *arg)
{
    (void)arg;

    // 检查是否在接通后的保护期内
    if (s_call_answered_time > 0) {
        int64_t now = esp_timer_get_time();
        int64_t elapsed_ms = (now - s_call_answered_time) / 1000;
        if (elapsed_ms < HANGUP_PROTECTION_MS) {
            ESP_LOGW(TAG, "Hangup blocked: protection period (%" PRId64 "ms < %dms)",
                     elapsed_ms, HANGUP_PROTECTION_MS);
            beeper_pulse(50);  // 短促提示音表示操作被拒绝
            vTaskDelete(NULL);
            return;
        }
    }

    s_call_answered_time = 0;  // 清除接通时间
    intercom_ui_handle_hangup();
    vTaskDelete(NULL);
}

static void handle_snapshot_secret(void)
{
    app_backlight_user_activity();
    int64_t now = esp_timer_get_time();
    if (lvgl_home_diag_visible()) {
        lvgl_home_toggle_diag_panel();
        s_diag_press_count = 0;
        s_diag_last_press_time = now;
        ESP_LOGI(TAG, "Diagnostic panel hidden");
        return;
    }

    if ((now - s_diag_last_press_time) > DIAG_TRIGGER_TIMEOUT_MS * 1000LL) {
        s_diag_press_count = 0;
    }
    s_diag_last_press_time = now;
    s_diag_press_count++;
    if (s_diag_press_count >= DIAG_TRIGGER_COUNT) {
        lvgl_home_toggle_diag_panel();
        s_diag_press_count = 0;
        ESP_LOGI(TAG, "Diagnostic panel toggled on");
    }
}

static void touch_keys_on_event(uint8_t code)
{
    if (code == TOUCH_KEY_CODE_NONE) {
        ESP_LOGI(TAG, "Touch key released");
        return;
    }

    ESP_LOGI(TAG, "Touch key code: 0x%02X", code);
    app_backlight_user_activity();
    beeper_pulse(80);
    video_call_state_t call_state = video_call_get_state();
    switch (code) {
        case 0x00:
            // 强制返回首页（用于卡住时的紧急恢复）
            ESP_LOGW(TAG, "Force return to home screen requested (message key)");
            if (call_state != VIDEO_CALL_STATE_NONE) {
                ESP_LOGW(TAG, "Forcing call state to NONE from state %d", call_state);
                intercom_ui_handle_hangup();  // 先尝试正常挂断
                vTaskDelay(pdMS_TO_TICKS(100));  // 等待挂断处理
                intercom_ui_show_idle();  // 挂断后才显示首页
            } else {
                // 已经在空闲状态，避免重复触发UI清理
                ESP_LOGD(TAG, "Already in idle state, skipping redundant UI update");
            }
            s_diag_press_count = 0;
            break;
        case 0x01:
        {
            int vol = audio_volume_cycle();
            if (vol >= 0) {
                intercom_ui_show_volume(vol);
            }
            s_diag_press_count = 0;
            break;
        }
        case 0x02:
            ESP_LOGI(TAG, "Visitor snapshot key pressed (reserved)");
            handle_snapshot_secret();
            break;
        case 0x03:
            // 开门键逻辑：
            // - 如果是响铃或连接中（未接听），先挂断再开门
            // - 如果是通话中（已接通），直接开门（声音由 play_open_door_success_sound 自动跳过）
            if (call_state >= VIDEO_CALL_STATE_RINGING && call_state < VIDEO_CALL_STATE_CONNECTED) {
                ESP_LOGI(TAG, "Door button pressed during incoming call, hanging up first");
                intercom_ui_handle_hangup();
            }

            // 创建异步任务处理网络请求，避免阻塞蜂鸣器
            xTaskCreate(open_door_task, "open_door", 4096, NULL, 5, NULL);
            s_diag_press_count = 0;
            break;
        case 0x04:
            // 如果通话已结束，清除防误触保护时间戳
            if (call_state < VIDEO_CALL_STATE_RINGING) {
                s_call_answered_time = 0;
            }

            if (call_state == VIDEO_CALL_STATE_CONNECTED) {
                // 创建异步任务处理挂断，避免阻塞蜂鸣器
                xTaskCreate(hangup_call_task, "hangup_call", 4096, NULL, 5, NULL);
            } else if (call_state >= VIDEO_CALL_STATE_RINGING) {
                // 创建异步任务处理接听，避免阻塞蜂鸣器
                xTaskCreate(answer_call_task, "answer_call", 4096, NULL, 5, NULL);
            } else {
                ESP_LOGW(TAG, "Answer ignored: no incoming call");
            }
            s_diag_press_count = 0;
            break;
        case 0x0C:
            if (call_state >= VIDEO_CALL_STATE_RINGING) {
                // 创建异步任务处理挂断，避免阻塞蜂鸣器
                xTaskCreate(hangup_call_task, "hangup_call", 4096, NULL, 5, NULL);
            } else {
                ESP_LOGW(TAG, "Hangup ignored: no call in progress");
            }
            s_diag_press_count = 0;
            break;
        default:
            ESP_LOGW(TAG, "Unhandled touch key code 0x%02X", code);
            s_diag_press_count = 0;
            break;
    }
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);

    // Check for factory reset button (GPIO 2) held during boot
    gpio_config_t factory_reset_gpio_cfg = {
        .pin_bit_mask = (1ULL << PHYSICAL_BUTTON_GPIO_0),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&factory_reset_gpio_cfg);
    vTaskDelay(pdMS_TO_TICKS(50)); // Wait for GPIO to stabilize

    int gpio_level = gpio_get_level(PHYSICAL_BUTTON_GPIO_0);
    if (gpio_level == 0) {  // Button pressed (active low)
        ESP_LOGW(TAG, "Factory reset button (GPIO %d) held during boot - erasing NVS", PHYSICAL_BUTTON_GPIO_0);
        esp_err_t erase_err = nvs_flash_erase();
        if (erase_err == ESP_OK) {
            ESP_LOGI(TAG, "NVS erased successfully, continuing boot");
        } else {
            ESP_LOGE(TAG, "Failed to erase NVS: %s", esp_err_to_name(erase_err));
        }
    }

    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(nvs_ret);
    }
    ESP_ERROR_CHECK(power_control_init());
    media_lib_add_default_adapter();
    esp_capture_set_thread_scheduler(capture_scheduler);
    media_lib_thread_set_schedule_cb(thread_scheduler);
    init_board();

    // 先初始化 LVGL，避免后续渲染回调冲突
    extern esp_err_t lvgl_home_init(void);
    esp_err_t ret = lvgl_home_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LVGL 首页初始化失败: %s", esp_err_to_name(ret));
    }

    sound_control_init();

    intercom_ui_callbacks_t ui_cbs = {
        .answer = webrtc_ui_answer,
        .hangup = webrtc_ui_hangup,
        .open_door = webrtc_ui_open_door,
    };
    ESP_ERROR_CHECK(intercom_ui_init(&ui_cbs, NULL));

    ESP_ERROR_CHECK(beeper_init());
    ESP_ERROR_CHECK(touch_keys_init(touch_keys_on_event));
    ESP_ERROR_CHECK(physical_buttons_init());
    ESP_ERROR_CHECK(message_led_init());
    message_led_set_blue();

    // 再建立媒体系统（包含 av_render 的 LCD 渲染）
    media_sys_buildup();
    ESP_ERROR_CHECK(screen_brightness_init());
    s_user_brightness = screen_brightness_get();
    if (BACKLIGHT_IDLE_TIMEOUT_MS > 0 && !s_backlight_timer) {
        s_backlight_timer = xTimerCreate("bl_idle", pdMS_TO_TICKS(BACKLIGHT_IDLE_TIMEOUT_MS), pdFALSE, NULL, backlight_timer_cb);
        if (!s_backlight_timer) {
            ESP_LOGE(TAG, "Failed to create backlight timer");
        }
    }
    backlight_enter_sleep(false);

    av_render_lvgl_set_parent(intercom_ui_get_video_layer());
    intercom_ui_set_video_active(false);

    init_console();
    network_init(WIFI_SSID, WIFI_PASSWORD, network_event_handler);
    while (1) {
        media_lib_thread_sleep(2000);
        query_webrtc();
    }
}
