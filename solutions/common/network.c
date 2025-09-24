/* Network

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#include <string.h>
#include <stdint.h>
#include <sys/param.h>
#include <limits.h>

#include "esp_event.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "nvs_flash.h"

#include "network.h"

#define TAG "NETWORK"

static network_backend_t preferred_backend =
#if CONFIG_NETWORK_USE_ETHERNET
    NETWORK_BACKEND_ETHERNET;
#elif CONFIG_NETWORK_PREFERRED_MODEM
    NETWORK_BACKEND_MODEM;
#else
    NETWORK_BACKEND_WIFI;
#endif

static network_backend_t active_backend = NETWORK_BACKEND_NONE;
static bool network_connected = false;
static network_connect_cb connect_cb = NULL;

#ifdef CONFIG_NETWORK_USE_ETHERNET

#include "esp_eth.h"
#include "ethernet_init.h"

static void set_connection_state(bool connected)
{
    active_backend = connected ? NETWORK_BACKEND_ETHERNET : NETWORK_BACKEND_NONE;
    if (network_connected != connected) {
        network_connected = connected;
        if (connect_cb) {
            connect_cb(connected);
        }
    }
}

static void eth_event_handler(void *arg, esp_event_base_t event_base,
                              int32_t event_id, void *event_data)
{
    uint8_t mac_addr[6] = { 0 };
    esp_eth_handle_t eth_handle = *(esp_eth_handle_t *)event_data;

    switch (event_id) {
        case ETHERNET_EVENT_CONNECTED:
            esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr);
            ESP_LOGI(TAG, "Ethernet Link Up");
            ESP_LOGI(TAG, "Ethernet HW Addr %02x:%02x:%02x:%02x:%02x:%02x",
                     mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
            break;
        case ETHERNET_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "Ethernet Link Down");
            set_connection_state(false);
            break;
        case ETHERNET_EVENT_START:
            ESP_LOGI(TAG, "Ethernet Started");
            break;
        case ETHERNET_EVENT_STOP:
            ESP_LOGI(TAG, "Ethernet Stopped");
            set_connection_state(false);
            break;
        default:
            break;
    }
}

static void got_ip_event_handler(void *arg, esp_event_base_t event_base,
                                 int32_t event_id, void *event_data)
{
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    const esp_netif_ip_info_t *ip_info = &event->ip_info;

    ESP_LOGI(TAG, "Ethernet Got IP Address");
    ESP_LOGI(TAG, "~~~~~~~~~~~");
    ESP_LOGI(TAG, "ETHIP:" IPSTR, IP2STR(&ip_info->ip));
    ESP_LOGI(TAG, "ETHMASK:" IPSTR, IP2STR(&ip_info->netmask));
    ESP_LOGI(TAG, "ETHGW:" IPSTR, IP2STR(&ip_info->gw));
    ESP_LOGI(TAG, "~~~~~~~~~~~");
    set_connection_state(true);
}

int network_init(const char *ssid, const char *password, network_connect_cb cb)
{
    (void)ssid;
    (void)password;
    esp_eth_handle_t *eth_handles = NULL;
    uint8_t eth_port_cnt = 0;
    ESP_ERROR_CHECK(example_eth_init(&eth_handles, &eth_port_cnt));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    if (eth_port_cnt == 1) {
        esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
        esp_netif_t *eth_netif = esp_netif_new(&cfg);
        ESP_ERROR_CHECK(esp_netif_attach(eth_netif, esp_eth_new_netif_glue(eth_handles[0])));
    }

    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &got_ip_event_handler, NULL));

    connect_cb = cb;
    preferred_backend = NETWORK_BACKEND_ETHERNET;
    set_connection_state(false);
    return 0;
}

int network_get_mac(uint8_t mac[6])
{
    esp_read_mac(mac, ESP_MAC_ETH);
    return 0;
}

bool network_is_connected(void)
{
    return network_connected;
}

int network_connect_wifi(const char *ssid, const char *password)
{
    (void)ssid;
    (void)password;
    return -1;
}

int network_set_auto_connect(bool enable)
{
    (void)enable;
    return 0;
}

bool network_get_auto_connect(void)
{
    return false;
}

network_backend_t network_get_active_backend(void)
{
    return active_backend;
}

network_backend_t network_get_preferred_backend(void)
{
    return preferred_backend;
}

int network_set_preferred_backend(network_backend_t backend)
{
    if (backend != NETWORK_BACKEND_ETHERNET) {
        return -1;
    }
    preferred_backend = backend;
    return 0;
}

#ifdef CONFIG_NETWORK_USE_MODEM
int network_get_modem_signal(int *rssi, int *ber)
{
    (void)rssi;
    (void)ber;
    return -1;
}

bool network_modem_is_connected(void)
{
    return false;
}
#endif

#else /* !CONFIG_NETWORK_USE_ETHERNET */

