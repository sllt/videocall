/*
 * IoT bootstrap + MQTT integration for uu-shequ things platform.
 */

#include "iot_client.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <inttypes.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_efuse.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_https_ota.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "common.h"
#include "network.h"
#include "lvgl_home.h"
#include "intercom_ui/intercom_ui.h"

#define TAG "IOT_CLIENT"

#define BOOTSTRAP_URL "https://things.uu-shequ.com/api/doorbell/bootstrap"
#define BASIC_AUTH_HEADER "Basic SlVaUXFsbWJIa0NrY0xkS2FqV1pKdkZvanFOZUZGdGU6SENLcGxOSENBbGZqU0xOdkhrRHRhSUFRTWFjWU1jQ3NuT1pod2luaFRxb1RhZGtzSmR4bE1Bb0l2d1JUV0N3VA=="

#define CREDENTIALS_NAMESPACE "iot-cred"
#define KEY_DEVICE_ID   "deviceId"
#define KEY_DEVICE_SEC  "deviceSecret"
#define KEY_PRODUCT_KEY "productKey"

typedef struct {
    char device_id[64];
    char device_secret[64];
    char product_key[32];
} iot_credentials_t;

typedef struct {
    char   *buf;
    size_t  len;
    size_t  cap;
} http_resp_buf_t;

static const char *s_service_ids[] = {
    "setSoundEnabled",
    "setRingVolume",
    "setIceMode",
    "setNetworkMode",
    "joinRoom",
    "connectWifi",
    "restart",
    "hangupCall",
};

static const char *OTA_UPGRADE_TOPIC_FMT = "/sys/%s/%s/ota/upgrade";
#define PROP_NAMESPACE "iot-props"
#define KEY_NETWORK_MODE "networkMode"
#define KEY_ICE_MODE "iceMode"

static esp_mqtt_client_handle_t s_mqtt = NULL;
static TaskHandle_t             s_worker_task = NULL;
static TaskHandle_t             s_ota_task = NULL;
static TaskHandle_t             s_property_task = NULL;
static TaskHandle_t             s_alarm_task = NULL;
static QueueHandle_t            s_alarm_queue = NULL;
static bool                     s_stop_worker = false;
static SemaphoreHandle_t        s_mutex;
static bool                     s_mqtt_connected = false;
static bool                     s_mqtt_needs_restart = false;  // 标志需要重启MQTT

#define OPEN_DOOR_COOLDOWN_US (3000LL * 1000)
extern const uint8_t door_sound_start[] asm("_binary_door_aac_start");
extern const uint8_t door_sound_end[] asm("_binary_door_aac_end");
static int64_t s_last_open_door_attempt_us = 0;

static iot_credentials_t s_credentials = { 0 };
static bool              s_has_credentials = false;
static bool              s_props_loaded = false;
static int               s_network_mode =
#if CONFIG_NETWORK_PREFERRED_MODEM
    1;
#else
    0;
#endif
static int               s_ice_mode = 0;

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data);
static esp_err_t mqtt_start(void);
static esp_err_t http_event_handler(esp_http_client_event_t *evt);
static void handle_service_call(const char *service_id, const char *payload, int payload_len);
static void send_service_response(const char *service_id, const char *request_id, cJSON *data, bool success, const char *message);
static void restart_task(void *arg);
static void handle_ota_upgrade(const char *payload, int payload_len);
static void send_ota_reply(const char *request_id, int code, const char *message);
static void ota_download_task(void *arg);
static void property_report_task(void *arg);
static void schedule_property_report(bool immediate);
static void load_property_state(void);
static void save_property_value(const char *key, int value);
static void publish_properties(void);
static void alarm_task(void *arg);
static void ensure_alarm_worker(void);
static void play_open_door_success_sound(void);
static esp_err_t send_alarm_report(iot_alarm_sensor_type_t type);
static const char *alarm_sensor_to_string(iot_alarm_sensor_type_t type);
static esp_err_t perform_simple_post(const char *url_path, const char *body, int body_len);

typedef struct {
    char request_id[64];
    char url[256];
    char version[64];
    char task_id[64];
} ota_request_t;

typedef struct {
    iot_alarm_sensor_type_t type;
} alarm_event_t;

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    if (!evt->user_data) {
        return ESP_OK;
    }
    http_resp_buf_t *ctx = (http_resp_buf_t *)evt->user_data;
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
            if (evt->data_len > 0) {
                size_t needed = ctx->len + evt->data_len + 1;
                if (needed > ctx->cap) {
                    size_t new_cap = ctx->cap ? ctx->cap : 512;
                    while (new_cap < needed) {
                        new_cap *= 2;
                    }
                    char *tmp = realloc(ctx->buf, new_cap);
                    if (!tmp) {
                        ESP_LOGE(TAG, "No memory expanding HTTP buffer");
                        return ESP_FAIL;
                    }
                    ctx->buf = tmp;
                    ctx->cap = new_cap;
                }
                memcpy(ctx->buf + ctx->len, evt->data, evt->data_len);
                ctx->len += evt->data_len;
            }
            break;
        default:
            break;
    }
    return ESP_OK;
}

static const char *get_mac_string_internal(void)
{
    static bool init = false;
    static char mac_str[13];
    if (!init) {
        uint8_t mac[6] = { 0 };
        esp_err_t err = esp_efuse_mac_get_default(mac);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to read base MAC from efuse: %s", esp_err_to_name(err));
            memset(mac, 0, sizeof(mac));
        }
        snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        ESP_LOGI(TAG, "Unique MAC: %s", mac_str);
        init = true;
    }
    return mac_str;
}

