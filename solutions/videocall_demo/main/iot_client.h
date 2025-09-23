/*
 * IoT bootstrap and MQTT client integration for doorbell device.
 */

#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start IoT bootstrap + MQTT connection after network is ready.
 *
 * Safe to call multiple times; the internal worker will run only once.
 */
esp_err_t iot_client_start(void);

/**
 * @brief Stop MQTT client and reset state (called on network disconnect).
 */
void iot_client_stop(void);

/**
 * @brief Obtain unique MAC string (uppercase hex, no separators, length 12).
 */
const char *iot_get_unique_mac(void);

typedef enum {
    IOT_ALARM_SENSOR_EMERGENCY,
    IOT_ALARM_SENSOR_INFRARED,
    IOT_ALARM_SENSOR_GAS,
} iot_alarm_sensor_type_t;

esp_err_t iot_client_report_alarm(iot_alarm_sensor_type_t type);

esp_err_t iot_client_request_open_door(void);

bool iot_client_is_mqtt_connected(void);
int iot_client_get_network_mode(void);
int iot_client_get_ice_mode(void);

#ifdef __cplusplus
}
#endif
