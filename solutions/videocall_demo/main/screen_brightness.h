/*
 * Screen brightness control helper
 * Provides a simple API to drive the LCD backlight using LEDC PWM and
 * persist the brightness level across reboots.
 */

#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize backlight brightness control and restore saved level.
 *
 * @return ESP_OK on success or an error from LEDC/NVS/board helpers.
 */
esp_err_t screen_brightness_init(void);

/**
 * @brief Set LCD backlight brightness percentage.
 *
 * @param percent 0-100 brightness value (values outside range are clamped).
 *
 * @return ESP_OK on success, error otherwise.
 */
esp_err_t screen_brightness_set(uint8_t percent);

/**
 * @brief Get last applied brightness percentage.
 */
uint8_t screen_brightness_get(void);

#ifdef __cplusplus
}
#endif