const char *iot_get_unique_mac(void)
{
    return get_mac_string_internal();
}

static void credentials_save_to_nvs(const iot_credentials_t *creds)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(CREDENTIALS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS open fail: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_str(handle, KEY_DEVICE_ID, creds->device_id);
    if (err == ESP_OK) err = nvs_set_str(handle, KEY_DEVICE_SEC, creds->device_secret);
    if (err == ESP_OK) err = nvs_set_str(handle, KEY_PRODUCT_KEY, creds->product_key);
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to commit credentials: %s", esp_err_to_name(err));
    }
    nvs_close(handle);
}

static bool credentials_load_from_nvs(iot_credentials_t *out)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(CREDENTIALS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return false;
    }
    size_t len = sizeof(out->device_id);
    err = nvs_get_str(handle, KEY_DEVICE_ID, out->device_id, &len);
    if (err != ESP_OK) {
        nvs_close(handle);
        return false;
    }
    len = sizeof(out->device_secret);
    err = nvs_get_str(handle, KEY_DEVICE_SEC, out->device_secret, &len);
    if (err != ESP_OK) {
        nvs_close(handle);
        return false;
    }
    len = sizeof(out->product_key);
    err = nvs_get_str(handle, KEY_PRODUCT_KEY, out->product_key, &len);
    nvs_close(handle);
    return err == ESP_OK;
}

static esp_err_t bootstrap_request(iot_credentials_t *out)
{
    http_resp_buf_t resp_buf = { 0 };
    esp_http_client_config_t cfg = {
        .url = BOOTSTRAP_URL,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .event_handler = http_event_handler,
        .user_data = &resp_buf,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "Failed to init HTTP client");
        return ESP_FAIL;
    }

    char body[64];
    snprintf(body, sizeof(body), "{\"macAddress\":\"%s\"}", iot_get_unique_mac());

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", BASIC_AUTH_HEADER);
    esp_http_client_set_post_field(client, body, strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Bootstrap request failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "Bootstrap HTTP status %d", status);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    esp_http_client_cleanup(client);
    if (resp_buf.cap == 0 || resp_buf.len == 0) {
        ESP_LOGE(TAG, "Bootstrap empty response");
        free(resp_buf.buf);
        return ESP_FAIL;
    }
    resp_buf.buf[resp_buf.len] = '\0';

    cJSON *root = cJSON_Parse(resp_buf.buf);
    if (!root) {
        ESP_LOGE(TAG, "Bootstrap JSON parse fail");
        free(resp_buf.buf);
        return ESP_FAIL;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    cJSON *msg  = cJSON_GetObjectItem(root, "message");
    if (!cJSON_IsNumber(code) || code->valueint != 0) {
        const char *text = msg && cJSON_IsString(msg) ? msg->valuestring : "unknown";
        ESP_LOGE(TAG, "Bootstrap failed: %s", text);
        cJSON_Delete(root);
        free(resp_buf.buf);
        return ESP_FAIL;
    }
    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (!cJSON_IsObject(data)) {
        ESP_LOGE(TAG, "Bootstrap response missing data: %s", resp_buf.buf);
        cJSON_Delete(root);
        free(resp_buf.buf);
        return ESP_FAIL;
    }
    const char *device_id = cJSON_GetStringValue(cJSON_GetObjectItem(data, "deviceId"));
    const char *device_secret = cJSON_GetStringValue(cJSON_GetObjectItem(data, "deviceSecret"));
    const char *product_key = cJSON_GetStringValue(cJSON_GetObjectItem(data, "productKey"));
    if (!device_id || !device_secret || !product_key) {
        ESP_LOGE(TAG, "Bootstrap response incomplete: %s", resp_buf.buf);
        cJSON_Delete(root);
        free(resp_buf.buf);
        return ESP_FAIL;
    }
    strlcpy(out->device_id, device_id, sizeof(out->device_id));
    strlcpy(out->device_secret, device_secret, sizeof(out->device_secret));
    strlcpy(out->product_key, product_key, sizeof(out->product_key));

    cJSON_Delete(root);
    free(resp_buf.buf);
    ESP_LOGI(TAG, "Bootstrap success: deviceId=%s", out->device_id);
    return ESP_OK;
}

static esp_err_t ensure_credentials(void)
{
    if (s_has_credentials) {
        return ESP_OK;
    }
    // 总是调用bootstrap获取最新配置，避免服务器配置变更后本地缓存失效
    ESP_LOGI(TAG, "Requesting latest IoT credentials from bootstrap");
    esp_err_t err = bootstrap_request(&s_credentials);
    if (err == ESP_OK) {
        credentials_save_to_nvs(&s_credentials);
        s_has_credentials = true;
        return ESP_OK;
    }

    // Bootstrap失败时尝试使用NVS缓存作为降级方案
    ESP_LOGW(TAG, "Bootstrap failed, trying cached credentials");
    if (credentials_load_from_nvs(&s_credentials)) {
        s_has_credentials = true;
        ESP_LOGI(TAG, "Using cached IoT credentials from NVS (may be outdated)");
        return ESP_OK;
    }

    return err;
}

static void mqtt_stop_internal(void)
{
    if (s_mqtt) {
        ESP_LOGI(TAG, "Stopping MQTT client");
        esp_mqtt_client_unregister_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event_handler);
        esp_mqtt_client_stop(s_mqtt);
        esp_mqtt_client_destroy(s_mqtt);
        s_mqtt = NULL;
        s_mqtt_connected = false;
    }
}

