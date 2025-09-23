/*
 * Simple LVGL Home Page
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize LVGL port and show a simple home page.
 *
 * This sets up LVGL task/timer, binds the existing esp_lcd panel to LVGL
 * and creates a basic home screen with title and buttons.
 */
esp_err_t lvgl_home_init(void);

/**
 * @brief Switch to a static OTA screen and pause LVGL refresh.
 */
void lvgl_home_enter_ota_mode(void);

/**
 * @brief Resume LVGL refresh and restore the previous screen.
 */
void lvgl_home_exit_ota_mode(void);

void lvgl_home_toggle_diag_panel(void);
bool lvgl_home_diag_visible(void);

#ifdef __cplusplus
}
#endif
