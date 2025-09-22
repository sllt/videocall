#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t message_led_init(void);
void message_led_set_blue(void);
void message_led_start_red_blink(void);

#ifdef __cplusplus
}
#endif