// 独立任务处理MQTT重启,避免在MQTT回调中停止客户端导致死锁
static void mqtt_restart_task(void *arg)
{
    ESP_LOGI(TAG, "MQTT restart task started");
    // 等待断开完成
    vTaskDelay(pdMS_TO_TICKS(1000));

    // 停止旧客户端
    mqtt_stop_internal();

    // 短暂延迟
    vTaskDelay(pdMS_TO_TICKS(500));

    // 启动新客户端
    mqtt_start();

    s_mqtt_needs_restart = false;
    ESP_LOGI(TAG, "MQTT restart task completed");
    vTaskDelete(NULL);
}

static esp_err_t mqtt_start(void)
{
    ESP_LOGI(TAG, "mqtt_start() called, s_mqtt=%p, s_mqtt_needs_restart=%d", s_mqtt, s_mqtt_needs_restart);

    // 如果MQTT客户端已存在,标记需要重启并创建独立任务处理(避免死锁)
    if (s_mqtt) {
        if (s_mqtt_needs_restart) {
            ESP_LOGI(TAG, "MQTT restart already in progress");
            return ESP_OK;
        }
        ESP_LOGI(TAG, "MQTT already running, scheduling restart");
        s_mqtt_needs_restart = true;
        // 创建独立任务处理重启
        BaseType_t ret = xTaskCreate(mqtt_restart_task, "mqtt_restart", 4096, NULL, 5, NULL);
        ESP_LOGI(TAG, "Created mqtt_restart_task, ret=%d", ret);
        return ESP_OK;
    }

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = "mqtt://things.uu-shequ.com:1883",
        .credentials.username = s_credentials.device_id,
        .credentials.client_id = s_credentials.device_id,
        .credentials.authentication.password = s_credentials.device_secret,
        .session.keepalive = 60,
        .session.disable_clean_session = false,
        .network.timeout_ms = 30000,
        .network.disable_auto_reconnect = false,
        .buffer.size = 2048,
        .buffer.out_size = 2048,
    };
    ESP_LOGI(TAG, "MQTT init with client_id: %s", s_credentials.device_id);
    s_mqtt = esp_mqtt_client_init(&cfg);
    if (!s_mqtt) {
        ESP_LOGE(TAG, "Failed to init MQTT client");
        return ESP_FAIL;
    }
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_err_t err = esp_mqtt_client_start(s_mqtt);
    ESP_LOGI(TAG, "esp_mqtt_client_start returned: %s", esp_err_to_name(err));
    return err;
}

static void subscribe_service_topics(void)
{
    if (!s_mqtt) {
        return;
    }
    for (size_t i = 0; i < sizeof(s_service_ids) / sizeof(s_service_ids[0]); ++i) {
        char topic[128];
        snprintf(topic, sizeof(topic), "/sys/%s/%s/thing/service/%s/call",
                 s_credentials.product_key, s_credentials.device_id, s_service_ids[i]);
        int msg_id = esp_mqtt_client_subscribe(s_mqtt, topic, 1);  // QoS=1,确保控制指令可靠送达
        ESP_LOGI(TAG, "Subscribe %s (msg_id=%d)", topic, msg_id);
    }
    char ota_topic[128];
    snprintf(ota_topic, sizeof(ota_topic), OTA_UPGRADE_TOPIC_FMT,
             s_credentials.product_key, s_credentials.device_id);
    int ota_id = esp_mqtt_client_subscribe(s_mqtt, ota_topic, 1);  // QoS=1,确保OTA指令可靠送达
    ESP_LOGI(TAG, "Subscribe %s (msg_id=%d)", ota_topic, ota_id);
}

static esp_err_t handle_mqtt_event(esp_mqtt_event_handle_t event)
{
    ESP_LOGI(TAG, "MQTT event: %d", event->event_id);  // 添加所有事件的日志
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            s_mqtt_connected = true;
            ESP_LOGI(TAG, "MQTT connected (session_present=%d)", event->session_present);
            subscribe_service_topics();
            schedule_property_report(true);
            break;
        case MQTT_EVENT_DISCONNECTED:
            s_mqtt_connected = false;
            ESP_LOGW(TAG, "MQTT disconnected");
            break;
        case MQTT_EVENT_SUBSCRIBED:
            ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_UNSUBSCRIBED:
            ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "MQTT_EVENT_ERROR, error_type=%d", event->error_handle->error_type);
            if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
                ESP_LOGE(TAG, "  TCP transport error: %d", event->error_handle->esp_transport_sock_errno);
            }
            break;
        case MQTT_EVENT_DATA:
            if (event->topic && event->topic_len > 0) {
                char topic_buf[event->topic_len + 1];
                memcpy(topic_buf, event->topic, event->topic_len);
                topic_buf[event->topic_len] = '\0';
                const char *pattern = "/thing/service/";
                const char *ota_pattern = "/ota/upgrade";
                char *svc = strstr(topic_buf, pattern);
                if (svc) {
                    svc += strlen(pattern);
                    char *end = strchr(svc, '/');
                    if (end && strncmp(end, "/call", 5) == 0) {
                        size_t id_len = end - svc;
                        if (id_len < 64) {
                            char service_id[64];
                            memcpy(service_id, svc, id_len);
                            service_id[id_len] = '\0';
                            handle_service_call(service_id, event->data, event->data_len);
                            break;
                        }
                    }
                } else if (strstr(topic_buf, ota_pattern)) {
                    handle_ota_upgrade(event->data, event->data_len);
                    break;
                }
            }
            ESP_LOGI(TAG, "MQTT data on %.*s: %.*s",
                     event->topic_len, event->topic,
                     event->data_len, event->data);
            break;
        default:
            break;
    }
    return ESP_OK;
}

