#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*touch_keys_callback_t)(uint8_t code);

esp_err_t touch_keys_init(touch_keys_callback_t cb);

#define TOUCH_KEY_CODE_NONE 0x0F

#ifdef __cplusplus
}
#endif
