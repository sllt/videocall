#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialise physical button monitoring on GPIOs 2, 3, 4.
 */
esp_err_t physical_buttons_init(void);

#ifdef __cplusplus
}
#endif