static void send_ota_reply(const char *request_id, int code, const char *message)
{
    if (!s_mqtt) {
        return;
    }
    char topic[128];
    snprintf(topic, sizeof(topic), "/sys/%s/%s/ota/upgrade_reply",
             s_credentials.product_key, s_credentials.device_id);
    cJSON *root = cJSON_CreateObject();
    if (request_id && request_id[0]) {
        cJSON_AddStringToObject(root, "id", request_id);
    }
    cJSON_AddNumberToObject(root, "code", code);
    cJSON_AddStringToObject(root, "message", message ? message : "OK");
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!payload) {
        return;
    }
    int msg_id = esp_mqtt_client_enqueue(s_mqtt, topic, payload, 0, 1, 0, true);  // QoS=1,确保OTA响应可靠
    ESP_LOGI(TAG, "OTA reply (msg_id=%d) -> %s", msg_id, payload);
    free(payload);
}

static void ota_download_task(void *arg)
{
    ota_request_t *req = (ota_request_t *)arg;
    esp_http_client_config_t http_cfg = {
        .url = req->url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .keep_alive_enable = true,
    };
#ifdef CONFIG_OTA_ALLOW_HTTP
    if (strncasecmp(req->url, "http://", 7) == 0) {
        http_cfg.crt_bundle_attach = NULL;
    }
#endif
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };
    lvgl_home_enter_ota_mode();
    ESP_LOGI(TAG, "Starting OTA download: %s", req->url);
    esp_err_t ret = esp_https_ota(&ota_cfg);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "OTA success, restarting");
        send_ota_reply(req->request_id, 200, "upgrade success");
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    } else {
        ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(ret));
        lvgl_home_exit_ota_mode();
        send_ota_reply(req->request_id, 500, esp_err_to_name(ret));
    }
    free(req);
    s_ota_task = NULL;
    vTaskDelete(NULL);
}

static void handle_ota_upgrade(const char *payload, int payload_len)
{
    if (!payload || payload_len <= 0) {
        return;
    }
    char *json = malloc(payload_len + 1);
    if (!json) {
        ESP_LOGE(TAG, "No memory for OTA payload");
        return;
    }
    memcpy(json, payload, payload_len);
    json[payload_len] = '\0';
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGE(TAG, "Failed to parse OTA payload");
        free(json);
        return;
    }
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(root, "method"));
    if (!method || strcmp(method, "ota.upgrade") != 0) {
        ESP_LOGW(TAG, "Unsupported OTA method: %s", method ? method : "null");
        cJSON_Delete(root);
        free(json);
        return;
    }
    const char *req_id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    cJSON *params = cJSON_GetObjectItem(root, "params");
    const char *url = NULL;
    const char *task_id = NULL;
    const char *version = NULL;
    if (cJSON_IsObject(params)) {
        url = cJSON_GetStringValue(cJSON_GetObjectItem(params, "fileUrl"));
        task_id = cJSON_GetStringValue(cJSON_GetObjectItem(params, "taskId"));
        version = cJSON_GetStringValue(cJSON_GetObjectItem(params, "targetVersion"));
    }
    if (!url || !task_id) {
        send_ota_reply(req_id ? req_id : "", 500, "invalid params");
        cJSON_Delete(root);
        free(json);
        return;
    }
    if (s_ota_task) {
        send_ota_reply(req_id ? req_id : "", 500, "OTA in progress");
        cJSON_Delete(root);
        free(json);
        return;
    }
    ota_request_t *req = calloc(1, sizeof(ota_request_t));
    if (!req) {
        send_ota_reply(req_id ? req_id : "", 500, "no memory");
        cJSON_Delete(root);
        free(json);
        return;
    }
    if (req_id) {
        strlcpy(req->request_id, req_id, sizeof(req->request_id));
    }
    strlcpy(req->url, url, sizeof(req->url));
    if (task_id) {
        strlcpy(req->task_id, task_id, sizeof(req->task_id));
    }
    if (version) {
        strlcpy(req->version, version, sizeof(req->version));
    }
    if (xTaskCreate(ota_download_task, "ota_task", 8 * 1024, req, 5, &s_ota_task) != pdPASS) {
        free(req);
        send_ota_reply(req_id ? req_id : "", 500, "no memory");
    } else {
        send_ota_reply(req_id ? req_id : "", 200, "upgrade started");
    }
    cJSON_Delete(root);
    free(json);
}
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = event_data;
    handle_mqtt_event(event);
}

static void worker_task(void *arg)
{
    (void)arg;
    int attempts = 0;
    const int max_attempts = 3;
    while (!s_stop_worker && attempts < max_attempts) {
        if (ensure_credentials() == ESP_OK) {
            esp_err_t err = mqtt_start();
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "MQTT client started");
                break;
            } else {
                ESP_LOGE(TAG, "MQTT start failed: %s", esp_err_to_name(err));
            }
        }
        attempts++;
        if (attempts >= max_attempts) {
            ESP_LOGE(TAG, "Bootstrap retries exhausted (%d)", attempts);
            break;
        }
        ESP_LOGI(TAG, "Retry IoT bootstrap in 5s");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    s_worker_task = NULL;
    vTaskDelete(NULL);
}

