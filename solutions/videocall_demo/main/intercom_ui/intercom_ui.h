#pragma once

#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    void (*answer)(void *ctx);
    void (*hangup)(void *ctx);
    void (*open_door)(void *ctx);
} intercom_ui_callbacks_t;

esp_err_t intercom_ui_init(const intercom_ui_callbacks_t *cbs, void *ctx);
void intercom_ui_show_idle(void);
void intercom_ui_show_incoming(const char *caller_name);
void intercom_ui_show_calling(const char *peer_name);
void intercom_ui_show_in_call(const char *peer_name);
void intercom_ui_show_call_ended(void);
void intercom_ui_set_video_active(bool active);
lv_obj_t *intercom_ui_get_video_layer(void);
void intercom_ui_show_volume(int percent);

void intercom_ui_handle_answer(void);
void intercom_ui_handle_hangup(void);
void intercom_ui_handle_open_door(void);