#include <esp_wifi.h>

#ifdef CONFIG_NETWORK_USE_MODEM
#include "usbh_modem_board.h"
#endif

#define PART_NAME      "wifi-set"
#define WIFI_SSID_KEY  "ssid"
#define WIFI_PSW_KEY   "psw"
#define WIFI_AUTO_KEY  "auto"

static bool base_initialized = false;
static bool wifi_initialized = false;
static bool wifi_connected_flag = false;
static bool wifi_started = false;
static bool s_auto_connect = true;
static bool s_connect_requested = true;
static esp_event_handler_instance_t wifi_any_id_handler;
static esp_event_handler_instance_t wifi_got_ip_handler;
static esp_netif_t *wifi_netif = NULL;
static wifi_config_t wifi_config = { 0 };

#ifdef CONFIG_NETWORK_USE_MODEM
static bool modem_initialized = false;
static bool modem_connected_flag = false;
static int modem_cached_rssi_dbm = INT_MIN;
static int modem_cached_ber = 0;
static bool modem_signal_valid = false;
#endif

#ifdef CONFIG_NETWORK_USE_MODEM
static void modem_cache_update_from_csq(int csq, int ber)
{
    if (csq == 99 || csq < 0) {
        ESP_LOGW(TAG, "CSQ invalid: %d", csq);
        return;
    }
    int dbm = -113 + (csq * 2);
    modem_cached_rssi_dbm = dbm;
    modem_cached_ber = ber;
    modem_signal_valid = true;
    ESP_LOGI(TAG, "Cached modem signal: CSQ=%d -> %d dBm, BER=%d", csq, dbm, ber);
}

static void modem_try_poll_signal(const char *reason, bool warn_on_fail)
{
    int csq = 0;
    int ber = 0;
    esp_err_t err = modem_board_get_signal_quality(&csq, &ber);
    if (err == ESP_OK && csq != 99) {
        modem_cache_update_from_csq(csq, ber);
    } else if (warn_on_fail) {
        ESP_LOGW(TAG, "Failed to poll modem signal (%s): %s", reason ? reason : "", esp_err_to_name(err));
    } else {
        ESP_LOGD(TAG, "Failed to poll modem signal (%s): %s", reason ? reason : "", esp_err_to_name(err));
    }
}
#endif

