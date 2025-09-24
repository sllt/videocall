/* Network

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Network connect callback
 */
typedef int (*network_connect_cb)(bool connected);

typedef enum {
    NETWORK_BACKEND_NONE = 0,
    NETWORK_BACKEND_WIFI,
    NETWORK_BACKEND_MODEM,
    NETWORK_BACKEND_ETHERNET,
} network_backend_t;

/**
 * @brief  Initialize network
 *
 * @param[in]  ssid      Wifi ssid
 * @param[in]  password  Wifi password
 * @param[in]  cb        Network connect callback
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to initialized
 */
int network_init(const char *ssid, const char *password, network_connect_cb cb);

/**
 * @brief  Get current network mac
 *
 * @param[out]  mac  Network mac to store
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to initialized
 */
int network_get_mac(uint8_t mac[6]);

/**
 * @brief  Check network connected or not
 *
 * @return
 *      - true   Network connected
 *      - false  Network disconnected
 */
bool network_is_connected(void);

/**
 * @brief  Connect wifi manually
 *
 * @param[in]  ssid      Wifi ssid
 * @param[in]  password  Wifi password
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to connect
 */
int network_connect_wifi(const char *ssid, const char *password);

/**
 * @brief  Enable or disable automatic Wi-Fi connection on boot
 *
 * @param[in] enable  true to enable auto-connect, false to disable
 *
 * @return 0 on success, negative on failure
 */
int network_set_auto_connect(bool enable);

/**
 * @brief  Get auto-connect flag stored in NVS
 */
bool network_get_auto_connect(void);

#ifdef CONFIG_NETWORK_USE_MODEM
/**
 * @brief Get modem signal quality (RSSI/BER). Returns 0 on success.
 */
int network_get_modem_signal(int *rssi, int *ber);

bool network_modem_is_connected(void);
#endif

/**
 * @brief Get Wi-Fi RSSI (dBm). Returns 0 on success.
 */
int network_get_wifi_signal(int *rssi);

/**
 * @brief Get currently active network backend.
 */
network_backend_t network_get_active_backend(void);

/**
 * @brief Get preferred backend.
 */
network_backend_t network_get_preferred_backend(void);

/**
 * @brief Set preferred backend at runtime.
 */
int network_set_preferred_backend(network_backend_t backend);

#ifdef __cplusplus
}
#endif
