/*
 * Simple LVGL Home Page bound to existing esp_lcd panel
 * Minimal binding without esp_lvgl_port to avoid callback conflicts
 */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lvgl.h"
#include "esp_lcd_panel_ops.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "esp_lcd_mipi_dsi.h"
#endif
#include "codec_init.h"
#include "codec_board.h"
#include "intercom_ui/intercom_ui.h"
#include "iot_client.h"
#include "common.h"
#include "network.h"
#include "lvgl_home.h"
#include "esp_app_desc.h"

LV_IMG_DECLARE(wifi_0);
LV_IMG_DECLARE(wifi_1);
LV_IMG_DECLARE(wifi_2);
LV_IMG_DECLARE(wifi_3);
LV_IMG_DECLARE(wifi_4);
LV_IMG_DECLARE(cell_0);
LV_IMG_DECLARE(cell_1);
LV_IMG_DECLARE(cell_2);
LV_IMG_DECLARE(cell_3);
LV_IMG_DECLARE(cell_4);
LV_IMG_DECLARE(net_eth);
LV_FONT_DECLARE(esp_brookesia_font_chinese_16);

static const char *TAG = "LVGL_HOME";

static esp_lcd_panel_handle_t s_panel = NULL;
static lv_disp_t *s_disp = NULL;
static lv_disp_draw_buf_t s_draw_buf;
static lv_color_t *s_buf1 = NULL;
static int s_hres = 0;
static int s_vres = 0;
static esp_timer_handle_t s_tick_timer;
static SemaphoreHandle_t s_dpi_sem;
static TaskHandle_t s_lvgl_task = NULL;
static bool s_lvgl_task_suspended = false;
static bool s_tick_running = false;
static lv_obj_t *s_prev_screen = NULL;
static lv_obj_t *s_ota_screen = NULL;
static lv_obj_t *s_ota_label = NULL;
static SemaphoreHandle_t s_ota_sync_sem = NULL;
static bool s_ota_mode_active = false;
static lv_obj_t *s_diag_screen = NULL;
static lv_obj_t *s_diag_label = NULL;
static lv_obj_t *s_diag_prev_screen = NULL;
static bool s_diag_visible = false;
static lv_obj_t *s_net_container = NULL;
static lv_obj_t *s_net_icon = NULL;
static lv_timer_t *s_net_timer = NULL;
static network_backend_t s_last_backend = NETWORK_BACKEND_NONE;
static int s_last_signal_level = -1;
static bool s_last_connected = false;
static bool s_debug_override = false;
static network_backend_t s_debug_backend = NETWORK_BACKEND_NONE;
static int s_debug_level = 0;
static const lv_img_dsc_t *s_wifi_icons[] = { &wifi_0, &wifi_1, &wifi_2, &wifi_3, &wifi_4 };
static const lv_img_dsc_t *s_cell_icons[] = { &cell_0, &cell_1, &cell_2, &cell_3, &cell_4 };
static void lv_tick_cb(void *arg) { (void)arg; lv_tick_inc(5); }
#define LV_TICK_PERIOD_US (5000)
#if CONFIG_IDF_TARGET_ESP32P4
static bool dpi_color_done_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user_ctx)
{
    (void)panel; (void)edata; (void)user_ctx; BaseType_t need = pdFALSE; xSemaphoreGiveFromISR(s_dpi_sem, &need); return need == pdTRUE;
}
#endif
static void lv_task_fn(void *arg) { (void)arg; while (1) { lv_timer_handler(); vTaskDelay(pdMS_TO_TICKS(20)); } }
static void lvgl_home_pause_refresh_locked(void);
static void lvgl_home_resume_refresh_locked(void);
static void ensure_ota_screen_created(void);
static void ota_screen_async_cb(void *param);
static void ota_restore_async_cb(void *param);
static void diag_toggle_async_cb(void *param);
static void ensure_diag_screen_created(void);
static void update_diag_content(void);
static void ensure_status_widgets(void);
static void update_network_status_internal(void);
static void update_network_status_async(void *param);
static void network_status_timer_cb(lv_timer_t *timer);