static void update_connection_state(void)
{
    bool connected = false;
    network_backend_t backend = NETWORK_BACKEND_NONE;

    ESP_LOGI(TAG,
             "update_connection_state: pref=%d modem(init=%d conn=%d) wifi(init=%d conn=%d)",
             preferred_backend,
#ifdef CONFIG_NETWORK_USE_MODEM
             modem_initialized, modem_connected_flag,
#else
             0, 0,
#endif
             wifi_initialized, wifi_connected_flag);

#ifdef CONFIG_NETWORK_USE_MODEM
    if (preferred_backend == NETWORK_BACKEND_MODEM) {
        if (modem_initialized && modem_connected_flag) {
            connected = true;
            backend = NETWORK_BACKEND_MODEM;
        } else if (wifi_initialized && wifi_connected_flag) {
            connected = true;
            backend = NETWORK_BACKEND_WIFI;
        }
    } else
#endif
    {
        if (wifi_initialized && wifi_connected_flag) {
            connected = true;
            backend = NETWORK_BACKEND_WIFI;
        }
#ifdef CONFIG_NETWORK_USE_MODEM
        else if (modem_initialized && modem_connected_flag) {
            connected = true;
            backend = NETWORK_BACKEND_MODEM;
        }
#endif
    }

#ifdef CONFIG_NETWORK_USE_MODEM
    if (!connected && modem_initialized && modem_connected_flag) {
        connected = true;
        backend = NETWORK_BACKEND_MODEM;
    }
#endif
    if (!connected && wifi_initialized && wifi_connected_flag) {
        connected = true;
        backend = NETWORK_BACKEND_WIFI;
    }

    active_backend = backend;
    if (network_connected != connected) {
        network_connected = connected;
        ESP_LOGI(TAG, "Network state -> %s (backend=%d)", connected ? "up" : "down", backend);
        if (connect_cb) {
            connect_cb(connected);
        }
    }
}

static void ensure_base_init(void)
{
    if (base_initialized) {
        return;
    }
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(ret);
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    base_initialized = true;
}

static bool load_from_nvs(void)
{
    nvs_handle_t wifi_nvs = 0;
    bool load_ok = false;
    if (nvs_open(PART_NAME, NVS_READWRITE, &wifi_nvs) == ESP_OK) {
        uint8_t auto_flag = 0;
        if (nvs_get_u8(wifi_nvs, WIFI_AUTO_KEY, &auto_flag) == ESP_OK) {
            s_auto_connect = auto_flag != 0;
        }
        size_t size = sizeof(wifi_config.sta.ssid);
        if (nvs_get_str(wifi_nvs, WIFI_SSID_KEY, (char *)wifi_config.sta.ssid, &size) == ESP_OK) {
            wifi_config.sta.ssid[size] = '\0';
            size = sizeof(wifi_config.sta.password);
            if (nvs_get_str(wifi_nvs, WIFI_PSW_KEY, (char *)wifi_config.sta.password, &size) == ESP_OK) {
                wifi_config.sta.password[size] = '\0';
                load_ok = true;
            }
        }
        nvs_close(wifi_nvs);
    }
    return load_ok;
}

static void store_to_nvs(void)
{
    nvs_handle_t wifi_nvs = 0;
    if (nvs_open(PART_NAME, NVS_READWRITE, &wifi_nvs) == ESP_OK) {
        nvs_set_str(wifi_nvs, WIFI_SSID_KEY, (char *)wifi_config.sta.ssid);
        nvs_set_str(wifi_nvs, WIFI_PSW_KEY, (char *)wifi_config.sta.password);
        nvs_set_u8(wifi_nvs, WIFI_AUTO_KEY, s_auto_connect ? 1 : 0);
        nvs_commit(wifi_nvs);
        nvs_close(wifi_nvs);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (s_connect_requested) {
            esp_wifi_connect();
        } else {
            ESP_LOGI(TAG, "Wi-Fi STA started, auto-connect disabled");
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_connected_flag = false;
        update_connection_state();
        if (s_connect_requested) {
            esp_wifi_connect();
            ESP_LOGI(TAG, "Retry connect AP");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
        wifi_connected_flag = true;
        update_connection_state();
        store_to_nvs();
    }
}

static int wifi_backend_init(const char *ssid, const char *password, bool autostart)
{
    ESP_LOGI(TAG, "wifi_backend_init autostart=%d", autostart);
    ensure_base_init();
    if (!wifi_netif) {
        wifi_netif = esp_netif_create_default_wifi_sta();
    }
    if (!wifi_initialized) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&cfg));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                            &wifi_event_handler, NULL, &wifi_any_id_handler));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                            &wifi_event_handler, NULL, &wifi_got_ip_handler));
        wifi_initialized = true;
    }

    bool updated = false;
    if (ssid && ssid[0]) {
        size_t len = MIN(sizeof(wifi_config.sta.ssid) - 1, strlen(ssid));
        memcpy(wifi_config.sta.ssid, ssid, len);
        wifi_config.sta.ssid[len] = '\0';
        updated = true;
    }
    if (password && password[0]) {
        size_t len = MIN(sizeof(wifi_config.sta.password) - 1, strlen(password));
        memcpy(wifi_config.sta.password, password, len);
        wifi_config.sta.password[len] = '\0';
        updated = true;
    }
    if (!updated) {
        load_from_nvs();
    }

    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    s_connect_requested = autostart ? s_auto_connect : false;

    if (autostart && s_connect_requested) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
        esp_wifi_set_ps(WIFI_PS_NONE);
        ESP_ERROR_CHECK(esp_wifi_start());
        wifi_started = true;
    }

    update_connection_state();
    return 0;
}