static void send_service_response(const char *service_id, const char *request_id, cJSON *data, bool success, const char *message)
{
    if (!s_mqtt) {
        if (data) {
            cJSON_Delete(data);
        }
        return;
    }
    char topic[128];
    snprintf(topic, sizeof(topic), "/sys/%s/%s/thing/service/%s/call_reply",
             s_credentials.product_key, s_credentials.device_id, service_id);
    cJSON *root = cJSON_CreateObject();
    if (request_id && request_id[0]) {
        cJSON_AddStringToObject(root, "id", request_id);
    }
    cJSON_AddNumberToObject(root, "code", success ? 200 : 500);
    cJSON_AddStringToObject(root, "message", message ? message : (success ? "success" : "failed"));
    if (data) {
        cJSON_AddItemToObject(root, "data", data);
        data = NULL;
    }
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!payload) {
        return;
    }
    int msg_id = esp_mqtt_client_enqueue(s_mqtt, topic, payload, 0, 1, 0, true);  // QoS=1,确保服务响应可靠
    ESP_LOGI(TAG, "Service response %s (msg_id=%d) -> %s", service_id, msg_id, payload);
    free(payload);
}

static void load_property_state(void)
{
    if (s_props_loaded) {
        return;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PROP_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        uint8_t val = 0;
        if (nvs_get_u8(handle, KEY_NETWORK_MODE, &val) == ESP_OK) {
            s_network_mode = val;
        }
        if (nvs_get_u8(handle, KEY_ICE_MODE, &val) == ESP_OK) {
            s_ice_mode = val;
        }
        nvs_close(handle);
    }
    s_props_loaded = true;
}

static void save_property_value(const char *key, int value)
{
    nvs_handle_t handle;
    if (nvs_open(PROP_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_u8(handle, key, (uint8_t)value);
    nvs_commit(handle);
    nvs_close(handle);
}

static void publish_properties(void)
{
    if (!s_mqtt) {
        return;
    }
    // 加锁防止并发调用esp_mqtt_client_publish
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "Failed to acquire mutex for property publish");
        return;
    }

    load_property_state();
    char topic[128];
    snprintf(topic, sizeof(topic), "/sys/%s/%s/thing/property/post",
             s_credentials.product_key, s_credentials.device_id);
    cJSON *root = cJSON_CreateObject();
    char id_buf[32];
    uint32_t rand_id = esp_random();
    snprintf(id_buf, sizeof(id_buf), "%08" PRIX32, rand_id);
    cJSON_AddStringToObject(root, "method", "thing.property.post");
    cJSON_AddStringToObject(root, "id", id_buf);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "ringVolume", audio_get_volume_percent());
    cJSON_AddBoolToObject(params, "soundEnabled", sound_control_is_enabled());
    network_backend_t backend = network_get_active_backend();
    int current_mode = (backend == NETWORK_BACKEND_MODEM) ? 1 : 0;
    s_network_mode = current_mode;
    cJSON_AddNumberToObject(params, "networkMode", current_mode);
    cJSON_AddNumberToObject(params, "iceMode", s_ice_mode);
    const esp_app_desc_t *desc = esp_app_get_description();
    cJSON_AddStringToObject(params, "firmwareVersion", desc ? desc->version : "unknown");
    cJSON_AddItemToObject(root, "params", params);
    cJSON_AddStringToObject(root, "version", "1.0");
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!payload) {
        xSemaphoreGive(s_mutex);
        return;
    }
    int msg_id = esp_mqtt_client_enqueue(s_mqtt, topic, payload, 0, 0, 0, true);  // 非阻塞发送
    ESP_LOGI(TAG, "Property post (msg_id=%d) -> %s", msg_id, payload);
    free(payload);

    xSemaphoreGive(s_mutex);
}

static const char *alarm_sensor_to_string(iot_alarm_sensor_type_t type)
{
    switch (type) {
        case IOT_ALARM_SENSOR_EMERGENCY:
            return "emergency";
        case IOT_ALARM_SENSOR_INFRARED:
            return "infrared";
        case IOT_ALARM_SENSOR_GAS:
            return "gas";
        default:
            return NULL;
    }
}

static esp_err_t perform_simple_post(const char *url_path, const char *body, int body_len)
{
    char url[256];
    snprintf(url, sizeof(url), "https://things.uu-shequ.com%s", url_path);

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", BASIC_AUTH_HEADER);
    if (body && body_len > 0) {
        esp_http_client_set_post_field(client, body, body_len);
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(client);
        if (status != 200) {
            ESP_LOGE(TAG, "HTTP %s failed, status %d", url_path, status);
            err = ESP_FAIL;
        }
    } else {
        ESP_LOGE(TAG, "HTTP %s error: %s", url_path, esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    return err;
}

static esp_err_t send_alarm_report(iot_alarm_sensor_type_t type)
{
    const char *sensor = alarm_sensor_to_string(type);
    if (!sensor) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ensure_credentials();
    if (err != ESP_OK) {
        return err;
    }

    char body[64];
    int len = snprintf(body, sizeof(body), "{\"sensorType\":\"%s\"}", sensor);
    if (len < 0 || len >= (int)sizeof(body)) {
        return ESP_ERR_INVALID_SIZE;
    }

    char path[128];
    snprintf(path, sizeof(path), "/api/doorbell/%s/alarm/report", s_credentials.device_id);
    err = perform_simple_post(path, body, len);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Alarm report sent: %s", sensor);
    }
    return err;
}

static void alarm_task(void *arg)
{
    (void)arg;
    alarm_event_t evt;
    while (1) {
        if (xQueueReceive(s_alarm_queue, &evt, portMAX_DELAY) == pdTRUE) {
            int attempts = 0;
            esp_err_t err = ESP_FAIL;
            while (attempts < 3) {
                err = send_alarm_report(evt.type);
                if (err == ESP_OK) {
                    break;
                }
                attempts++;
                vTaskDelay(pdMS_TO_TICKS(2000));
            }
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Failed to send alarm after %d attempts", attempts);
            }
        }
    }
}