static void disp_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    int x1 = area->x1;
    int y1 = area->y1;
    int x2 = area->x2;
    int y2 = area->y2;
    // esp_lcd expects end coords exclusive
    esp_lcd_panel_draw_bitmap(s_panel, x1, y1, x2 + 1, y2 + 1, color_map);
#if CONFIG_IDF_TARGET_ESP32P4
    if (s_dpi_sem) {
        if (xSemaphoreTake(s_dpi_sem, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "DPI transfer wait timeout; continuing");
        }
    }
#endif
    lv_disp_flush_ready(drv);
}

esp_err_t lvgl_home_init(void)
{
    if (s_disp) {
        return ESP_OK;
    }

    // Ensure LCD has been initialized by board layer
    s_panel = (esp_lcd_panel_handle_t)board_get_lcd_handle();
    if (s_panel == NULL) {
        ESP_LOGE(TAG, "LCD panel handle is NULL. Call board_lcd_init() first.");
        return ESP_ERR_INVALID_STATE;
    }

    // Fetch LCD resolution from board configuration
    lcd_cfg_t lcd_cfg = { 0 };
    if (get_lcd_cfg(&lcd_cfg) != 0) {
        ESP_LOGW(TAG, "Failed to get LCD cfg, fallback to 1024x600");
        lcd_cfg.width = 1024;
        lcd_cfg.height = 600;
    }
    s_hres = lcd_cfg.width;
    s_vres = lcd_cfg.height;

    // Initialize LVGL core
    lv_init();

    // Allocate full screen buffer once in PSRAM for static UI
    size_t buf_pixels = (size_t)s_hres * (size_t)s_vres;
    s_buf1 = (lv_color_t *)heap_caps_malloc(buf_pixels * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
    if (!s_buf1) {
        ESP_LOGE(TAG, "Failed to allocate LVGL buffers");
        return ESP_ERR_NO_MEM;
    }

    // Create DPI done semaphore and register callback early
#if CONFIG_IDF_TARGET_ESP32P4
    if (s_dpi_sem == NULL) {
        s_dpi_sem = xSemaphoreCreateBinary();
        if (s_dpi_sem) {
            esp_lcd_dpi_panel_event_callbacks_t cbs = { .on_color_trans_done = dpi_color_done_cb };
            esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cbs, NULL);
        }
    }
#endif

    // Clear panel to black before LVGL renders to avoid white areas
    memset(s_buf1, 0, buf_pixels * sizeof(lv_color_t));
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, s_hres, s_vres, s_buf1);
#if CONFIG_IDF_TARGET_ESP32P4
    if (s_dpi_sem) {
        xSemaphoreTake(s_dpi_sem, portMAX_DELAY);
    }
#endif

    lv_disp_draw_buf_init(&s_draw_buf, s_buf1, NULL, buf_pixels);

    // Register display driver
    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = s_hres;
    disp_drv.ver_res = s_vres;
    disp_drv.draw_buf = &s_draw_buf;
    disp_drv.flush_cb = disp_flush_cb;
    s_disp = lv_disp_drv_register(&disp_drv);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lv_disp_drv_register failed");
        return ESP_FAIL;
    }

    // Create tick using esp_timer (5 ms)
    const esp_timer_create_args_t tick_args = { .callback = lv_tick_cb, .name = "lv_tick" };
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &s_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_tick_timer, LV_TICK_PERIOD_US));
    s_tick_running = true;

    // DPI callback already registered

    // Start LVGL task
    if (xTaskCreate(lv_task_fn, "lv_task", 4096, NULL, 4, &s_lvgl_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create LVGL task");
        return ESP_ERR_NO_MEM;
    }
    s_lvgl_task_suspended = false;

    ESP_LOGI(TAG, "LVGL Home page initialized (%dx%d)", s_hres, s_vres);
    lvgl_home_update_network_status();
    return ESP_OK;
}