#ifdef CONFIG_NETWORK_USE_MODEM
static void modem_event_handler(void *arg, esp_event_base_t event_base,
                                int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;
    (void)event_data;
    ESP_LOGI(TAG, "Modem event id=%ld", (long)event_id);
    switch (event_id) {
        case MODEM_EVENT_DTE_CONN:
        case MODEM_EVENT_SIMCARD_CONN:
            modem_try_poll_signal("event", false);
            break;
        case MODEM_EVENT_NET_CONN:
            ESP_LOGI(TAG, "Modem PPP connected");
            modem_connected_flag = true;
            update_connection_state();
            break;
        case MODEM_EVENT_NET_DISCONN:
            ESP_LOGW(TAG, "Modem PPP disconnected");
            modem_connected_flag = false;
            update_connection_state();
            modem_try_poll_signal("ppp-down", false);
            break;
        default:
            break;
    }
}

static esp_err_t modem_backend_init(void)
{
    if (modem_initialized) {
        return ESP_OK;
    }
    ensure_base_init();
    modem_config_t modem_cfg = MODEM_DEFAULT_CONFIG();
    modem_cfg.handler = modem_event_handler;
    esp_err_t err = modem_board_init(&modem_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "modem_board_init failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_ERROR_CHECK(esp_event_handler_register(MODEM_BOARD_EVENT, ESP_EVENT_ANY_ID, modem_event_handler, NULL));
#ifdef CONFIG_MODEM_PPP_APN
    modem_board_set_apn(CONFIG_MODEM_PPP_APN, false);
#endif
    modem_initialized = true;
    modem_board_ppp_auto_connect(true);
    modem_try_poll_signal("init", false);
    update_connection_state();
    return ESP_OK;
}
#endif

int network_init(const char *ssid, const char *password, network_connect_cb cb)
{
    connect_cb = cb;
#ifdef CONFIG_NETWORK_USE_MODEM
    esp_err_t modem_err = modem_backend_init();
    ESP_LOGI(TAG, "network_init: modem_err=%s preferred=%d", esp_err_to_name(modem_err), preferred_backend);
    if (modem_err == ESP_OK && preferred_backend == NETWORK_BACKEND_MODEM) {
        wifi_backend_init(ssid, password, false);
        return 0;
    }
    if (modem_err != ESP_OK) {
        ESP_LOGW(TAG, "Modem init failed (%s), using Wi-Fi", esp_err_to_name(modem_err));
        preferred_backend = NETWORK_BACKEND_WIFI;
    }
    wifi_backend_init(ssid, password, true);
    return 0;
#else
    preferred_backend = NETWORK_BACKEND_WIFI;
    return wifi_backend_init(ssid, password, true);
#endif
}

int network_get_mac(uint8_t mac[6])
{
    if (wifi_initialized && esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK) {
        return 0;
    }
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    return 0;
}

bool network_is_connected(void)
{
    return network_connected;
}

int network_connect_wifi(const char *ssid, const char *password)
{
    preferred_backend = NETWORK_BACKEND_WIFI;
    wifi_backend_init(ssid, password, true);
    s_connect_requested = true;
    if (wifi_started) {
        esp_wifi_disconnect();
        esp_wifi_stop();
    }
    esp_wifi_set_mode(WIFI_MODE_STA);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_started = true;
    return 0;
}

int network_set_auto_connect(bool enable)
{
    s_auto_connect = enable;
    store_to_nvs();
    if (!enable && wifi_started) {
        s_connect_requested = false;
        esp_wifi_disconnect();
    }
    if (enable && wifi_initialized && !wifi_started && preferred_backend == NETWORK_BACKEND_WIFI) {
        wifi_backend_init(NULL, NULL, true);
    }
    return 0;
}

bool network_get_auto_connect(void)
{
    return s_auto_connect;
}

int network_get_wifi_signal(int *rssi)
{
#if defined(CONFIG_NETWORK_USE_ETHERNET) && !defined(CONFIG_NETWORK_USE_MODEM)
    (void)rssi;
    return -1;
#else
    if (!wifi_initialized || !wifi_connected_flag) {
        return -1;
    }
    wifi_ap_record_t ap = { 0 };
    esp_err_t err = esp_wifi_sta_get_ap_info(&ap);
    if (err != ESP_OK) {
        return -1;
    }
    if (rssi) {
        *rssi = ap.rssi;
    }
    return 0;
#endif
}

network_backend_t network_get_active_backend(void)
{
    return active_backend;
}

network_backend_t network_get_preferred_backend(void)
{
    return preferred_backend;
}

int network_set_preferred_backend(network_backend_t backend)
{
    if (backend == preferred_backend) {
        ESP_LOGI(TAG, "preferred backend unchanged (%d)", backend);
        return 0;
    }
    if (backend == NETWORK_BACKEND_WIFI) {
        ESP_LOGI(TAG, "Switch preferred backend to Wi-Fi");
        preferred_backend = backend;
        if (!wifi_initialized) {
            wifi_backend_init(NULL, NULL, true);
        }
        update_connection_state();
        return 0;
    }
#ifdef CONFIG_NETWORK_USE_MODEM
    if (backend == NETWORK_BACKEND_MODEM) {
        ESP_LOGI(TAG, "Switch preferred backend to Modem");
        if (modem_backend_init() == ESP_OK) {
            preferred_backend = backend;
            update_connection_state();
            return 0;
        }
        return -1;
    }
#endif
    return -1;
}

#ifdef CONFIG_NETWORK_USE_MODEM
int network_get_modem_signal(int *rssi, int *ber)
{
    if (!modem_initialized) {
        ESP_LOGW(TAG, "Modem signal requested but modem not initialized");
        return -1;
    }

    if (!modem_connected_flag) {
        int local_csq = 0;
        int local_ber = 0;
        if (modem_board_get_signal_quality(&local_csq, &local_ber) == ESP_OK) {
            modem_cache_update_from_csq(local_csq, local_ber);
        } else {
            ESP_LOGW(TAG, "Failed to query modem signal (no PPP)");
        }
    } else {
        if (!modem_signal_valid) {
            modem_try_poll_signal("cached", false);
        }
    }

    if (!modem_signal_valid) {
        ESP_LOGW(TAG, "Modem signal not available yet");
        return -1;
    }

    if (rssi) {
        *rssi = modem_cached_rssi_dbm;
    }
    if (ber) {
        *ber = modem_cached_ber;
    }
    ESP_LOGI(TAG, "Returning modem signal: %d dBm, BER=%d", modem_cached_rssi_dbm, modem_cached_ber);
    return 0;
}

bool network_modem_is_connected(void)
{
    return modem_initialized && modem_connected_flag;
}
#else
int network_get_modem_signal(int *rssi, int *ber)
{
    (void)rssi;
    (void)ber;
    return -1;
}

bool network_modem_is_connected(void)
{
    return false;
}
#endif

#endif /* CONFIG_NETWORK_USE_ETHERNET */