static void ensure_alarm_worker(void)
{
    if (!s_alarm_queue) {
        s_alarm_queue = xQueueCreate(8, sizeof(alarm_event_t));
        if (!s_alarm_queue) {
            ESP_LOGE(TAG, "Failed to create alarm queue");
            return;
        }
    }
    if (!s_alarm_task) {
        if (xTaskCreate(alarm_task, "iot_alarm", 4096, NULL, 5, &s_alarm_task) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create alarm task");
            s_alarm_task = NULL;
        }
    }
}

static void play_open_door_success_sound(void)
{
    // Check if WebRTC call is active to avoid audio sample rate conflict
    video_call_state_t state = video_call_get_state();
    if (state >= VIDEO_CALL_STATE_RINGING) {
        ESP_LOGI(TAG, "Skipping door sound - call in progress (state=%d)", state);
        return;
    }

    int size = (int)(door_sound_end - door_sound_start);
    if (size <= 0) {
        ESP_LOGW(TAG, "Door sound asset missing");
        return;
    }
    int ret = play_music(door_sound_start, size, 0);
    if (ret != 0) {
        ESP_LOGW(TAG, "Failed to play door sound (%d)", ret);
    }
}

esp_err_t iot_client_report_alarm(iot_alarm_sensor_type_t type)
{
    ensure_alarm_worker();
    if (!s_alarm_queue) {
        return ESP_FAIL;
    }
    alarm_event_t evt = { .type = type };
    if (xQueueSend(s_alarm_queue, &evt, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Alarm queue full, dropping event");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t iot_client_request_open_door(void)
{
    int64_t now = esp_timer_get_time();
    if (s_last_open_door_attempt_us != 0) {
        int64_t elapsed_us = now - s_last_open_door_attempt_us;
        if (elapsed_us >= 0 && elapsed_us < OPEN_DOOR_COOLDOWN_US) {
            ESP_LOGW(TAG, "Open-door request throttled (%" PRId64 " ms since last)", elapsed_us / 1000);
            return ESP_OK;
        }
    }

    esp_err_t err = ensure_credentials();
    if (err != ESP_OK) {
        return err;
    }

    s_last_open_door_attempt_us = now;

    const char *mac = iot_get_unique_mac();
    char body[64];
    int len = snprintf(body, sizeof(body), "{\"macAddress\":\"%s\"}", mac ? mac : "");
    if (len < 0 || len >= (int)sizeof(body)) {
        s_last_open_door_attempt_us = 0;
        return ESP_ERR_INVALID_SIZE;
    }

    http_resp_buf_t resp_buf = { 0 };
    esp_http_client_config_t cfg = {
        .url = "https://things.uu-shequ.com/api/doorbell/open-door",
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .event_handler = http_event_handler,
        .user_data = &resp_buf,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        s_last_open_door_attempt_us = 0;
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", BASIC_AUTH_HEADER);
    esp_http_client_set_post_field(client, body, len);

    esp_err_t http_err = esp_http_client_perform(client);
    if (http_err != ESP_OK) {
        ESP_LOGE(TAG, "Open-door HTTP error: %s", esp_err_to_name(http_err));
        esp_http_client_cleanup(client);
        free(resp_buf.buf);
        s_last_open_door_attempt_us = 0;
        return http_err;
    }

    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "Open-door HTTP status %d", status);
        esp_http_client_cleanup(client);
        free(resp_buf.buf);
        s_last_open_door_attempt_us = 0;
        return ESP_FAIL;
    }

    esp_http_client_cleanup(client);

    if (!resp_buf.buf || resp_buf.len == 0) {
        ESP_LOGE(TAG, "Open-door empty response");
        free(resp_buf.buf);
        s_last_open_door_attempt_us = 0;
        return ESP_FAIL;
    }
    resp_buf.buf[resp_buf.len] = '\0';

    cJSON *root = cJSON_Parse(resp_buf.buf);
    if (!root) {
        ESP_LOGE(TAG, "Open-door JSON parse fail: %s", resp_buf.buf);
        free(resp_buf.buf);
        s_last_open_door_attempt_us = 0;
        return ESP_FAIL;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    cJSON *msg = cJSON_GetObjectItem(root, "message");
    int result_code = cJSON_IsNumber(code) ? code->valueint : -1;
    const char *message = (msg && cJSON_IsString(msg)) ? msg->valuestring : "unknown";

    esp_err_t result = ESP_OK;
    if (result_code != 0) {
        ESP_LOGW(TAG, "Open-door request rejected: %s (code %d)", message, result_code);
        result = ESP_FAIL;
        s_last_open_door_attempt_us = 0;
    } else {
        ESP_LOGI(TAG, "Open-door request succeeded: %s", message);
        play_open_door_success_sound();
    }

    cJSON_Delete(root);
    free(resp_buf.buf);
    return result;
}

bool iot_client_is_mqtt_connected(void)
{
    return s_mqtt_connected;
}

int iot_client_get_network_mode(void)
{
    load_property_state();
    return s_network_mode;
}

int iot_client_get_ice_mode(void)
{
    load_property_state();
    return s_ice_mode;
}

static void handle_service_call(const char *service_id, const char *payload, int payload_len)
{
    if (!payload || payload_len <= 0) {
        return;
    }
    char *json = malloc(payload_len + 1);
    if (!json) {
        ESP_LOGE(TAG, "No memory for service payload");
        return;
    }
    memcpy(json, payload, payload_len);
    json[payload_len] = '\0';
    ESP_LOGI(TAG, "Service %s payload: %s", service_id, json);
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        ESP_LOGE(TAG, "Failed to parse service payload");
        free(json);
        return;
    }
    const char *req_id = cJSON_GetStringValue(cJSON_GetObjectItem(root, "id"));
    cJSON *params = cJSON_GetObjectItem(root, "params");
    load_property_state();
    if (strcmp(service_id, "setSoundEnabled") == 0) {
        bool enable = true;
        bool valid = false;
        if (cJSON_IsObject(params)) {
            cJSON *enabled = cJSON_GetObjectItem(params, "enabled");
            if (enabled) {
                if (cJSON_IsBool(enabled)) {
                    enable = cJSON_IsTrue(enabled);
                    valid = true;
                } else if (cJSON_IsNumber(enabled)) {
                    enable = enabled->valueint != 0;
                    valid = true;
                }
            }
        }
        bool success = false;
        const char *msg = "OK";
        if (!valid) {
            msg = "invalid params";
        } else {
            esp_err_t err = sound_control_set_enabled(enable);
            success = (err == ESP_OK);
            if (!success) {
                msg = esp_err_to_name(err);
            }
        }
        bool current = sound_control_is_enabled();
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success && valid);
        cJSON_AddBoolToObject(data, "currentStatus", current);
        send_service_response(service_id, req_id ? req_id : "", data, success && valid, msg);
        schedule_property_report(true);
    } else if (strcmp(service_id, "setRingVolume") == 0) {
        int volume = -1;
        bool valid = false;
        if (cJSON_IsObject(params)) {
            cJSON *vol = cJSON_GetObjectItem(params, "volume");
            if (vol && cJSON_IsNumber(vol)) {
                volume = vol->valueint;
                if (volume < 0) volume = 0;
                if (volume > 100) volume = 100;
                valid = true;
            }
        }
        bool success = false;
        const char *msg = "OK";
        if (!valid) {
            msg = "invalid params";
        } else {
            if (audio_set_volume((float)volume) == 0) {
                success = true;
            } else {
                msg = "set volume failed";
            }
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success && valid);
        cJSON_AddNumberToObject(data, "currentVolume", success && valid ? volume : -1);
        send_service_response(service_id, req_id ? req_id : "", data, success && valid, msg);
        if (success && valid) {
            schedule_property_report(true);
        }
    } else if (strcmp(service_id, "joinRoom") == 0) {
        const char *room_id = NULL;
        const char *token = NULL;
        int role = 1;
        bool valid = false;
        if (cJSON_IsObject(params)) {
            room_id = cJSON_GetStringValue(cJSON_GetObjectItem(params, "roomId"));
            token = cJSON_GetStringValue(cJSON_GetObjectItem(params, "token"));
            cJSON *role_item = cJSON_GetObjectItem(params, "role");
            if (role_item && cJSON_IsNumber(role_item)) {
                role = role_item->valueint;
            }
            if (room_id && token) {
                valid = true;
            }
        }
        bool success = false;
        const char *msg = "OK";
        if (!valid) {
            msg = "invalid params";
        } else {
            if (role < 0) role = 0;
            char url[256];
            snprintf(url, sizeof(url), "https://webrtc.uu-shequ.com/join/%s?token=%s&role=%d",
                     room_id, token, role);
            if (start_webrtc(url) == 0) {
                success = true;
            } else {
                msg = "start webrtc failed";
            }
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success && valid);
        cJSON_AddStringToObject(data, "message", msg);
        send_service_response(service_id, req_id ? req_id : "", data, success && valid, msg);
    } else if (strcmp(service_id, "connectWifi") == 0) {
        const char *ssid = NULL;
        const char *password = NULL;
        bool valid = false;
        if (cJSON_IsObject(params)) {
            ssid = cJSON_GetStringValue(cJSON_GetObjectItem(params, "ssid"));
            password = cJSON_GetStringValue(cJSON_GetObjectItem(params, "password"));
            if (ssid && password) {
                valid = true;
            }
        }
        bool success = false;
        const char *msg = "OK";
        if (!valid) {
            msg = "invalid params";
        } else {
            if (network_connect_wifi(ssid, password) == 0) {
                success = true;
                network_set_auto_connect(true);
                network_set_preferred_backend(NETWORK_BACKEND_WIFI);
                s_network_mode = 0;
                save_property_value(KEY_NETWORK_MODE, s_network_mode);
            } else {
                msg = "connect wifi failed";
            }
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success && valid);
        cJSON_AddStringToObject(data, "connectedSsid", success && valid ? ssid : "");
        cJSON_AddStringToObject(data, "message", msg);
        send_service_response(service_id, req_id ? req_id : "", data, success && valid, msg);
        if (success && valid) {
            schedule_property_report(true);
        }
    } else if (strcmp(service_id, "hangupCall") == 0) {
        // 挂断正在进行的通话
        bool success = true;
        const char *msg = "OK";

        // 直接调用挂断逻辑,不需要检查通话状态
        // intercom_ui_handle_hangup会处理所有情况
        intercom_ui_handle_hangup();

        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success);
        cJSON_AddStringToObject(data, "message", msg);
        send_service_response(service_id, req_id ? req_id : "", data, success, msg);
    } else if (strcmp(service_id, "restart") == 0) {
        int delay = 0;
        if (cJSON_IsObject(params)) {
            cJSON *delay_item = cJSON_GetObjectItem(params, "delay");
            if (delay_item && cJSON_IsNumber(delay_item)) {
                delay = delay_item->valueint;
            }
        }
        if (delay < 0) delay = 0;
        if (delay > 300) delay = 300;
        time_t now = time(NULL);
        time_t restart_time = now + delay;
        char time_str[32];
        struct tm tm_buf;
        localtime_r(&restart_time, &tm_buf);
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", &tm_buf);
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", true);
        cJSON_AddStringToObject(data, "restartTime", time_str);
        send_service_response(service_id, req_id ? req_id : "", data, true, "OK");
        int delay_ms = delay * 1000;
        xTaskCreate(restart_task, "restart_task", 2048, (void *)(intptr_t)delay_ms, 5, NULL);
    } else if (strcmp(service_id, "setNetworkMode") == 0) {
        int mode = 0;
        bool valid = false;
        if (cJSON_IsObject(params)) {
            cJSON *mode_item = cJSON_GetObjectItem(params, "mode");
            if (mode_item && cJSON_IsNumber(mode_item)) {
                mode = mode_item->valueint;
                if (mode < 0) mode = 0;
                if (mode > 1) mode = 1;
                valid = true;
            }
        }
        bool success = false;
        const char *msg = "OK";
        if (!valid) {
            msg = "invalid params";
        } else {
            network_backend_t backend_choice = mode == 0 ? NETWORK_BACKEND_WIFI : NETWORK_BACKEND_MODEM;
            if (network_set_preferred_backend(backend_choice) == 0) {
                s_network_mode = mode;
                save_property_value(KEY_NETWORK_MODE, s_network_mode);
                success = true;
                lvgl_home_update_network_status();
            } else {
                msg = "backend unsupported";
            }
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success && valid);
        cJSON_AddNumberToObject(data, "currentMode", s_network_mode);
        send_service_response(service_id, req_id ? req_id : "", data, success && valid, msg);
        if (success && valid) {
            schedule_property_report(true);
        }
    } else if (strcmp(service_id, "setIceMode") == 0) {
        int mode = 0;
        bool valid = false;
        if (cJSON_IsObject(params)) {
            cJSON *mode_item = cJSON_GetObjectItem(params, "mode");
            if (mode_item && cJSON_IsNumber(mode_item)) {
                mode = mode_item->valueint;
                if (mode < 0) mode = 0;
                if (mode > 2) mode = 2;
                valid = true;
            }
        }
        bool success = false;
        const char *msg = "OK";
        if (!valid) {
            msg = "invalid params";
        } else {
            s_ice_mode = mode;
            save_property_value(KEY_ICE_MODE, s_ice_mode);
            success = true;
        }
        cJSON *data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "result", success && valid);
        cJSON_AddNumberToObject(data, "currentMode", s_ice_mode);
        send_service_response(service_id, req_id ? req_id : "", data, success && valid, msg);
        if (success && valid) {
            schedule_property_report(true);
        }
    } else {
        ESP_LOGW(TAG, "Unhandled service %s", service_id);
    }
    cJSON_Delete(root);
    free(json);
}

