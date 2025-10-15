/* Media system

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#include "codec_init.h"
#include "codec_board.h"
#include <string.h>
#include <stdint.h>
#if CONFIG_IDF_TARGET_ESP32P4
#include "esp_video_init.h"
#endif
#include "av_render.h"
#include "av_render_default.h"
#include "common.h"
#include "esp_log.h"
#include "settings.h"
#include "media_lib_os.h"
#include "esp_timer.h"
#include "nvs.h"
#include "esp_audio_enc_default.h"
#include "esp_video_enc_default.h"
#include "esp_video_dec_default.h"
#include "esp_audio_dec_default.h"
#include "esp_capture_defaults.h"
#include "esp_capture.h"
#include "esp_capture_sink.h"
#include "esp_capture_advance.h"
#include "esp_capture_audio_aec_src.h"
#include "esp_gmf_alc.h"
#include "esp_gmf_ns.h"
#include "esp_codec_dev.h"

#define TAG "MEDIA_SYS"

#define RET_ON_NULL(ptr, v) do {                                \
    if (ptr == NULL) {                                          \
        ESP_LOGE(TAG, "Memory allocate fail on %d", __LINE__);  \
        return v;                                               \
    }                                                           \
} while (0)

typedef struct {
    esp_capture_sink_handle_t   capture_handle;
    esp_capture_video_src_if_t *vid_src;
    esp_capture_audio_src_if_t *aud_src;
} capture_system_t;

typedef struct {
    audio_render_handle_t audio_render;
    video_render_handle_t video_render;
    av_render_handle_t    player;
} player_system_t;

static capture_system_t capture_sys;
static player_system_t  player_sys;

static bool           music_playing  = false;
static bool           music_stopping = false;
static const uint8_t *music_to_play;
static int            music_size;
static int            music_duration;

static void audio_settings_load(void);
static void audio_settings_store(void);

static esp_capture_video_src_if_t *create_video_source(void)
{
    camera_cfg_t cam_pin_cfg = {};
    int ret = get_camera_cfg(&cam_pin_cfg);
    if (ret != 0) {
        return NULL;
    }
#if CONFIG_IDF_TARGET_ESP32P4
    esp_video_init_csi_config_t csi_config = { 0 };
    esp_video_init_dvp_config_t dvp_config = { 0 };
    esp_video_init_config_t cam_config = { 0 };
    if (cam_pin_cfg.type == CAMERA_TYPE_MIPI) {
        csi_config.sccb_config.i2c_handle = get_i2c_bus_handle(0);
        csi_config.sccb_config.freq = 100000;
        csi_config.reset_pin = cam_pin_cfg.reset;
        csi_config.pwdn_pin = cam_pin_cfg.pwr;
        ESP_LOGI(TAG, "Use i2c handle %p", csi_config.sccb_config.i2c_handle);
        cam_config.csi = &csi_config;
    } else if (cam_pin_cfg.type == CAMERA_TYPE_DVP) {
        dvp_config.reset_pin = cam_pin_cfg.reset;
        dvp_config.pwdn_pin = cam_pin_cfg.pwr;
        dvp_config.dvp_pin.data_width = CAM_CTLR_DATA_WIDTH_8;
        dvp_config.dvp_pin.data_io[0] = cam_pin_cfg.data[0];
        dvp_config.dvp_pin.data_io[1] = cam_pin_cfg.data[1];
        dvp_config.dvp_pin.data_io[2] = cam_pin_cfg.data[2];
        dvp_config.dvp_pin.data_io[3] = cam_pin_cfg.data[3];
        dvp_config.dvp_pin.data_io[4] = cam_pin_cfg.data[4];
        dvp_config.dvp_pin.data_io[5] = cam_pin_cfg.data[5];
        dvp_config.dvp_pin.data_io[6] = cam_pin_cfg.data[6];
        dvp_config.dvp_pin.data_io[7] = cam_pin_cfg.data[7];
        dvp_config.dvp_pin.vsync_io = cam_pin_cfg.vsync;
        dvp_config.dvp_pin.pclk_io = cam_pin_cfg.pclk;
        dvp_config.dvp_pin.xclk_io = cam_pin_cfg.xclk;
        dvp_config.dvp_pin.de_io = cam_pin_cfg.de;
        dvp_config.xclk_freq = 20000000;
        cam_config.dvp = &dvp_config;
    }
    ret = esp_video_init(&cam_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed with error 0x%x", ret);
        return NULL;
    }
    esp_capture_video_v4l2_src_cfg_t v4l2_cfg = {
        .dev_name = "/dev/video0",
        .buf_count = 2,
    };
    return esp_capture_new_video_v4l2_src(&v4l2_cfg);
#endif

#if CONFIG_IDF_TARGET_ESP32S3
    if (cam_pin_cfg.type == CAMERA_TYPE_DVP) {
        esp_capture_video_dvp_src_cfg_t dvp_config = { 0 };
        dvp_config.buf_count = 2;
        dvp_config.reset_pin = cam_pin_cfg.reset;
        dvp_config.pwr_pin = cam_pin_cfg.pwr;
        dvp_config.data[0] = cam_pin_cfg.data[0];
        dvp_config.data[1] = cam_pin_cfg.data[1];
        dvp_config.data[2] = cam_pin_cfg.data[2];
        dvp_config.data[3] = cam_pin_cfg.data[3];
        dvp_config.data[4] = cam_pin_cfg.data[4];
        dvp_config.data[5] = cam_pin_cfg.data[5];
        dvp_config.data[6] = cam_pin_cfg.data[6];
        dvp_config.data[7] = cam_pin_cfg.data[7];
        dvp_config.vsync_pin = cam_pin_cfg.vsync;
        dvp_config.href_pin = cam_pin_cfg.href;
        dvp_config.pclk_pin = cam_pin_cfg.pclk;
        dvp_config.xclk_pin = cam_pin_cfg.xclk;
        dvp_config.xclk_freq = 20000000;
        return esp_capture_new_video_dvp_src(&dvp_config);
    }
#endif
    return NULL;
}

static esp_capture_err_t custom_audio_pipe_event_cb(esp_capture_event_t event, void *ctx)
{
    if (event == ESP_CAPTURE_EVENT_AUDIO_PIPELINE_BUILT) {
        ESP_LOGI(TAG, "Audio pipeline built with AEC and NS enabled (ESP32-P4)");
        ESP_LOGW(TAG, "!!! DEBUG: Audio pipeline sample rate check needed here !!!");
    }
    return ESP_CAPTURE_ERR_OK;
}

static int build_capture_system(void)
{
    capture_sys.capture_handle = NULL;

    // 只创建音频采集，不采集视频
    capture_sys.vid_src = NULL;
    ESP_LOGI(TAG, "Video capture disabled, audio only mode");

    // 启用AEC（回声抑制）for ESP32-P4
    // P4不需要设置channel参数，由AEC源自动处理
    ESP_LOGI(TAG, "Using AEC audio source for echo cancellation (ESP32-P4)");
    esp_capture_audio_aec_src_cfg_t codec_cfg = {
        .record_handle = get_record_handle(),
        // ESP32-P4不需要设置channel和channel_mask，留空即可
    };
    capture_sys.aud_src = esp_capture_new_audio_aec_src(&codec_cfg);
    RET_ON_NULL(capture_sys.aud_src, -1);

    // Create capture system (audio only)
    esp_capture_cfg_t cfg = {
        .sync_mode = ESP_CAPTURE_SYNC_MODE_AUDIO,
        .audio_src = capture_sys.aud_src,
        .video_src = NULL,  // 不采集视频
    };
    if (esp_capture_open(&cfg, &capture_sys.capture_handle) != ESP_CAPTURE_ERR_OK) {
        ESP_LOGE(TAG, "Failed to open capture pipeline");
        capture_sys.capture_handle = NULL;
        return -1;
    }

    // 注册NS Pro降噪到音频处理池（Aggressive模式）
    // 先降噪，再调整音量，避免放大噪声
    do {
        esp_gmf_element_handle_t ns_hd = NULL;
        esp_ae_ns_cfg_t ns_cfg = DEFAULT_ESP_GMF_NS_CONFIG();
        if (esp_gmf_ns_init(&ns_cfg, &ns_hd) == ESP_GMF_ERR_OK && ns_hd) {
            esp_capture_err_t reg_ret = esp_capture_register_element(capture_sys.capture_handle,
                                                                     ESP_CAPTURE_STREAM_TYPE_AUDIO, ns_hd);
            if (reg_ret == ESP_CAPTURE_ERR_OK) {
                ESP_LOGI(TAG, "NS Pro element registered (Aggressive mode for noise suppression)");
            } else {
                ESP_LOGW(TAG, "Failed to register NS Pro element (%d)", reg_ret);
            }
        } else {
            ESP_LOGW(TAG, "Failed to init NS Pro element");
        }
    } while (0);

    // 注册ALC自动电平控制到音频处理池，降低环境底噪对远端感知
    do {
        esp_gmf_element_handle_t alc_hd = NULL;
        esp_ae_alc_cfg_t alc_cfg = DEFAULT_ESP_GMF_ALC_CONFIG();
        if (esp_gmf_alc_init(&alc_cfg, &alc_hd) == ESP_GMF_ERR_OK && alc_hd) {
            esp_capture_err_t reg_ret = esp_capture_register_element(capture_sys.capture_handle,
                                                                     ESP_CAPTURE_STREAM_TYPE_AUDIO, alc_hd);
            if (reg_ret == ESP_CAPTURE_ERR_OK) {
                // 降低增益以减少底噪放大（-6dB = 音量减半）
                (void)esp_gmf_alc_set_gain(alc_hd, 0, -6);
                ESP_LOGI(TAG, "ALC element registered (initial gain -6dB for noise reduction)");
            } else {
                // 交由capture销毁
                ESP_LOGW(TAG, "Failed to register ALC element (%d)", reg_ret);
            }
        } else {
            ESP_LOGW(TAG, "Failed to init ALC element");
        }
    } while (0);

    // 可选：设置事件回调，管线构建完成时进一步微调
    (void)esp_capture_set_event_cb(capture_sys.capture_handle, custom_audio_pipe_event_cb, NULL);

    ESP_LOGI(TAG, "Audio capture system initialized successfully");
    return 0;
}

static int build_player_system(void)
{
    i2s_render_cfg_t i2s_cfg = {
        .fixed_clock = true,
        .play_handle = get_playback_handle(),
    };
    player_sys.audio_render = av_render_alloc_i2s_render(&i2s_cfg);
    if (player_sys.audio_render == NULL) {
        ESP_LOGE(TAG, "Fail to create audio render");
        return -1;
    }
    player_sys.video_render = av_render_alloc_lvgl_render();
    if (player_sys.video_render == NULL) {
        ESP_LOGE(TAG, "Fail to create video render");
        return -1;
    }
    av_render_cfg_t render_cfg = {
        .audio_render = player_sys.audio_render,
        .video_render = player_sys.video_render,
        .audio_raw_fifo_size = 4096,
        .audio_render_fifo_size = 6 * 1024,
        .video_raw_fifo_size = 1500 * 1024,
        .allow_drop_data = false,
        .pause_on_first_frame = false,
        .sync_mode = AV_RENDER_SYNC_NONE,
    };
    player_sys.player = av_render_open(&render_cfg);
    if (player_sys.player == NULL) {
        ESP_LOGE(TAG, "Fail to create player");
        return -1;
    }

    // 为AEC配置固定2声道输出（ESP32-P4）
    // AEC需要右声道作为参考信号，av_render会自动将1声道数据复制到左右声道
    av_render_audio_frame_info_t aud_info = {
        .sample_rate = 16000,
        .channel = 2,           // 2声道输出，提供AEC参考信号
        .bits_per_sample = 16,
    };
    av_render_set_fixed_frame_info(player_sys.player, &aud_info);
    ESP_LOGI(TAG, "Set 2-channel output for AEC (auto mono-to-stereo conversion)");

    audio_settings_load();
    return 0;
}

int media_sys_buildup(void)
{
    // Register for default audio and video codecs
    esp_video_enc_register_default();
    esp_audio_enc_register_default();
    esp_video_dec_register_default();
    esp_audio_dec_register_default();
    // Build capture system
    build_capture_system();
    // Build player system
    build_player_system();
    return 0;
}

int media_sys_get_provider(esp_webrtc_media_provider_t *provide)
{
    provide->capture = capture_sys.capture_handle;
    provide->player = player_sys.player;
    return 0;
}

int test_capture_to_player(void)
{
    if (capture_sys.capture_handle == NULL) {
        ESP_LOGW(TAG, "Capture pipeline not ready");
        return -1;
    }

    esp_capture_sink_cfg_t sink_cfg = {
        .audio_info = {
            .format_id = ESP_CAPTURE_FMT_ID_G711A,
            .sample_rate = 8000,
            .channel = 1,
            .bits_per_sample = 16,
        },
        .video_info = {
            .format_id = ESP_CAPTURE_FMT_ID_MJPEG,
            .width = VIDEO_WIDTH,
            .height = VIDEO_HEIGHT,
            .fps = 20,
        },
    };
    // Create capture
    esp_capture_sink_handle_t capture_path = NULL;
    esp_capture_sink_setup(capture_sys.capture_handle, 0, &sink_cfg, &capture_path);
    esp_capture_sink_enable(capture_path, ESP_CAPTURE_RUN_MODE_ALWAYS);
    // Create player
    av_render_audio_info_t render_aud_info = {
        .codec = AV_RENDER_AUDIO_CODEC_G711A,
        .sample_rate = 8000,
        .channel = 1,
    };
    av_render_add_audio_stream(player_sys.player, &render_aud_info);

    av_render_video_info_t render_vid_info = {
        .codec = AV_RENDER_VIDEO_CODEC_MJPEG,
    };
    av_render_add_video_stream(player_sys.player, &render_vid_info);
    uint32_t start_time = (uint32_t)(esp_timer_get_time() / 1000);
    esp_capture_start(capture_sys.capture_handle);
    while ((uint32_t)(esp_timer_get_time() / 1000) < start_time + 2000) {
        media_lib_thread_sleep(30);
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
        };
        while (esp_capture_sink_acquire_frame(capture_path, &frame, true) == ESP_CAPTURE_ERR_OK) {
            av_render_audio_data_t audio_data = {
                .data = frame.data,
                .size = frame.size,
                .pts = frame.pts,
            };
            av_render_add_audio_data(player_sys.player, &audio_data);
            esp_capture_sink_release_frame(capture_path, &frame);
        }
        frame.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO;
        while (esp_capture_sink_acquire_frame(capture_path, &frame, true) == ESP_CAPTURE_ERR_OK) {
            av_render_video_data_t video_data = {
                .data = frame.data,
                .size = frame.size,
                .pts = frame.pts,
            };
            av_render_add_video_data(player_sys.player, &video_data);
            esp_capture_sink_release_frame(capture_path, &frame);
        }
    }
    esp_capture_stop(capture_sys.capture_handle);
    av_render_reset(player_sys.player);
    return 0;
}

static void music_play_thread(void *arg)
{
    // Suppose all music is AAC
    av_render_audio_info_t render_aud_info = {
        .codec = AV_RENDER_AUDIO_CODEC_AAC,
    };
    av_render_add_audio_stream(player_sys.player, &render_aud_info);
    int music_pos = 0;
    while (!music_stopping && music_duration >= 0) {
        uint32_t start_time = esp_timer_get_time() / 1000;
        int send_size = music_size - music_pos;
        const uint8_t *adts_header = music_to_play + music_pos;
        if (adts_header[0] != 0xFF) {
            send_size = 0;
        } else {
            int frame_size = ((adts_header[3] & 0x03) << 11) | (adts_header[4] << 3) | (adts_header[5] >> 5);
            if (frame_size < send_size) {
                send_size = frame_size;
            }
        }
        if (send_size) {
            av_render_audio_data_t audio_data = {
                .data = (uint8_t *)adts_header,
                .size = send_size,
            };
            int ret = av_render_add_audio_data(player_sys.player, &audio_data);
            if (ret != 0) {
                break;
            }
            music_pos += send_size;
        }
        if (music_pos >= music_size || send_size == 0) {
            music_pos = 0;
            // Play one loop only
            if (music_duration == 0) {
                av_render_fifo_stat_t stat = { 0 };
                while (!music_stopping) {
                    av_render_get_audio_fifo_level(player_sys.player, &stat);
                    if (stat.data_size > 0) {
                        media_lib_thread_sleep(50);
                        continue;
                    }
                    break;
                }
                break;
            }
        }
        uint32_t end_time = esp_timer_get_time() / 1000;
        if (music_duration) {
            music_duration -= end_time - start_time;
        }
    }
    av_render_reset(player_sys.player);
    music_stopping = false;
    music_playing = false;
    media_lib_thread_destroy(NULL);
}

int play_music(const uint8_t *data, int size, int duration)
{
    if (music_playing) {
        ESP_LOGE(TAG, "Music is playing, stop automatically");
        stop_music();
    }
    music_playing = true;
    music_to_play = data;
    music_size = size;
    music_duration = duration;
    media_lib_thread_handle_t thread;
    int ret = media_lib_thread_create_from_scheduler(&thread, "music_player", music_play_thread, NULL);
    if (ret != 0) {
        music_playing = false;
        ESP_LOGE(TAG, "Fail to create music_player thread");
        return ret;
    }
    return 0;
}

int stop_music(void)
{
    if (music_playing) {
        music_stopping = true;

        // 添加超时机制，最多等待5秒，避免看门狗复位
        int timeout_count = 0;
        const int max_timeout = 250;  // 5秒 (250 * 20ms)

        while (music_stopping && timeout_count < max_timeout) {
            media_lib_thread_sleep(20);
            timeout_count++;
        }

        if (music_stopping) {
            ESP_LOGE(TAG, "Music stop timeout after 5 seconds, force reset flags");
            music_stopping = false;
            music_playing = false;
        }
    }
    return 0;
}

// 音量控制相关函数
static float current_playback_volume = 70.0f;  // 默认播放音量70%
static float current_record_gain = 35.0f;      // 默认录音增益18%（降低以减少底噪）

// 噪声门限参数
static int noise_gate_threshold = 0;  // 0表示禁用，>0表示启用（建议200-800）
static bool noise_gate_enabled = false;

#define AUDIO_SETTINGS_NAMESPACE "audio-set"
#define AUDIO_VOL_KEY            "out_vol"

static bool    s_volume_loaded = false;
static uint8_t s_stored_volume = UINT8_MAX;

static void audio_settings_store(void)
{
    uint8_t volume_u8 = (uint8_t)(current_playback_volume + 0.5f);
    if (s_stored_volume == volume_u8) {
        return; // already stored
    }
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(AUDIO_SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to open audio settings namespace: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_u8(handle, AUDIO_VOL_KEY, volume_u8);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to store audio volume: %s", esp_err_to_name(err));
    } else {
        s_stored_volume = volume_u8;
        ESP_LOGI(TAG, "Persist playback volume %u%%", (unsigned)volume_u8);
    }
    nvs_close(handle);
}

static void audio_settings_load(void)
{
    if (s_volume_loaded) {
        return;
    }
    s_stored_volume = (uint8_t)(current_playback_volume + 0.5f);
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(AUDIO_SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "No stored audio settings yet: %s", esp_err_to_name(err));
        s_volume_loaded = true;
        return;
    }
    uint8_t volume_u8 = 0;
    err = nvs_get_u8(handle, AUDIO_VOL_KEY, &volume_u8);
    if (err == ESP_OK) {
        if (volume_u8 <= 100) {
            current_playback_volume = (float)volume_u8;
            s_stored_volume = volume_u8;
            ESP_LOGI(TAG, "Restore playback volume to %u%%", (unsigned)volume_u8);
        } else {
            ESP_LOGW(TAG, "Invalid stored volume %u", (unsigned)volume_u8);
        }
    }
    nvs_close(handle);
    s_volume_loaded = true;

    // 应用播放音量
    esp_codec_dev_handle_t playback_handle = get_playback_handle();
    if (playback_handle) {
        esp_err_t set_ret = esp_codec_dev_set_out_vol(playback_handle, current_playback_volume);
        if (set_ret != ESP_OK) {
            ESP_LOGW(TAG, "Fail to apply restored volume: %s", esp_err_to_name(set_ret));
        }
    } else {
        ESP_LOGW(TAG, "Playback handle not ready when restoring volume");
    }

    // 应用录音增益（防止削波失真）
    esp_codec_dev_handle_t record_handle = get_record_handle();
    if (record_handle) {
        esp_err_t set_ret = esp_codec_dev_set_in_gain(record_handle, current_record_gain);
        if (set_ret == ESP_OK) {
            ESP_LOGI(TAG, "Set record gain to %.1f%%", current_record_gain);
        } else {
            ESP_LOGW(TAG, "Fail to set record gain: %s", esp_err_to_name(set_ret));
        }
    } else {
        ESP_LOGW(TAG, "Record handle not ready when setting gain");
    }
}

int audio_volume_up(void)
{
    audio_settings_load();
    esp_codec_dev_handle_t playback_handle = get_playback_handle();
    if (playback_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get playback handle");
        return -1;
    }

    current_playback_volume += 10.0f;
    if (current_playback_volume > 100.0f) {
        current_playback_volume = 100.0f;
    }

    esp_err_t ret = esp_codec_dev_set_out_vol(playback_handle, current_playback_volume);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Volume increased to %.1f%%", current_playback_volume);
        audio_settings_store();
    } else {
        ESP_LOGE(TAG, "Failed to set volume: %s", esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

int audio_volume_down(void)
{
    audio_settings_load();
    esp_codec_dev_handle_t playback_handle = get_playback_handle();
    if (playback_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get playback handle");
        return -1;
    }

    current_playback_volume -= 10.0f;
    if (current_playback_volume < 0.0f) {
        current_playback_volume = 0.0f;
    }

    esp_err_t ret = esp_codec_dev_set_out_vol(playback_handle, current_playback_volume);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Volume decreased to %.1f%%", current_playback_volume);
        audio_settings_store();
    } else {
        ESP_LOGE(TAG, "Failed to set volume: %s", esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

int audio_get_volume(void)
{
    audio_settings_load();
    ESP_LOGI(TAG, "Current playback volume: %.1f%%", current_playback_volume);
    ESP_LOGI(TAG, "Current record gain: %.1f%%", current_record_gain);
    return 0;
}

int audio_get_volume_percent(void)
{
    audio_settings_load();
    return (int)(current_playback_volume + 0.5f);
}

int audio_set_volume(float volume)
{
    audio_settings_load();
    esp_codec_dev_handle_t playback_handle = get_playback_handle();
    if (playback_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get playback handle");
        return -1;
    }

    if (volume < 0.0f) {
        volume = 0.0f;
    }
    if (volume > 100.0f) {
        volume = 100.0f;
    }

    esp_err_t ret = esp_codec_dev_set_out_vol(playback_handle, volume);
    if (ret == ESP_OK) {
        current_playback_volume = volume;
        ESP_LOGI(TAG, "Volume set to %.1f%%", current_playback_volume);
        audio_settings_store();
    } else {
        ESP_LOGE(TAG, "Failed to set volume: %s", esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

int audio_volume_cycle(void)
{
    audio_settings_load();
    esp_codec_dev_handle_t playback_handle = get_playback_handle();
    if (playback_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get playback handle");
        return -1;
    }

    current_playback_volume += 10.0f;
    if (current_playback_volume > 100.0f) {
        current_playback_volume = 0.0f;
    }

    esp_err_t ret = esp_codec_dev_set_out_vol(playback_handle, current_playback_volume);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set volume: %s", esp_err_to_name(ret));
        return -1;
    }
    ESP_LOGI(TAG, "Volume cycled to %.1f%%", current_playback_volume);
    audio_settings_store();
    return (int)current_playback_volume;
}

int audio_record_gain_up(void)
{
    audio_settings_load();
    esp_codec_dev_handle_t record_handle = get_record_handle();
    if (record_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get record handle");
        return -1;
    }

    current_record_gain += 5.0f;
    if (current_record_gain > 100.0f) {
        current_record_gain = 100.0f;
    }

    esp_err_t ret = esp_codec_dev_set_in_gain(record_handle, current_record_gain);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Record gain increased to %.1f%%", current_record_gain);
    } else {
        ESP_LOGE(TAG, "Failed to set record gain: %s", esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

int audio_record_gain_down(void)
{
    audio_settings_load();
    esp_codec_dev_handle_t record_handle = get_record_handle();
    if (record_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get record handle");
        return -1;
    }

    current_record_gain -= 5.0f;
    if (current_record_gain < 0.0f) {
        current_record_gain = 0.0f;
    }

    esp_err_t ret = esp_codec_dev_set_in_gain(record_handle, current_record_gain);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Record gain decreased to %.1f%%", current_record_gain);
    } else {
        ESP_LOGE(TAG, "Failed to set record gain: %s", esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

int audio_set_record_gain(float gain)
{
    audio_settings_load();
    esp_codec_dev_handle_t record_handle = get_record_handle();
    if (record_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get record handle");
        return -1;
    }

    if (gain < 0.0f) {
        gain = 0.0f;
    }
    if (gain > 100.0f) {
        gain = 100.0f;
    }

    esp_err_t ret = esp_codec_dev_set_in_gain(record_handle, gain);
    if (ret == ESP_OK) {
        current_record_gain = gain;
        ESP_LOGI(TAG, "Record gain set to %.1f%%", current_record_gain);
    } else {
        ESP_LOGE(TAG, "Failed to set record gain: %s", esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

// G.711 A-law解码表（仅用于幅度检测）
static int16_t alaw_to_linear(uint8_t alaw)
{
    alaw ^= 0x55;
    int16_t t = (alaw & 0x0f) << 4;
    int16_t seg = (alaw & 0x70) >> 4;

    switch (seg) {
        case 0: t += 8; break;
        case 1: t += 0x108; break;
        default: t += 0x108; t <<= seg - 1;
    }

    return (alaw & 0x80) ? t : -t;
}

// 设置噪声门限
int audio_set_noise_gate(int threshold)
{
    if (threshold < 0) {
        threshold = 0;
    }
    if (threshold > 10000) {
        threshold = 10000;
    }

    noise_gate_threshold = threshold;
    noise_gate_enabled = (threshold > 0);

    if (noise_gate_enabled) {
        ESP_LOGI(TAG, "Noise gate enabled, threshold: %d", noise_gate_threshold);
    } else {
        ESP_LOGI(TAG, "Noise gate disabled");
    }

    return 0;
}

// 获取噪声门限状态
int audio_get_noise_gate(void)
{
    ESP_LOGI(TAG, "Noise gate: %s, threshold: %d",
             noise_gate_enabled ? "enabled" : "disabled",
             noise_gate_threshold);
    return noise_gate_threshold;
}

// 应用噪声门限到G.711A数据
static void apply_noise_gate_g711a(uint8_t *data, int size)
{
    if (!noise_gate_enabled || noise_gate_threshold == 0) {
        return;
    }

    for (int i = 0; i < size; i++) {
        // 解码为线性值检查幅度
        int16_t linear = alaw_to_linear(data[i]);
        int amplitude = abs(linear);

        // 低于阈值时输出静音
        if (amplitude < noise_gate_threshold) {
            data[i] = 0xD5;  // G.711A静音值
        }
    }
}

// 应用噪声门限到PCM数据
static void apply_noise_gate_pcm(int16_t *data, int sample_count)
{
    if (!noise_gate_enabled || noise_gate_threshold == 0) {
        return;
    }

    for (int i = 0; i < sample_count; i++) {
        int amplitude = abs(data[i]);

        // 低于阈值时输出静音
        if (amplitude < noise_gate_threshold) {
            data[i] = 0;
        }
    }
}

// 麦克风测试：录制音频并输出到日志
int test_microphone(int duration_sec)
{
    if (capture_sys.capture_handle == NULL) {
        ESP_LOGE(TAG, "Capture system not initialized");
        return -1;
    }

    if (duration_sec < 1 || duration_sec > 10) {
        ESP_LOGE(TAG, "Duration must be between 1-10 seconds");
        return -1;
    }

    ESP_LOGI(TAG, "Starting microphone test for %d seconds...", duration_sec);

    // 设置音频采集参数（原始PCM，用于测试）
    esp_capture_sink_cfg_t sink_cfg = {
        .audio_info = {
            .format_id = ESP_CAPTURE_FMT_ID_PCM,  // 原始PCM格式
            .sample_rate = 8000,
            .channel = 1,
            .bits_per_sample = 16,
        },
        .video_info = {
            .format_id = ESP_CAPTURE_FMT_ID_NONE,  // 不采集视频
        },
    };

    // 创建采集路径
    esp_capture_sink_handle_t test_capture = NULL;
    if (esp_capture_sink_setup(capture_sys.capture_handle, 0, &sink_cfg, &test_capture) != ESP_CAPTURE_ERR_OK) {
        ESP_LOGE(TAG, "Failed to setup capture sink for test");
        return -1;
    }

    // 启动采集
    esp_capture_sink_enable(test_capture, ESP_CAPTURE_RUN_MODE_ALWAYS);
    esp_capture_start(capture_sys.capture_handle);

    // 统计信息
    uint32_t total_frames = 0;
    uint32_t total_bytes = 0;
    int16_t max_amplitude = 0;
    int16_t min_amplitude = 0;
    uint64_t sum_amplitude = 0;
    uint32_t clipping_samples = 0;  // 削波样本计数

    // 高通滤波器参数 (简单的一阶IIR滤波器)
    float alpha = 0.95f;  // 滤波系数（截止频率约100Hz）
    int32_t prev_input = 0;
    int32_t prev_output = 0;

    uint32_t start_time = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t test_duration_ms = duration_sec * 1000;

    ESP_LOGI(TAG, "Recording... Please speak into the microphone");

    while ((uint32_t)(esp_timer_get_time() / 1000) < start_time + test_duration_ms) {
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
        };

        if (esp_capture_sink_acquire_frame(test_capture, &frame, true) == ESP_CAPTURE_ERR_OK) {
            total_frames++;
            total_bytes += frame.size;

            // 分析音频幅度
            int16_t *samples = (int16_t *)frame.data;
            int sample_count = frame.size / 2;

            for (int i = 0; i < sample_count; i++) {
                int16_t sample = samples[i];

                // 检测削波
                if (sample >= 32700 || sample <= -32700) {
                    clipping_samples++;
                }

                // 应用高通滤波器（移除直流和低频噪声）
                int32_t filtered = (int32_t)(alpha * (prev_output + sample - prev_input));
                prev_input = sample;
                prev_output = filtered;

                // 限幅防止溢出
                if (filtered > 32767) filtered = 32767;
                if (filtered < -32768) filtered = -32768;
                int16_t filtered_sample = (int16_t)filtered;

                if (filtered_sample > max_amplitude) max_amplitude = filtered_sample;
                if (filtered_sample < min_amplitude) min_amplitude = filtered_sample;
                sum_amplitude += abs(filtered_sample);
            }

            esp_capture_sink_release_frame(test_capture, &frame);
        }
        media_lib_thread_sleep(10);
    }

    // 停止采集
    esp_capture_stop(capture_sys.capture_handle);

    // 输出测试结果
    ESP_LOGI(TAG, "=== Microphone Test Results ===");
    ESP_LOGI(TAG, "Duration: %d seconds", duration_sec);
    ESP_LOGI(TAG, "Total frames: %lu", (unsigned long)total_frames);
    ESP_LOGI(TAG, "Total bytes: %lu", (unsigned long)total_bytes);
    ESP_LOGI(TAG, "Bytes/sec: %lu", (unsigned long)(total_bytes / duration_sec));

    if (total_frames > 0) {
        int avg_amplitude = (int)(sum_amplitude / (total_bytes / 2));
        float clipping_percent = (float)clipping_samples * 100.0f / (total_bytes / 2);

        ESP_LOGI(TAG, "Max amplitude: %d", max_amplitude);
        ESP_LOGI(TAG, "Min amplitude: %d", min_amplitude);
        ESP_LOGI(TAG, "Avg amplitude: %d", avg_amplitude);
        ESP_LOGI(TAG, "Clipping samples: %lu (%.2f%%)", (unsigned long)clipping_samples, clipping_percent);

        // 计算信噪比估计
        int peak_signal = (max_amplitude > -min_amplitude) ? max_amplitude : -min_amplitude;
        if (avg_amplitude > 0) {
            float snr_estimate = (float)peak_signal / avg_amplitude;
            ESP_LOGI(TAG, "SNR estimate: %.1f:1", snr_estimate);
        }

        if (clipping_percent > 1.0f) {
            ESP_LOGW(TAG, "⚠ High clipping detected (%.1f%%) - reduce gain!", clipping_percent);
        } else if (max_amplitude > 100 || min_amplitude < -100) {
            ESP_LOGI(TAG, "✓ Microphone is working - detected audio signal");
        } else {
            ESP_LOGW(TAG, "⚠ Low signal detected - microphone may not be working properly");
        }
    } else {
        ESP_LOGE(TAG, "✗ No audio frames captured - microphone failure!");
    }
    ESP_LOGI(TAG, "===============================");

    return 0;
}

// 录制并播放音频（用于测试麦克风+扬声器）
int record_and_playback(int duration_sec)
{
    if (capture_sys.capture_handle == NULL) {
        ESP_LOGE(TAG, "Capture system not initialized");
        return -1;
    }
    if (player_sys.player == NULL) {
        ESP_LOGE(TAG, "Player system not initialized");
        return -1;
    }

    if (duration_sec < 1 || duration_sec > 10) {
        ESP_LOGE(TAG, "Duration must be between 1-10 seconds");
        return -1;
    }

    ESP_LOGI(TAG, "=== Record and Playback Test ===");
    ESP_LOGI(TAG, "Recording for %d seconds...", duration_sec);

    // 设置音频采集参数（G.711A，与WebRTC一致）
    esp_capture_sink_cfg_t sink_cfg = {
        .audio_info = {
            .format_id = ESP_CAPTURE_FMT_ID_G711A,
            .sample_rate = 8000,
            .channel = 1,
            .bits_per_sample = 16,
        },
        .video_info = {
            .format_id = ESP_CAPTURE_FMT_ID_NONE,
        },
    };

    // 创建采集路径
    esp_capture_sink_handle_t record_path = NULL;
    if (esp_capture_sink_setup(capture_sys.capture_handle, 0, &sink_cfg, &record_path) != ESP_CAPTURE_ERR_OK) {
        ESP_LOGE(TAG, "Failed to setup capture sink");
        return -1;
    }

    // 分配录音缓冲区（8kHz * 1字节G711 * 时长）
    int buffer_size = 8000 * duration_sec;
    uint8_t *audio_buffer = malloc(buffer_size);
    if (!audio_buffer) {
        ESP_LOGE(TAG, "Failed to allocate audio buffer");
        return -1;
    }

    // 启动采集
    esp_capture_sink_enable(record_path, ESP_CAPTURE_RUN_MODE_ALWAYS);
    esp_capture_start(capture_sys.capture_handle);

    // 录音
    int recorded_bytes = 0;
    uint32_t start_time = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t record_duration_ms = duration_sec * 1000;

    while ((uint32_t)(esp_timer_get_time() / 1000) < start_time + record_duration_ms) {
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
        };

        if (esp_capture_sink_acquire_frame(record_path, &frame, true) == ESP_CAPTURE_ERR_OK) {
            int copy_size = frame.size;
            if (recorded_bytes + copy_size > buffer_size) {
                copy_size = buffer_size - recorded_bytes;
            }
            if (copy_size > 0) {
                memcpy(audio_buffer + recorded_bytes, frame.data, copy_size);
                recorded_bytes += copy_size;
            }
            esp_capture_sink_release_frame(record_path, &frame);
        }
        media_lib_thread_sleep(10);
    }

    // 停止采集
    esp_capture_stop(capture_sys.capture_handle);

    ESP_LOGI(TAG, "Recorded %d bytes", recorded_bytes);

    // 应用噪声门限
    if (noise_gate_enabled) {
        ESP_LOGI(TAG, "Applying noise gate (threshold: %d)...", noise_gate_threshold);
        apply_noise_gate_g711a(audio_buffer, recorded_bytes);
    }

    ESP_LOGI(TAG, "Playing back...");

    // 重置播放器以清除之前的音频流配置
    av_render_reset(player_sys.player);

    // 播放录音
    av_render_audio_info_t render_aud_info = {
        .codec = AV_RENDER_AUDIO_CODEC_G711A,
        .sample_rate = 8000,
        .channel = 1,
    };
    av_render_add_audio_stream(player_sys.player, &render_aud_info);

    // 分帧播放（每次80字节 = 10ms @ 8kHz）
    int pos = 0;
    while (pos < recorded_bytes) {
        int frame_size = 80;
        if (pos + frame_size > recorded_bytes) {
            frame_size = recorded_bytes - pos;
        }

        av_render_audio_data_t audio_data = {
            .data = audio_buffer + pos,
            .size = frame_size,
        };

        int ret = av_render_add_audio_data(player_sys.player, &audio_data);
        if (ret != 0) {
            ESP_LOGE(TAG, "Failed to play audio");
            break;
        }

        pos += frame_size;
        media_lib_thread_sleep(10);
    }

    // 等待播放完成
    ESP_LOGI(TAG, "Waiting for playback to finish...");
    av_render_fifo_stat_t stat = { 0 };
    while (1) {
        av_render_get_audio_fifo_level(player_sys.player, &stat);
        if (stat.data_size == 0) {
            break;
        }
        media_lib_thread_sleep(50);
    }

    av_render_reset(player_sys.player);
    free(audio_buffer);

    ESP_LOGI(TAG, "=== Test Complete ===");
    return 0;
}
