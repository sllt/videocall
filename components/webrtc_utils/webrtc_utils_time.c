/**
 * ESPRESSIF MIT License
 *
 * Copyright (c) 2025 <ESPRESSIF SYSTEMS (SHANGHAI) CO., LTD>
 *
 * Permission is hereby granted for use on all ESPRESSIF SYSTEMS products, in which case,
 * it is free of charge, to any person obtaining a copy of this software and associated
 * documentation files (the "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the Software is furnished
 * to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 */

#include <sys/time.h>
#include <esp_log.h>
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "webrtc_time_utils";

#define DATE_TIME_STRING_FORMAT (char *) "%Y%m%dT%H%M%SZ"

/**
 * https://en.wikipedia.org/wiki/ISO_8601
 */
void webrtc_utils_get_time_iso8601(char time_buf[18])
{
    time_t now;
    time(&now);
    strftime(time_buf, 17, DATE_TIME_STRING_FORMAT, gmtime(&now));
}

esp_err_t webrtc_utils_wait_for_time_sync(uint32_t timeout_ms)
{
    /* wait for time to be set */
    int retry = 0;
    int max_retries = timeout_ms / 2000; /* split the retries in 2 seconds each */

    while (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(2000)) != ESP_OK && ++retry < max_retries) {
        ESP_LOGI(TAG, "Waiting for system time to be set... (%d/%d)", retry, max_retries);
    }

    // 检查是否真的同步成功
    if (retry >= max_retries) {
        ESP_LOGW(TAG, "SNTP sync timeout after %d retries", retry);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "SNTP sync completed successfully");
    return ESP_OK;
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} http_resp_buf_t;

static esp_err_t time_sync_http_event_handler(esp_http_client_event_t *evt)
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

static esp_err_t sync_time_via_http(void)
{
    ESP_LOGI(TAG, "Trying HTTP time sync...");

    http_resp_buf_t resp_buf = { 0 };
    esp_http_client_config_t config = {
        .url = "https://webrtc.uu-shequ.com/time",
        .method = HTTP_METHOD_GET,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .event_handler = time_sync_http_event_handler,
        .user_data = &resp_buf,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client");
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    ESP_LOGI(TAG, "HTTP GET Status = %d, response_len = %zu", status_code, resp_buf.len);

    if (err == ESP_OK && status_code == 200 && resp_buf.len > 0) {
        resp_buf.buf[resp_buf.len] = '\0';
        ESP_LOGI(TAG, "HTTP Response: %s", resp_buf.buf);

        // 解析响应: {"code":0,"message":"OK","data":{"timestamp":1759293517,"time":"2025-10-01 12:38:37"}}
        char *t_str = strstr(resp_buf.buf, "\"timestamp\":");
        if (!t_str) {
            t_str = strstr(resp_buf.buf, "\"timestamp\": ");
        }
        if (t_str) {
            t_str = strchr(t_str, ':');
            if (t_str) {
                t_str++;
                while (*t_str == ' ') t_str++;
                time_t timestamp = atol(t_str);

                if (timestamp > 1000000000) {
                    struct timeval tv = {
                        .tv_sec = timestamp,
                        .tv_usec = 0
                    };
                    settimeofday(&tv, NULL);

                    struct tm timeinfo;
                    localtime_r(&timestamp, &timeinfo);
                    char strftime_buf[64];
                    strftime(strftime_buf, sizeof(strftime_buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
                    ESP_LOGI(TAG, "Time synced via HTTP: %s", strftime_buf);

                    free(resp_buf.buf);
                    return ESP_OK;
                } else {
                    ESP_LOGW(TAG, "Invalid timestamp: %ld", (long)timestamp);
                }
            }
        } else {
            ESP_LOGW(TAG, "Failed to parse timestamp from response");
        }
    } else {
        ESP_LOGE(TAG, "HTTP GET request failed: %s (0x%x), status=%d",
               esp_err_to_name(err), err, status_code);
    }

    if (resp_buf.buf) {
        free(resp_buf.buf);
    }
    return ESP_FAIL;
}

esp_err_t webrtc_utils_time_sync_init()
{
    static bool init_done = false;
    if (init_done) {
        ESP_LOGW(TAG, "Time sync is done already...");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Initializing SNTP");
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2,
                               ESP_SNTP_SERVER_LIST("time.windows.com", "pool.ntp.org" ) );
    esp_netif_sntp_init(&config);
    init_done = true;

    // 等待SNTP同步，超时10秒
    esp_err_t ret = webrtc_utils_wait_for_time_sync(10000);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SNTP sync timeout, trying HTTP fallback...");
        ret = sync_time_via_http();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Both SNTP and HTTP time sync failed");
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}