static void lvgl_home_pause_refresh_locked(void)
{
    if (s_tick_timer && s_tick_running) {
        esp_err_t err = esp_timer_stop(s_tick_timer);
        if (err == ESP_OK) {
            s_tick_running = false;
        } else {
            ESP_LOGW(TAG, "Failed to stop LVGL tick timer: %s", esp_err_to_name(err));
        }
    }
    if (s_lvgl_task && !s_lvgl_task_suspended) {
        vTaskSuspend(s_lvgl_task);
        s_lvgl_task_suspended = true;
    }
}

static void lvgl_home_resume_refresh_locked(void)
{
    if (s_lvgl_task && s_lvgl_task_suspended) {
        vTaskResume(s_lvgl_task);
        s_lvgl_task_suspended = false;
    }
    if (s_tick_timer && !s_tick_running) {
        esp_err_t err = esp_timer_start_periodic(s_tick_timer, LV_TICK_PERIOD_US);
        if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
            s_tick_running = true;
        } else {
            ESP_LOGW(TAG, "Failed to restart LVGL tick timer: %s", esp_err_to_name(err));
        }
    }
}

static void ensure_ota_screen_created(void)
{
    if (s_ota_screen) {
        return;
    }

    s_ota_screen = lv_obj_create(NULL);
    if (!s_ota_screen) {
        ESP_LOGW(TAG, "Failed to create OTA screen");
        return;
    }

    lv_obj_set_style_bg_color(s_ota_screen, lv_color_hex(0x00111A), 0);
    lv_obj_set_style_bg_opa(s_ota_screen, LV_OPA_COVER, 0);

    s_ota_label = lv_label_create(s_ota_screen);
    if (!s_ota_label) {
        ESP_LOGW(TAG, "Failed to create OTA label");
        return;
    }

    lv_label_set_text_static(s_ota_label, "OTA update in progress...\nPlease wait.");
    lv_obj_set_style_text_color(s_ota_label, lv_color_white(), 0);
    lv_obj_set_style_text_align(s_ota_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_ota_label);
}

static void ota_screen_async_cb(void *param)
{
    SemaphoreHandle_t sem = (SemaphoreHandle_t)param;

    ensure_ota_screen_created();
    if (!s_disp || !s_ota_screen) {
        if (sem) {
            xSemaphoreGive(sem);
        }
        return;
    }

    if (s_prev_screen == NULL) {
        s_prev_screen = lv_disp_get_scr_act(s_disp);
    }

    lv_disp_load_scr(s_ota_screen);
    lv_refr_now(s_disp);

    if (sem) {
        xSemaphoreGive(sem);
    }
}

static void ota_restore_async_cb(void *param)
{
    SemaphoreHandle_t sem = (SemaphoreHandle_t)param;

    if (s_disp && s_prev_screen) {
        lv_disp_load_scr(s_prev_screen);
        lv_refr_now(s_disp);
    }
    s_prev_screen = NULL;

    if (sem) {
        xSemaphoreGive(sem);
    }
}

