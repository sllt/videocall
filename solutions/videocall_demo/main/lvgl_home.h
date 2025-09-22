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

#ifdef __cplusplus
}
#endif

