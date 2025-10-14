/* VideoCall WebRTC application code

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#include "esp_webrtc.h"
#include <string.h>
#include "media_lib_os.h"
#include "driver/gpio.h"
#include "common.h"
#include "message_led.h"
#include "esp_log.h"
#include "esp_webrtc_defaults.h"
#include "esp_peer_default.h"
#include "media_lib_os.h"
#include "intercom_ui/intercom_ui.h"
#include "av_render_default.h"

#define TAG "VIDEO_CALL"

#define RUN_ASYNC(name, body)           \
    void run_async##name(void *arg)     \
    {                                   \
        body;                           \
        media_lib_thread_destroy(NULL); \
    }                                   \
    media_lib_thread_create_from_scheduler(NULL, #name, run_async##name, NULL);

// Customized commands
#define VIDEO_CALL_RING_CMD          "RING"
#define VIDEO_CALL_CALL_ACCEPTED_CMD "ACCEPT_CALL"
#define VIDEO_CALL_CALL_DENIED_CMD   "DENY_CALL"
#define VIDEO_CALL_TIMEOUT           30000

#define VIDEO_CALL_DATA_CH_SEND_CACHE_SIZE (400 * 1024)
#define VIDEO_CALL_DATA_CH_RECV_CACHE_SIZE (400 * 1024)

#define SAME_STR(a, b) (strncmp(a, b, sizeof(b) - 1) == 0)
#define SEND_CMD(webrtc, cmd) \
    esp_webrtc_send_custom_data(webrtc, ESP_WEBRTC_CUSTOM_DATA_VIA_SIGNALING, (uint8_t *)cmd, strlen(cmd))

typedef enum {
    VIDEO_CALL_TONE_RING,
    VIDEO_CALL_TONE_OPEN_DOOR,
} video_call_tone_type_t;

typedef struct {
    const uint8_t *start;
    const uint8_t *end;
    int            duration;
} video_call_tone_data_t;

static esp_webrtc_handle_t webrtc;
static bool                video_call_initiator;
static video_call_state_t  video_call_state;
static bool                monitor_key;
static volatile bool       webrtc_closing;

static const char *DEFAULT_VISITOR_NAME = "访客来访";
static const char *DEFAULT_PEER_NAME    = "对端终端";

static void intercom_update_state(video_call_state_t new_state, video_call_state_t prev_state)
{
    switch (new_state) {
        case VIDEO_CALL_STATE_NONE:
            if (prev_state == VIDEO_CALL_STATE_CONNECTED) {
                intercom_ui_show_call_ended();
            }
            intercom_ui_show_idle();
            intercom_ui_set_video_active(false);
            av_render_lvgl_set_parent(NULL);
            break;
        case VIDEO_CALL_STATE_RINGING:
        case VIDEO_CALL_STATE_CONNECTING:
            if (video_call_initiator) {
                intercom_ui_show_calling(DEFAULT_PEER_NAME);
            } else {
                intercom_ui_show_incoming(DEFAULT_VISITOR_NAME);
            }
            intercom_ui_set_video_active(false);
            av_render_lvgl_set_parent(intercom_ui_get_video_layer());
            break;
        case VIDEO_CALL_STATE_CONNECTED:
            intercom_ui_show_in_call(video_call_initiator ? DEFAULT_PEER_NAME : DEFAULT_VISITOR_NAME);
            intercom_ui_set_video_active(true);
            av_render_lvgl_set_parent(intercom_ui_get_video_layer());
            break;
        default:
            break;
    }
}

extern const uint8_t ring_music_start[] asm("_binary_ring_aac_start");
extern const uint8_t ring_music_end[] asm("_binary_ring_aac_end");

static int play_tone(video_call_tone_type_t type)
{
    video_call_tone_data_t tone_data[] = {
        { ring_music_start, ring_music_end, 30000 },  // 30秒循环播放，与 VIDEO_CALL_TIMEOUT 一致
    };
    if (type >= sizeof(tone_data) / sizeof(tone_data[0])) {
        return 0;
    }
    return play_music(tone_data[type].start, (int)(tone_data[type].end - tone_data[type].start), tone_data[type].duration);
}

int play_tone_int(int t)
{
    return play_tone((video_call_tone_type_t)t);
}

static void video_call_change_state(video_call_state_t state)
{
    video_call_state_t previous_state = video_call_state;

    // ✅ 只防止NONE→NONE的重复转换，避免资源重复释放
    // 其他重复转换（如CONNECTING→CONNECTING）是有意义的，需要保留
    if (state == VIDEO_CALL_STATE_NONE && video_call_state == VIDEO_CALL_STATE_NONE) {
        ESP_LOGD(TAG, "State already NONE, skipping redundant transition to prevent double-free");
        return;
    }

    // 详细日志：记录每次状态转换
    const char *prev_state_str =
        (previous_state == VIDEO_CALL_STATE_NONE) ? "NONE" :
        (previous_state == VIDEO_CALL_STATE_RINGING) ? "RINGING" :
        (previous_state == VIDEO_CALL_STATE_CONNECTING) ? "CONNECTING" :
        (previous_state == VIDEO_CALL_STATE_CONNECTED) ? "CONNECTED" : "UNKNOWN";
    const char *new_state_str =
        (state == VIDEO_CALL_STATE_NONE) ? "NONE" :
        (state == VIDEO_CALL_STATE_RINGING) ? "RINGING" :
        (state == VIDEO_CALL_STATE_CONNECTING) ? "CONNECTING" :
        (state == VIDEO_CALL_STATE_CONNECTED) ? "CONNECTED" : "UNKNOWN";

    ESP_LOGW(TAG, "State transition: %s -> %s", prev_state_str, new_state_str);

    video_call_state = state;

    // 停止响铃的情况：
    // 1. 接听成功（CONNECTED）
    // 2. 通话结束（NONE）
    // 3. 已经在 CONNECTING 状态，再次进入 CONNECTING（表示接听呼叫，需要停止响铃准备WebRTC连接）
    if (state == VIDEO_CALL_STATE_CONNECTED ||
        state == VIDEO_CALL_STATE_NONE ||
        (state == VIDEO_CALL_STATE_CONNECTING && previous_state == VIDEO_CALL_STATE_CONNECTING)) {
        stop_music();
    }

    // 开始响铃：进入 RINGING 或 CONNECTING 状态时（从非响铃状态）
    if ((state == VIDEO_CALL_STATE_RINGING || state == VIDEO_CALL_STATE_CONNECTING) &&
        previous_state != VIDEO_CALL_STATE_RINGING && previous_state != VIDEO_CALL_STATE_CONNECTING) {
        RUN_ASYNC(ring, {
            play_tone(VIDEO_CALL_TONE_RING);
        });
    }

    // Clear initiator status
    if (state == VIDEO_CALL_STATE_NONE) {
        video_call_initiator = false;
    }
    if (state == VIDEO_CALL_STATE_RINGING) {
        message_led_start_red_blink();
    } else {
        message_led_set_blue();
    }
    if (state == VIDEO_CALL_STATE_RINGING || state == VIDEO_CALL_STATE_CONNECTING || state == VIDEO_CALL_STATE_CONNECTED) {
        app_backlight_pause_dim(true);
        app_backlight_user_activity();
    } else if (state == VIDEO_CALL_STATE_NONE) {
        app_backlight_pause_dim(false);
    }
    intercom_update_state(state, previous_state);
}

static int video_call_on_cmd(esp_webrtc_custom_data_via_t via, uint8_t *data, int size, void *ctx)
{
    if (size == 0 || webrtc == NULL) {
        return 0;
    }

    // ✅ 防止在关闭过程中处理命令
    if (webrtc_closing) {
        ESP_LOGD(TAG, "Ignoring command during WebRTC shutdown");
        return 0;
    }

    ESP_LOGI(TAG, "Receive command %.*s", size, (char *)data);

    const char *cmd = (const char *)data;
    if (SAME_STR(cmd, VIDEO_CALL_RING_CMD)) {
        // When receive peer ring command
        if (video_call_state < VIDEO_CALL_STATE_CONNECTING) {
            video_call_change_state(VIDEO_CALL_STATE_CONNECTING);
            // 响铃由 video_call_change_state 自动处理
        }
        return 0;
    }
    // Answer for peer call
    if (SAME_STR(cmd, VIDEO_CALL_CALL_ACCEPTED_CMD)) {
        video_call_change_state(VIDEO_CALL_STATE_CONNECTING);
        esp_webrtc_enable_peer_connection(webrtc, true);
    } else if (SAME_STR(cmd, VIDEO_CALL_CALL_DENIED_CMD)) {
        esp_webrtc_enable_peer_connection(webrtc, false);
        video_call_change_state(VIDEO_CALL_STATE_NONE);
    }
    return 0;
}

static int webrtc_event_handler(esp_webrtc_event_t *event, void *ctx)
{
    // ✅ 防止在关闭过程中处理事件，避免竞态条件和资源重复释放
    if (webrtc_closing) {
        ESP_LOGD(TAG, "Ignoring event %d during WebRTC shutdown", event->type);
        return 0;
    }

    if (event->type == ESP_WEBRTC_EVENT_CONNECTED) {
        ESP_LOGI(TAG, "CONNECTED event received, current state=%d", video_call_state);
        video_call_change_state(VIDEO_CALL_STATE_CONNECTED);
    } else if (event->type == ESP_WEBRTC_EVENT_CONNECT_FAILED) {
        ESP_LOGW(TAG, "CONNECT_FAILED event received, current state=%d", video_call_state);
        video_call_change_state(VIDEO_CALL_STATE_NONE);
        stop_webrtc();
    } else if (event->type == ESP_WEBRTC_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "DISCONNECTED event received, current state=%d", video_call_state);
        if (video_call_state == VIDEO_CALL_STATE_CONNECTED) {
            video_call_change_state(VIDEO_CALL_STATE_NONE);
        } else {
            ESP_LOGW(TAG, "Already disconnected or not connected, skipping state change");
        }
        stop_webrtc();
    }
    return 0;
}

void key_pressed(void)
{
    if (video_call_state < VIDEO_CALL_STATE_CONNECTING) {
        SEND_CMD(webrtc, VIDEO_CALL_RING_CMD);
        ESP_LOGI(TAG, "Ring button on state %d", video_call_state);
        video_call_change_state(VIDEO_CALL_STATE_RINGING);
        video_call_initiator = true;
    } else if (video_call_state == VIDEO_CALL_STATE_CONNECTING && video_call_initiator == false) {
        // Accept call
        SEND_CMD(webrtc, VIDEO_CALL_CALL_ACCEPTED_CMD);
        video_call_change_state(VIDEO_CALL_STATE_CONNECTING);
        esp_webrtc_enable_peer_connection(webrtc, true);
        ESP_LOGI(TAG, "Accept call");
    } else if (video_call_state == VIDEO_CALL_STATE_CONNECTED) {
        // Deny call
        ESP_LOGI(TAG, "Hang off now");
        SEND_CMD(webrtc, VIDEO_CALL_CALL_DENIED_CMD);
        stop_webrtc();
        video_call_change_state(VIDEO_CALL_STATE_NONE);
    }
}

static void webrtc_reject_call(void)
{
    if (video_call_state == VIDEO_CALL_STATE_CONNECTED) {
        ESP_LOGI(TAG, "Hang off now");
        SEND_CMD(webrtc, VIDEO_CALL_CALL_DENIED_CMD);
        stop_webrtc();
        video_call_change_state(VIDEO_CALL_STATE_NONE);
    } else if (video_call_state >= VIDEO_CALL_STATE_RINGING) {
        ESP_LOGI(TAG, "Reject call in state %d", video_call_state);
        SEND_CMD(webrtc, VIDEO_CALL_CALL_DENIED_CMD);
        stop_webrtc();
        video_call_change_state(VIDEO_CALL_STATE_NONE);
    }
}

void webrtc_ui_answer(void *ctx)
{
    (void)ctx;
    if (video_call_state == VIDEO_CALL_STATE_CONNECTED) {
        return;
    }
    key_pressed();
}

void webrtc_ui_hangup(void *ctx)
{
    (void)ctx;
    webrtc_reject_call();
}

void webrtc_ui_open_door(void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "Door open request (not implemented)");
}

static void key_monitor_thread(void *arg)
{
    gpio_config_t io_conf;
    memset(&io_conf, 0, sizeof(io_conf));
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pin_bit_mask = BIT64(VIDEO_CALL_RING_BUTTON);
    io_conf.pull_down_en = 1;
    esp_err_t ret = 0;
    ret |= gpio_config(&io_conf);

    media_lib_thread_sleep(50);
    int last_level = gpio_get_level(VIDEO_CALL_RING_BUTTON);
    int init_level = last_level;
    uint32_t ring_timeout = 0;

    while (monitor_key) {
        media_lib_thread_sleep(50);
        // Check connecting timeout
        if (video_call_state == VIDEO_CALL_STATE_CONNECTING || video_call_state == VIDEO_CALL_STATE_RINGING) {
            ring_timeout += 50;
            if (ring_timeout > VIDEO_CALL_TIMEOUT) {
                ESP_LOGI(TAG, "Call timeout after %lu ms, hanging up", (unsigned long)ring_timeout);
                video_call_change_state(VIDEO_CALL_STATE_NONE);
            }
        } else {
            // Reset timeout counter if not in ringing/connecting state
            ring_timeout = 0;
        }
        // Multifunction button:
        //     1. Send ring if state is not connecting
        //     2. Accept call if state is connecting
        //     3. Deny call if state is connected
        int level = gpio_get_level(VIDEO_CALL_RING_BUTTON);
        if (level != last_level) {
            last_level = level;
            if (level != init_level) {
                key_pressed();
            }
        }
    }
    media_lib_thread_destroy(NULL);
}

int start_webrtc(char *url)
{
    bool connected = network_is_connected();
    network_backend_t backend = network_get_active_backend();
    ESP_LOGI(TAG, "start_webrtc: connected=%d backend=%d", connected, backend);
    if (!connected) {
        ESP_LOGE(TAG, "Network not connected yet");
        return -1;
    }
    if (url[0] == 0) {
        ESP_LOGE(TAG, "Room Url not set yet");
        return -1;
    }
    if (webrtc) {
        stop_webrtc();
    }
    monitor_key = true;
    media_lib_thread_handle_t key_thread;
    media_lib_thread_create_from_scheduler(&key_thread, "Key", key_monitor_thread, NULL);
    // Set data channel size for video packets
    static char turn_url[] = "turn:turn.uu-shequ.com:3478";
    static char turn_user[] = "sllt";
    static char turn_pwd[] = "uukj2025";
    static esp_peer_ice_server_cfg_t turn_servers[] = {
        {
            .stun_url = turn_url,
            .user = turn_user,
            .psw = turn_pwd,
        },
    };

    esp_peer_default_cfg_t peer_default_cfg = {
        .data_ch_cfg = {
            .send_cache_size = VIDEO_CALL_DATA_CH_SEND_CACHE_SIZE,
            .recv_cache_size = VIDEO_CALL_DATA_CH_RECV_CACHE_SIZE,
        }
    };

    esp_webrtc_cfg_t cfg = {
        .peer_cfg = {
            .audio_info = {
                // 使用 OPUS 编码 + NS Pro 降噪，提升语音质量
                .codec = ESP_PEER_AUDIO_CODEC_OPUS,
                .sample_rate = 16000,
                .channel = 1,
            },
            .video_info = {
                .codec = ESP_PEER_VIDEO_CODEC_MJPEG,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
            .audio_dir = ESP_PEER_MEDIA_DIR_SEND_RECV,
            .video_dir = ESP_PEER_MEDIA_DIR_SEND_RECV,
            .on_custom_data = video_call_on_cmd,
            .enable_data_channel = DATA_CHANNEL_ENABLED,
            .no_auto_reconnect = true,       // No auto connect peer when signaling connected
            .video_over_data_channel = true, // MJPEG video transfer over data channel
            .extra_cfg = &peer_default_cfg,
            .extra_size = sizeof(peer_default_cfg),
            .server_lists = turn_servers,
            .server_num = 1,
        },
        .signaling_cfg = {
            .signal_url = url,
        },
        .peer_impl = esp_peer_get_default_impl(),
        .signaling_impl = esp_signaling_get_apprtc_impl(),
    };
    int ret = esp_webrtc_open(&cfg, &webrtc);
    if (ret != 0) {
        ESP_LOGE(TAG, "Fail to open webrtc");
        return ret;
    }
    // Set media provider
    esp_webrtc_media_provider_t media_provider = {};
    media_sys_get_provider(&media_provider);
    esp_webrtc_set_media_provider(webrtc, &media_provider);

    // Set event handler
    esp_webrtc_set_event_handler(webrtc, webrtc_event_handler, NULL);

    // Default disable auto connect of peer connection
    esp_webrtc_enable_peer_connection(webrtc, false);

    // Start webrtc
    ret = esp_webrtc_start(webrtc);
    if (ret != 0) {
        ESP_LOGE(TAG, "Fail to start webrtc");
    }
    return ret;
}

void query_webrtc(void)
{
    if (webrtc) {
        esp_webrtc_query(webrtc);
    }
}

static void webrtc_close_thread(void *arg)
{
    esp_webrtc_handle_t handle = (esp_webrtc_handle_t)arg;
    if (handle) {
        ESP_LOGI(TAG, "Start to close webrtc %p", handle);
        esp_webrtc_close(handle);
    }
    webrtc_closing = false;
    media_lib_thread_destroy(NULL);
}

int stop_webrtc(void)
{
    if (!webrtc && !webrtc_closing) {
        return 0;
    }
    if (webrtc && !webrtc_closing) {
        monitor_key = false;
        esp_webrtc_handle_t handle = webrtc;
        webrtc = NULL;
        webrtc_closing = true;
        if (media_lib_thread_create_from_scheduler(NULL, "webrtc_close", webrtc_close_thread, handle) != 0) {
            ESP_LOGW(TAG, "Failed to create close thread, closing inline");
            webrtc_closing = false;
            webrtc = handle;
            ESP_LOGI(TAG, "Start to close webrtc %p", handle);
            esp_webrtc_close(handle);
            webrtc = NULL;
        }
    }
    return 0;
}

bool webrtc_is_closing(void)
{
    return webrtc_closing;
}

video_call_state_t video_call_get_state(void)
{
    return video_call_state;
}

bool video_call_is_initiator(void)
{
    return video_call_initiator;
}