esp_err_t iot_client_start(void)
{
    ESP_LOGI(TAG, "iot_client_start() called");
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    ESP_LOGI(TAG, "iot_client_start: s_mqtt=%p, s_mqtt_needs_restart=%d, s_worker_task=%p, s_stop_worker=%d",
             s_mqtt, s_mqtt_needs_restart, s_worker_task, s_stop_worker);

    // 如果MQTT正在重启,跳过,让重启任务完成
    if (s_mqtt_needs_restart) {
        ESP_LOGI(TAG, "MQTT restart in progress, skipping start");
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    if (s_mqtt) {
        ESP_LOGI(TAG, "MQTT already running, nothing to do");
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    // 清除stop标志,允许启动新的worker
    s_stop_worker = false;

    ESP_LOGI(TAG, "Starting IoT client worker");
    if (s_worker_task == NULL) {
        if (xTaskCreate(worker_task, "iot_worker", 6 * 1024, NULL, 5, &s_worker_task) != pdPASS) {
            s_worker_task = NULL;
            ESP_LOGE(TAG, "Failed to create iot_worker task");
            xSemaphoreGive(s_mutex);
            return ESP_ERR_NO_MEM;
        }
        ESP_LOGI(TAG, "Created iot_worker task");
    } else {
        ESP_LOGW(TAG, "Worker task already exists, not creating new one");
    }
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void iot_client_stop(void)
{
    if (!s_mutex) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_stop_worker = true;
    if (s_worker_task) {
        vTaskDelete(s_worker_task);
        s_worker_task = NULL;
    }
    if (s_property_task) {
        vTaskDelete(s_property_task);
        s_property_task = NULL;
    }
    mqtt_stop_internal();
    s_has_credentials = false;
    memset(&s_credentials, 0, sizeof(s_credentials));
    xSemaphoreGive(s_mutex);
}
static void property_report_task(void *arg)
{
    const TickType_t interval = pdMS_TO_TICKS(60000);
    // 首次延迟,避免与MQTT_EVENT_CONNECTED中的立即发送冲突
    vTaskDelay(interval);
    while (1) {
        if (!s_mqtt) {
            break;
        }
        publish_properties();
        vTaskDelay(interval);
    }
    s_property_task = NULL;
    vTaskDelete(NULL);
}

static void schedule_property_report(bool immediate)
{
    if (immediate && s_mqtt) {
        publish_properties();
    }
    if (!s_mqtt || s_property_task) {
        return;
    }
    if (xTaskCreate(property_report_task, "prop_task", 4096, NULL, 4, &s_property_task) != pdPASS) {
        s_property_task = NULL;
        ESP_LOGW(TAG, "Failed to create property report task");
    }
}

static void restart_task(void *arg)
{
    int ms = (int)(intptr_t)arg;
    if (ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
    esp_restart();
}
