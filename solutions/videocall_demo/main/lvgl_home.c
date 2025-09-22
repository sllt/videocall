/*
 * Simple LVGL Home Page bound to existing esp_lcd panel
 * Minimal binding without esp_lvgl_port to avoid callback conflicts
 */

#include <stdio.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
static void lv_tick_cb(void *arg) { (void)arg; lv_tick_inc(5); }
#if CONFIG_IDF_TARGET_ESP32P4
static bool dpi_color_done_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user_ctx)
{
    (void)panel; (void)edata; (void)user_ctx; BaseType_t need = pdFALSE; xSemaphoreGiveFromISR(s_dpi_sem, &need); return need == pdTRUE;
}
#endif
static void lv_task_fn(void *arg) { (void)arg; while (1) { lv_timer_handler(); vTaskDelay(pdMS_TO_TICKS(20)); } }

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
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_tick_timer, 5000));

    // DPI callback already registered

    // Start lvgl task
    xTaskCreate(lv_task_fn, "lv_task", 4096, NULL, 4, NULL);

    ESP_LOGI(TAG, "LVGL Home page initialized (%dx%d)", s_hres, s_vres);
    return ESP_OK;
}
