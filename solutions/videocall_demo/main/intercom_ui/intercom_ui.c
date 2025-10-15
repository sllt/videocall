#include "intercom_ui/intercom_ui.h"

#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "intercom_ui/ui/ui.h"
#include "intercom_ui/ui/ui_clock_logic.h"

typedef enum {
    UI_EVENT_IDLE,
    UI_EVENT_INCOMING,
    UI_EVENT_CALLING,
    UI_EVENT_IN_CALL,
    UI_EVENT_ENDED,
    UI_EVENT_VIDEO_ACTIVE,
} intercom_ui_event_t;

typedef enum {
    INTERCOM_VIEW_IDLE,
    INTERCOM_VIEW_INCOMING,
    INTERCOM_VIEW_CALLING,
    INTERCOM_VIEW_IN_CALL,
    INTERCOM_VIEW_ENDED,
} intercom_ui_view_t;

typedef struct {
    intercom_ui_callbacks_t callbacks;
    void                   *ctx;
    bool                    initialized;
    bool                    video_active;
    intercom_ui_view_t      desired_view;
    bool                    desired_video_active;
} intercom_ui_state_t;

typedef struct {
    intercom_ui_event_t type;
    bool                flag;
    char                name[64];
} intercom_ui_msg_t;

static const char *TAG = "INTERCOM_UI";
static intercom_ui_state_t s_ui;
static lv_obj_t           *s_volume_panel = NULL;
static lv_obj_t           *s_volume_bar = NULL;
static lv_timer_t         *s_volume_timer = NULL;

LV_IMG_DECLARE(icons8_audio_50);

