/* Video Call Demo

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#pragma once

#include <stdbool.h>
#include "esp_err.h"

#include "settings.h"
#include "media_sys.h"
#include "network.h"
#include "sys_state.h"

typedef enum {
    VIDEO_CALL_STATE_NONE,
    VIDEO_CALL_STATE_RINGING,
    VIDEO_CALL_STATE_CONNECTING,
    VIDEO_CALL_STATE_CONNECTED,
} video_call_state_t;

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Initialize for board
 */
void init_board(void);

/**
 * @brief  Start WebRTC
 *
 * @param[in]  url  Signaling URL
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to start
 */
int start_webrtc(char *url);

/**
 * @brief  Query WebRTC status
 */
void query_webrtc(void);

/**
 * @brief  Increase audio volume
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to increase volume
 */
int audio_volume_up(void);

/**
 * @brief  Decrease audio volume
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to decrease volume
 */
int audio_volume_down(void);

/**
 * @brief  Get current audio volume
 *
 * @return
 *      - 0       On success
 */
int audio_get_volume(void);

/**
 * @brief  Get playback volume percentage (0-100)
 */
int audio_get_volume_percent(void);

/**
 * @brief  Set audio volume to specific level
 *
 * @param[in]  volume  Volume level (0.0 - 100.0)
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to set volume
 */
int audio_set_volume(float volume);

/**
 * @brief  Increase audio volume and wrap to minimum when exceeding maximum
 *
 * @return New volume percentage (0-100), or -1 on failure
 */
int audio_volume_cycle(void);

/**
 * @brief Initialize and query bell sound control state
 */
void sound_control_init(void);
bool sound_control_is_enabled(void);
esp_err_t sound_control_set_enabled(bool enable);

/**
 * @brief  Stop WebRTC
 *
 * @return
 *      - 0       On success
 *      - Others  Fail to stop
 */
int stop_webrtc(void);
bool webrtc_is_closing(void);

void webrtc_ui_answer(void *ctx);
void webrtc_ui_hangup(void *ctx);
void webrtc_ui_open_door(void *ctx);

video_call_state_t video_call_get_state(void);
bool video_call_is_initiator(void);

void app_backlight_user_activity(void);
void app_backlight_pause_dim(bool pause);

#ifdef __cplusplus
}
#endif