void lvgl_home_enter_ota_mode(void)
{
    if (!s_disp || s_ota_mode_active) {
        return;
    }

    if (s_ota_sync_sem == NULL) {
        s_ota_sync_sem = xSemaphoreCreateBinary();
        if (s_ota_sync_sem == NULL) {
            ESP_LOGW(TAG, "Failed to create OTA sync semaphore");
            return;
        }
    }

    xSemaphoreTake(s_ota_sync_sem, 0);
    if (lv_async_call(ota_screen_async_cb, s_ota_sync_sem) != LV_RES_OK) {
        ESP_LOGW(TAG, "Failed to schedule OTA screen");
        return;
    }

    if (xSemaphoreTake(s_ota_sync_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGW(TAG, "Timeout waiting OTA screen");
        return;
    }

    lvgl_home_pause_refresh_locked();
    s_ota_mode_active = true;
}

void lvgl_home_exit_ota_mode(void)
{
    if (!s_disp || !s_ota_mode_active) {
        return;
    }

    lvgl_home_resume_refresh_locked();

    if (s_prev_screen) {
        if (s_ota_sync_sem == NULL) {
            s_ota_sync_sem = xSemaphoreCreateBinary();
            if (s_ota_sync_sem == NULL) {
                ESP_LOGW(TAG, "Failed to create OTA sync semaphore");
                s_ota_mode_active = false;
                return;
            }
        }

        xSemaphoreTake(s_ota_sync_sem, 0);
        if (lv_async_call(ota_restore_async_cb, s_ota_sync_sem) == LV_RES_OK) {
            if (xSemaphoreTake(s_ota_sync_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
                ESP_LOGW(TAG, "Timeout restoring LVGL screen");
            }
        } else {
            ESP_LOGW(TAG, "Failed to schedule screen restore");
        }
    }

    s_ota_mode_active = false;
}

static const char *network_mode_str(int mode)
{
    switch (mode) {
        case 0:
            return "WiFi";
        case 1:
            return "Cellular";
        default:
            return "Unknown";
    }
}

static const char *ice_mode_str(int mode)
{
    switch (mode) {
        case 0:
            return "Auto";
        case 1:
            return "Relay";
        case 2:
            return "Direct";
        default:
            return "Unknown";
    }
}

static const char *call_state_str(video_call_state_t state)
{
    switch (state) {
        case VIDEO_CALL_STATE_NONE:
            return "Idle";
        case VIDEO_CALL_STATE_RINGING:
            return "Ringing";
        case VIDEO_CALL_STATE_CONNECTING:
            return "Connecting";
        case VIDEO_CALL_STATE_CONNECTED:
            return "Connected";
        default:
            return "Unknown";
    }
}

static const char *backend_to_string(network_backend_t backend)
{
    switch (backend) {
        case NETWORK_BACKEND_WIFI:
            return "Wi-Fi";
        case NETWORK_BACKEND_MODEM:
            return "4G";
        case NETWORK_BACKEND_ETHERNET:
            return "Ethernet";
        default:
            return "None";
    }
}

static void ensure_diag_screen_created(void)
{
    if (s_diag_screen) {
        return;
    }
    s_diag_screen = lv_obj_create(NULL);
    if (!s_diag_screen) {
        ESP_LOGW(TAG, "Failed to create diagnostic screen");
        return;
    }
    lv_obj_set_style_bg_color(s_diag_screen, lv_color_hex(0x102030), 0);
    lv_obj_set_style_bg_opa(s_diag_screen, LV_OPA_COVER, 0);

    s_diag_label = lv_label_create(s_diag_screen);
    if (!s_diag_label) {
        ESP_LOGW(TAG, "Failed to create diagnostic label");
        return;
    }
    lv_label_set_long_mode(s_diag_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_diag_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_diag_label, &lv_font_montserrat_20, 0);  // 增大字体到20pt
    lv_obj_set_style_text_align(s_diag_label, LV_TEXT_ALIGN_CENTER, 0);  // 文本内容居中对齐
    lv_obj_set_width(s_diag_label, s_hres - 80);  // 减小宽度以适应居中布局
    lv_obj_align(s_diag_label, LV_ALIGN_CENTER, 0, 0);  // 控件居中对齐
}

static void update_diag_content(void)
{
    if (!s_diag_label) {
        return;
    }
    const char *mac = iot_get_unique_mac();
    bool mqtt_connected = iot_client_is_mqtt_connected();
    int network_mode = iot_client_get_network_mode();
    int ice_mode = iot_client_get_ice_mode();
    int volume = audio_get_volume_percent();
    bool sound_on = sound_control_is_enabled();
    video_call_state_t call_state = video_call_get_state();
    const esp_app_desc_t *desc = esp_app_get_description();

    network_backend_t pref_backend = network_get_preferred_backend();
    network_backend_t active_backend_local = network_get_active_backend();
    const char *pref_backend_str = backend_to_string(pref_backend);
    const char *active_backend_str = backend_to_string(active_backend_local);

#ifdef CONFIG_NETWORK_USE_MODEM
    bool modem_online = network_modem_is_connected();
    int modem_rssi = 0;
    int modem_ber = 0;
    char modem_signal[32];
    if (network_get_modem_signal(&modem_rssi, &modem_ber) == 0) {
        snprintf(modem_signal, sizeof(modem_signal), "%d dBm / BER %d", modem_rssi, modem_ber);
    } else {
        strlcpy(modem_signal, "n/a", sizeof(modem_signal));
    }
#endif

    char buf[384];
    snprintf(buf, sizeof(buf),
             "MAC: %s\n"
             "MQTT: %s\n"
             "Network: %s (%d)\n"
             "Backend (pref/cur): %s / %s\n"
#ifdef CONFIG_NETWORK_USE_MODEM
             "PPP: %s\n"
             "Signal: %s\n"
#endif
             "ICE: %s (%d)\n"
             "Volume: %d%%\n"
             "Sound: %s\n"
             "Call: %s\n"
             "Firmware: %s",
             mac ? mac : "unknown",
             mqtt_connected ? "Connected" : "Offline",
             network_mode_str(network_mode), network_mode,
             pref_backend_str, active_backend_str,
#ifdef CONFIG_NETWORK_USE_MODEM
             modem_online ? "Connected" : "Offline",
             modem_signal,
#endif
             ice_mode_str(ice_mode), ice_mode,
             volume,
             sound_on ? "On" : "Off",
             call_state_str(call_state),
             desc ? desc->version : "unknown");
    lv_label_set_text(s_diag_label, buf);
}

static int wifi_signal_to_level(int rssi)
{
    if (rssi >= -55) {
        return 4;
    }
    if (rssi >= -65) {
        return 3;
    }
    if (rssi >= -75) {
        return 2;
    }
    if (rssi >= -85) {
        return 1;
    }
    return 0;
}

static int modem_signal_to_level(int rssi_dbm)
{
    if (rssi_dbm >= -70) {
        return 4;
    }
    if (rssi_dbm >= -80) {
        return 3;
    }
    if (rssi_dbm >= -90) {
        return 2;
    }
    if (rssi_dbm >= -105) {
        return 1;
    }
    return 0;
}

static void ensure_status_widgets(void)
{
    if (!s_disp) {
        return;
    }
    if (s_net_container && s_net_icon) {
        return;
    }

    lv_obj_t *layer = lv_layer_top();
    if (!layer) {
        return;
    }

    if (!s_net_container) {
        s_net_container = lv_obj_create(layer);
        if (!s_net_container) {
            ESP_LOGE(TAG, "Failed to create network status container");
            return;
        }
        lv_obj_remove_style_all(s_net_container);
        lv_obj_set_style_bg_opa(s_net_container, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_net_container, 0, 0);
        lv_obj_set_style_pad_all(s_net_container, 0, 0);
        lv_obj_set_size(s_net_container, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(s_net_container, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(s_net_container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_align(s_net_container, LV_ALIGN_TOP_RIGHT, -12, 10);
        lv_obj_add_flag(s_net_container, LV_OBJ_FLAG_HIDDEN);
    }

    if (!s_net_icon) {
        if (!s_net_container) {
            ESP_LOGE(TAG, "Cannot create network icon: container is NULL");
            return;
        }
        s_net_icon = lv_img_create(s_net_container);
        if (!s_net_icon) {
            ESP_LOGE(TAG, "Failed to create network status icon");
            return;
        }
        lv_img_set_src(s_net_icon, s_wifi_icons[0]);
#if LV_IMG_TRANSFORM_SUPPORT
        lv_img_set_zoom(s_net_icon, 192);
#endif
    }

    if (!s_net_timer) {
        s_net_timer = lv_timer_create(network_status_timer_cb, 5000, NULL);
        if (s_net_timer) {
            lv_timer_ready(s_net_timer);
        }
    }
}

static void update_network_status_internal(void)
{
    if (!s_disp) {
        return;
    }
    ensure_status_widgets();
    if (!s_net_container || !s_net_icon) {
        return;
    }

    if (s_debug_override) {
        network_backend_t backend = s_debug_backend;
        int level = s_debug_level;

        if (backend == NETWORK_BACKEND_ETHERNET) {
            level = 4;
        } else {
            if (level < 0) level = 0;
            if (level > 4) level = 4;
        }

        if (backend == NETWORK_BACKEND_NONE) {
            lv_img_set_src(s_net_icon, s_wifi_icons[0]);
            lv_obj_add_flag(s_net_container, LV_OBJ_FLAG_HIDDEN);
            s_last_connected = false;
            s_last_backend = NETWORK_BACKEND_NONE;
            s_last_signal_level = -1;
            return;
        }

        const lv_img_dsc_t *icon = NULL;
        switch (backend) {
            case NETWORK_BACKEND_WIFI:
                icon = s_wifi_icons[level];
                break;
#ifdef CONFIG_NETWORK_USE_MODEM
            case NETWORK_BACKEND_MODEM:
                icon = s_cell_icons[level];
                break;
#endif
            case NETWORK_BACKEND_ETHERNET:
                icon = &net_eth;
                break;
            default:
                break;
        }
        if (icon) {
            lv_img_set_src(s_net_icon, icon);
        }
        lv_obj_clear_flag(s_net_container, LV_OBJ_FLAG_HIDDEN);
        s_last_connected = true;
        s_last_backend = backend;
        s_last_signal_level = level;
        return;
    }

    bool connected = network_is_connected();
    network_backend_t backend = network_get_active_backend();
    if (!connected || backend == NETWORK_BACKEND_NONE) {
        lv_img_set_src(s_net_icon, s_wifi_icons[0]);
        lv_obj_add_flag(s_net_container, LV_OBJ_FLAG_HIDDEN);
        s_last_connected = false;
        s_last_backend = NETWORK_BACKEND_NONE;
        s_last_signal_level = -1;
        return;
    }

    lv_obj_clear_flag(s_net_container, LV_OBJ_FLAG_HIDDEN);
    int level = 0;

    switch (backend) {
#ifdef CONFIG_NETWORK_USE_MODEM
        case NETWORK_BACKEND_MODEM: {
            int modem_rssi = -120;
            int modem_ber = 0;
            if (network_get_modem_signal(&modem_rssi, &modem_ber) != 0) {
                ESP_LOGW(TAG, "Modem RSSI unavailable");
            }
            level = modem_signal_to_level(modem_rssi);
            if (level < 0) level = 0;
            if (level > 4) level = 4;
            lv_img_set_src(s_net_icon, s_cell_icons[level]);
            break;
        }
#endif
        case NETWORK_BACKEND_WIFI: {
            int rssi = -127;
            if (network_get_wifi_signal(&rssi) != 0) {
                ESP_LOGW(TAG, "Wi-Fi RSSI unavailable");
            }
            level = wifi_signal_to_level(rssi);
            if (level < 0) level = 0;
            if (level > 4) level = 4;
            lv_img_set_src(s_net_icon, s_wifi_icons[level]);
            break;
        }
        case NETWORK_BACKEND_ETHERNET:
            level = 4;
            lv_img_set_src(s_net_icon, &net_eth);
            break;
        default:
            lv_img_set_src(s_net_icon, s_wifi_icons[0]);
            lv_obj_add_flag(s_net_container, LV_OBJ_FLAG_HIDDEN);
            s_last_connected = false;
            s_last_backend = NETWORK_BACKEND_NONE;
            s_last_signal_level = -1;
            return;
    }

    s_last_connected = true;
    s_last_backend = backend;
    s_last_signal_level = level;
}


static void network_status_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    update_network_status_internal();
}

static void update_network_status_async(void *param)
{
    (void)param;
    update_network_status_internal();
}

void lvgl_home_update_network_status(void)
{
    if (!s_disp) {
        return;
    }
    if (lv_async_call(update_network_status_async, NULL) != LV_RES_OK) {
        ESP_LOGW(TAG, "Failed to schedule network status update");
    }
}

static bool parse_backend_type(const char *type, network_backend_t *backend)
{
    if (!type || !backend) {
        return false;
    }
    if (strcasecmp(type, "wifi") == 0 || strcasecmp(type, "wlan") == 0) {
        *backend = NETWORK_BACKEND_WIFI;
        return true;
    }
#ifdef CONFIG_NETWORK_USE_MODEM
    if (strcasecmp(type, "cell") == 0 || strcasecmp(type, "4g") == 0 || strcasecmp(type, "lte") == 0) {
        *backend = NETWORK_BACKEND_MODEM;
        return true;
    }
#endif
    if (strcasecmp(type, "eth") == 0 || strcasecmp(type, "ethernet") == 0 || strcasecmp(type, "wired") == 0) {
        *backend = NETWORK_BACKEND_ETHERNET;
        return true;
    }
    if (strcasecmp(type, "off") == 0 || strcasecmp(type, "offline") == 0) {
        *backend = NETWORK_BACKEND_NONE;
        return true;
    }
    return false;
}

esp_err_t lvgl_home_debug_set_network_icon(const char *type, int level, const char *label)
{
    (void)label;
    network_backend_t backend = NETWORK_BACKEND_NONE;
    if (!parse_backend_type(type, &backend)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (backend == NETWORK_BACKEND_NONE || backend == NETWORK_BACKEND_ETHERNET) {
        level = backend == NETWORK_BACKEND_ETHERNET ? 4 : 0;
    } else {
        if (level < 0) {
            level = 0;
        } else if (level > 4) {
            level = 4;
        }
    }

    if (label && label[0]) {
        ESP_LOGW(TAG, "net_icon label ignored");
    }

    s_debug_backend = backend;
    s_debug_level = level;
    s_debug_override = true;
    lvgl_home_update_network_status();
    return ESP_OK;
}

void lvgl_home_debug_clear_network_icon(void)
{
    if (!s_debug_override) {
        return;
    }
    s_debug_override = false;
    s_debug_backend = NETWORK_BACKEND_NONE;
    s_debug_level = 0;
    lvgl_home_update_network_status();
}

static void diag_toggle_async_cb(void *param)
{
    (void)param;
    if (!s_disp) {
        return;
    }
    if (!s_diag_visible) {
        ensure_diag_screen_created();
        if (!s_diag_screen) {
            return;
        }
        update_diag_content();
        s_diag_prev_screen = lv_disp_get_scr_act(s_disp);
        lv_disp_load_scr(s_diag_screen);
        s_diag_visible = true;
    } else {
        if (s_diag_prev_screen) {
            lv_disp_load_scr(s_diag_prev_screen);
        }
        s_diag_prev_screen = NULL;
        s_diag_visible = false;
    }
}

void lvgl_home_toggle_diag_panel(void)
{
    if (!s_disp) {
        return;
    }
    if (lv_async_call(diag_toggle_async_cb, NULL) != LV_RES_OK) {
        ESP_LOGW(TAG, "Failed to toggle diagnostics screen");
    }
}

bool lvgl_home_diag_visible(void)
{
    return s_diag_visible;
}