static void volume_panel_hide_cb(lv_timer_t *timer)
{
    LV_UNUSED(timer);
    if (s_volume_panel) {
        lv_obj_add_flag(s_volume_panel, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_volume_timer) {
        lv_timer_pause(s_volume_timer);
    }
}

static void volume_panel_async_cb(void *user_data)
{
    int percent = (int)(intptr_t)user_data;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;

    if (!s_volume_panel) {
        s_volume_panel = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_volume_panel);
        lv_obj_set_size(s_volume_panel, 240, 50);  // 缩小高度，只显示进度条
        lv_obj_set_style_bg_color(s_volume_panel, lv_color_hex(0x202020), 0);
        lv_obj_set_style_bg_opa(s_volume_panel, LV_OPA_80, 0);
        lv_obj_set_style_radius(s_volume_panel, 12, 0);
        lv_obj_set_style_pad_hor(s_volume_panel, 20, 0);
        lv_obj_set_style_pad_ver(s_volume_panel, 12, 0);
        lv_obj_set_align(s_volume_panel, LV_ALIGN_BOTTOM_MID);
        lv_obj_set_y(s_volume_panel, -60);

        // 删除音频图标，只保留进度条

        s_volume_bar = lv_bar_create(s_volume_panel);
        lv_bar_set_range(s_volume_bar, 0, 100);
        lv_obj_set_width(s_volume_bar, 200);
        lv_obj_set_height(s_volume_bar, 14);
        lv_obj_set_style_bg_color(s_volume_bar, lv_color_hex(0x444444), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_volume_bar, LV_OPA_60, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_volume_bar, lv_palette_main(LV_PALETTE_LIGHT_BLUE), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(s_volume_bar, LV_OPA_100, LV_PART_INDICATOR);
        lv_obj_align(s_volume_bar, LV_ALIGN_CENTER, 0, 0);  // 居中对齐

        s_volume_timer = lv_timer_create(volume_panel_hide_cb, 1200, NULL);
        lv_timer_pause(s_volume_timer);
    }

    lv_bar_set_value(s_volume_bar, percent, LV_ANIM_OFF);
    lv_obj_clear_flag(s_volume_panel, LV_OBJ_FLAG_HIDDEN);
    if (s_volume_timer) {
        lv_timer_reset(s_volume_timer);
        lv_timer_resume(s_volume_timer);
    }
}

static void intercom_ui_dispatch(void *arg)
{
    intercom_ui_msg_t *msg = (intercom_ui_msg_t *)arg;
    if (!msg) {
        return;
    }

    bool view_event = (msg->type == UI_EVENT_IDLE || msg->type == UI_EVENT_INCOMING ||
                       msg->type == UI_EVENT_CALLING || msg->type == UI_EVENT_IN_CALL ||
                       msg->type == UI_EVENT_ENDED);
    if (view_event) {
        intercom_ui_view_t expected = s_ui.desired_view;
        intercom_ui_view_t incoming = INTERCOM_VIEW_IDLE;
        switch (msg->type) {
            case UI_EVENT_INCOMING:
                incoming = INTERCOM_VIEW_INCOMING;
                break;
            case UI_EVENT_CALLING:
                incoming = INTERCOM_VIEW_CALLING;
                break;
            case UI_EVENT_IN_CALL:
                incoming = INTERCOM_VIEW_IN_CALL;
                break;
            case UI_EVENT_ENDED:
                incoming = INTERCOM_VIEW_ENDED;
                break;
            default:
                incoming = INTERCOM_VIEW_IDLE;
                break;
        }
        if (incoming != expected) {
            heap_caps_free(msg);
            return;
        }
    } else if (msg->type == UI_EVENT_VIDEO_ACTIVE) {
        if (msg->flag != s_ui.desired_video_active) {
            heap_caps_free(msg);
            return;
        }
    }

    switch (msg->type) {
        case UI_EVENT_IDLE:
            lv_disp_load_scr(ui_SquarelineDemoClock);
            ui_set_video_display_active(false);
            break;
        case UI_EVENT_INCOMING:
            lv_disp_load_scr(ui_SquarelineDemoCall);
            ui_call_show_pre_connect_layout();
            if (msg->name[0] != '\0' && ui_SquarelineDemoCall_Small_label_Elena) {
                lv_label_set_text(ui_SquarelineDemoCall_Small_label_Elena, msg->name);
            }
            if (ui_SquarelineDemoCall_Small_label_Incoming) {
                // 检查当前是否显示"接听中..."，如果是则保留，不覆盖
                const char *current_text = lv_label_get_text(ui_SquarelineDemoCall_Small_label_Incoming);
                if (current_text == NULL || strcmp(current_text, "接听中...") != 0) {
                    lv_label_set_text(ui_SquarelineDemoCall_Small_label_Incoming, "接听 / 挂断");
                }
            }
            ui_set_video_display_active(false);
            break;
        case UI_EVENT_CALLING:
            lv_disp_load_scr(ui_SquarelineDemoCall);
            ui_call_show_pre_connect_layout();
            if (msg->name[0] != '\0' && ui_SquarelineDemoCall_Small_label_Elena) {
                lv_label_set_text(ui_SquarelineDemoCall_Small_label_Elena, msg->name);
            }
            if (ui_SquarelineDemoCall_Small_label_Incoming) {
                lv_label_set_text(ui_SquarelineDemoCall_Small_label_Incoming, "接听中...");
            }
            break;
        case UI_EVENT_IN_CALL:
            lv_disp_load_scr(ui_SquarelineDemoCall);
            ui_call_show_in_call_layout();
            if (msg->name[0] != '\0' && ui_SquarelineDemoCall_Small_label_Elena) {
                lv_label_set_text(ui_SquarelineDemoCall_Small_label_Elena, msg->name);
            }
            if (ui_SquarelineDemoCall_Small_label_Incoming) {
                lv_label_set_text(ui_SquarelineDemoCall_Small_label_Incoming, "通话中");
            }
            break;
        case UI_EVENT_ENDED:
            ui_call_show_pre_connect_layout();
            if (ui_SquarelineDemoCall_Small_label_Incoming) {
                lv_label_set_text(ui_SquarelineDemoCall_Small_label_Incoming, "通话结束");
            }
            ui_set_video_display_active(false);
            break;
        case UI_EVENT_VIDEO_ACTIVE:
            ui_set_video_display_active(msg->flag);
            s_ui.video_active = msg->flag;
            break;
    }

    if (view_event) {
        switch (msg->type) {
            case UI_EVENT_IDLE:
                s_ui.desired_view = INTERCOM_VIEW_IDLE;
                break;
            case UI_EVENT_INCOMING:
                s_ui.desired_view = INTERCOM_VIEW_INCOMING;
                break;
            case UI_EVENT_CALLING:
                s_ui.desired_view = INTERCOM_VIEW_CALLING;
                break;
            case UI_EVENT_IN_CALL:
                s_ui.desired_view = INTERCOM_VIEW_IN_CALL;
                break;
            case UI_EVENT_ENDED:
                s_ui.desired_view = INTERCOM_VIEW_ENDED;
                break;
            default:
                break;
        }
    }

    lv_obj_t *video_layer = ui_get_video_canvas();
    if (video_layer && ui_SquarelineDemoCall) {
        lv_obj_set_size(video_layer, lv_obj_get_width(ui_SquarelineDemoCall), lv_obj_get_height(ui_SquarelineDemoCall));
    }

    heap_caps_free(msg);
}

static esp_err_t intercom_ui_post_event(intercom_ui_event_t type, const char *name, bool flag)
{
    intercom_ui_msg_t *msg = (intercom_ui_msg_t *)heap_caps_malloc(sizeof(intercom_ui_msg_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!msg) {
        ESP_LOGE(TAG, "Failed to allocate UI message");
        return ESP_ERR_NO_MEM;
    }
    msg->type = type;
    msg->flag = flag;
    if (name) {
        strlcpy(msg->name, name, sizeof(msg->name));
    } else {
        msg->name[0] = '\0';
    }

    if (lv_async_call(intercom_ui_dispatch, msg) != LV_RES_OK) {
        heap_caps_free(msg);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t intercom_ui_init(const intercom_ui_callbacks_t *cbs, void *ctx)
{
    if (s_ui.initialized) {
        return ESP_OK;
    }

    if (cbs) {
        s_ui.callbacks = *cbs;
    } else {
        memset(&s_ui.callbacks, 0, sizeof(s_ui.callbacks));
    }
    s_ui.ctx = ctx;

    squareline_demo_ui_init();
    ui_clock_start_real_time();
    s_ui.initialized = true;
    s_ui.desired_view = INTERCOM_VIEW_IDLE;
    s_ui.desired_video_active = false;

    intercom_ui_post_event(UI_EVENT_IDLE, NULL, false);
    return ESP_OK;
}

lv_obj_t *intercom_ui_get_video_layer(void)
{
    return ui_get_video_canvas();
}

void intercom_ui_show_idle(void)
{
    s_ui.desired_view = INTERCOM_VIEW_IDLE;
    intercom_ui_post_event(UI_EVENT_IDLE, NULL, false);
}

void intercom_ui_show_incoming(const char *caller_name)
{
    s_ui.desired_view = INTERCOM_VIEW_INCOMING;
    intercom_ui_post_event(UI_EVENT_INCOMING, caller_name, false);
}

void intercom_ui_show_calling(const char *peer_name)
{
    s_ui.desired_view = INTERCOM_VIEW_CALLING;
    intercom_ui_post_event(UI_EVENT_CALLING, peer_name, false);
}

void intercom_ui_show_in_call(const char *peer_name)
{
    s_ui.desired_view = INTERCOM_VIEW_IN_CALL;
    intercom_ui_post_event(UI_EVENT_IN_CALL, peer_name, true);
    intercom_ui_set_video_active(true);
}

void intercom_ui_show_call_ended(void)
{
    s_ui.desired_view = INTERCOM_VIEW_ENDED;
    intercom_ui_post_event(UI_EVENT_ENDED, NULL, false);
}

void intercom_ui_set_video_active(bool active)
{
    s_ui.desired_video_active = active;
    intercom_ui_post_event(UI_EVENT_VIDEO_ACTIVE, NULL, active);
}

static void update_answering_text_async_cb(void *arg)
{
    (void)arg;
    // 更新UI文字为"接听中..."
    if (ui_SquarelineDemoCall_Small_label_Incoming) {
        lv_label_set_text(ui_SquarelineDemoCall_Small_label_Incoming, "接听中...");
    }
}

void intercom_ui_handle_answer(void)
{
    // 先更新UI显示"接听中..."
    lv_async_call(update_answering_text_async_cb, NULL);

    // 然后调用接听回调
    if (s_ui.callbacks.answer) {
        s_ui.callbacks.answer(s_ui.ctx);
    }
}

void intercom_ui_handle_hangup(void)
{
    if (s_ui.callbacks.hangup) {
        s_ui.callbacks.hangup(s_ui.ctx);
    }
}

void intercom_ui_handle_open_door(void)
{
    if (s_ui.callbacks.open_door) {
        s_ui.callbacks.open_door(s_ui.ctx);
    }
}

void intercom_ui_show_volume(int percent)
{
    lv_async_call(volume_panel_async_cb, (void *)(intptr_t)percent);
}
