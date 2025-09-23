/*
 * Simple LVGL Home Page bound to existing esp_lcd panel
 * Minimal binding without esp_lvgl_port to avoid callback conflicts
 */

#include <stdio.h>
#include <stdbool.h>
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

static const char *TAG = "LVGL_HOME";

static esp_lcd_panel_handle_t s_panel = NULL;
static lv_disp_t *s_disp = NULL;
static lv_disp_draw_buf_t s_draw_buf;
static lv_color_t *s_buf1 = NULL;
static lv_color_t *s_buf2 = NULL;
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
