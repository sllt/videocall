/**
 * LVGL-based video render for av_render
 *
 * Pushes RGB565 frames into an LVGL image object to avoid direct esp_lcd drawing
 * conflicts with other LVGL UI.
 */

#include <string.h>
#include "video_render.h"
#include "media_lib_os.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_video_codec_utils.h"
#include "lvgl.h"

#define TAG "LVGL_RENDER"

typedef struct {
    av_render_video_frame_info_t info;
    lv_obj_t                    *img;
    lv_img_dsc_t                 dsc;
    lv_color_t                  *buf[2];
    size_t                       buf_alloc[2];
    int                          sel;
    size_t                       buf_size_bytes;
    size_t                       visible_size_bytes;
    volatile uint32_t            frame_ver;
    volatile uint32_t            consumed_ver;
    lv_timer_t                  *timer;
} lvgl_render_t;

static lvgl_render_t *s_lv = NULL; // single instance support
static lv_obj_t      *s_target_parent = NULL;
static void lvgl_render_timer_cb(lv_timer_t *t)
{
    (void)t;
    lvgl_render_t *lv = s_lv;
    if (!lv || lv->buf[0] == NULL) {
        return;
    }
    if (lv->img && !lv_obj_is_valid(lv->img)) {
        lv->img = NULL;
    }
    if (s_target_parent && !lv_obj_is_valid(s_target_parent)) {
        s_target_parent = NULL;
    }
    if (s_target_parent == NULL) {
        if (lv->img) {
            lv_obj_del(lv->img);
            lv->img = NULL;
        }
        lv->consumed_ver = lv->frame_ver;
        return;
    }

    if (lv->img == NULL) {
        lv->img = lv_img_create(s_target_parent);
        lv_obj_set_size(lv->img, lv->info.width, lv->info.height);
        lv_obj_align(lv->img, LV_ALIGN_CENTER, 0, 0);
        lv_obj_move_background(lv->img);
    } else if (lv_obj_get_parent(lv->img) != s_target_parent) {
        lv_obj_set_parent(lv->img, s_target_parent);
        lv_obj_align(lv->img, LV_ALIGN_CENTER, 0, 0);
        lv_obj_move_background(lv->img);
    }

    if (lv->consumed_ver == lv->frame_ver) {
        return;
    }

    const void *data = (const void *)lv->buf[lv->sel];
    lv->dsc.data = data;
    lv->dsc.data_size = lv->visible_size_bytes;
    lv_img_set_src(lv->img, &lv->dsc);
    lv_obj_invalidate(lv->img);
    lv->consumed_ver = lv->frame_ver;
}

static video_render_handle_t lvgl_render_open(void *cfg, int size)
{
    (void)cfg;
    (void)size;
    // Ensure LVGL display exists
    if (lv_disp_get_default() == NULL) {
        ESP_LOGE(TAG, "LVGL not initialized or no display");
        return NULL;
    }
    lvgl_render_t *lv = (lvgl_render_t *)media_lib_calloc(1, sizeof(lvgl_render_t));
    if (!lv) return NULL;
    s_lv = lv;
    lv->timer = lv_timer_create(lvgl_render_timer_cb, 100, NULL);
    if (lv->timer == NULL) {
        ESP_LOGE(TAG, "Failed to create LVGL render timer");
        media_lib_free(lv);
        s_lv = NULL;
        return NULL;
    }
    return lv;
}

static bool lvgl_render_format_supported(video_render_handle_t h, av_render_video_frame_type_t frame_type)
{
    (void)h;
    // Expect RGB565 frames
    return (frame_type == AV_RENDER_VIDEO_RAW_TYPE_RGB565 || frame_type == AV_RENDER_VIDEO_RAW_TYPE_RGB565_BE);
}

static int lvgl_render_set_frame_info(video_render_handle_t h, av_render_video_frame_info_t *info)
{
    lvgl_render_t *lv = (lvgl_render_t *)h;
    if (!lv || !info) return ESP_MEDIA_ERR_INVALID_ARG;
    if (!lvgl_render_format_supported(h, info->type)) return ESP_MEDIA_ERR_NOT_SUPPORT;

    memcpy(&lv->info, info, sizeof(av_render_video_frame_info_t));

    // Prepare LVGL image descriptor
    memset(&lv->dsc, 0, sizeof(lv->dsc));
    lv->dsc.header.always_zero = 0;
    lv->dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    lv->dsc.header.w = info->width;
    lv->dsc.header.h = info->height;

    size_t pixels = (size_t)info->width * (size_t)info->height;
    size_t pixel_bytes = pixels * sizeof(lv_color_t);
    size_t aligned_width = (size_t)((info->width + 15) & ~15);
    size_t aligned_height = (size_t)((info->height + 15) & ~15);
    size_t aligned_bytes = aligned_width * aligned_height * sizeof(lv_color_t);
    const size_t extra_bytes = 32 * 1024;
    size_t request_bytes = aligned_bytes + extra_bytes;
    if (lv->buf_size_bytes != request_bytes || lv->buf[0] == NULL || lv->buf[1] == NULL) {
        if (lv->buf[0]) {
            esp_video_codec_free(lv->buf[0]);
            lv->buf[0] = NULL;
        }
        if (lv->buf[1]) {
            esp_video_codec_free(lv->buf[1]);
            lv->buf[1] = NULL;
        }
        uint32_t actual_0 = 0;
        uint32_t actual_1 = 0;
        lv->buf[0] = (lv_color_t *)esp_video_codec_align_alloc(64, request_bytes, &actual_0);
        lv->buf[1] = (lv_color_t *)esp_video_codec_align_alloc(64, request_bytes, &actual_1);
        if (!lv->buf[0] || !lv->buf[1]) {
            ESP_LOGE(TAG, "Fail to allocate LVGL video buffers %u bytes", (unsigned)request_bytes);
            if (lv->buf[0]) {
                esp_video_codec_free(lv->buf[0]);
                lv->buf[0] = NULL;
            }
            if (lv->buf[1]) {
                esp_video_codec_free(lv->buf[1]);
                lv->buf[1] = NULL;
            }
            lv->buf_size_bytes = 0;
            return ESP_MEDIA_ERR_NO_MEM;
        }
        lv->buf_alloc[0] = (size_t)actual_0;
        lv->buf_alloc[1] = (size_t)actual_1;
    }
    lv->buf_size_bytes = request_bytes;
    lv->sel = 0;
    lv->frame_ver = 0;
    lv->consumed_ver = 0;
    // 保存原始像素尺寸用于 LVGL 图像描述
    lv->visible_size_bytes = pixel_bytes;
    lv->dsc.data_size = pixel_bytes;
    return 0;
}

static int lvgl_render_write(video_render_handle_t h, av_render_video_frame_t *video_data)
{
    lvgl_render_t *lv = (lvgl_render_t *)h;
    if (!lv || !video_data || video_data->size == 0) return ESP_MEDIA_ERR_INVALID_ARG;
    if (!lv->buf[0]) return ESP_MEDIA_ERR_WRONG_STATE;

    // Prefer zero-copy if decoder output points to our buffers
    size_t needed = lv->visible_size_bytes;
    int new_sel = lv->sel ^ 1;
    if (video_data->data == (uint8_t *)lv->buf[0]) new_sel = 0;
    else if (video_data->data == (uint8_t *)lv->buf[1]) new_sel = 1;
    else {
        if ((size_t)video_data->size < needed) return ESP_MEDIA_ERR_INVALID_ARG;
        memcpy(lv->buf[new_sel], video_data->data, needed);
    }
    if ((size_t)video_data->size > lv->buf_alloc[new_sel]) {
        ESP_LOGE(TAG, "Decoder output exceeds buffer (%u > %u)", (unsigned)video_data->size, (unsigned)lv->buf_alloc[new_sel]);
        return ESP_MEDIA_ERR_INVALID_ARG;
    }
    lv->sel = new_sel;
    lv->frame_ver++;
    return 0;
}

static int lvgl_render_get_latency(video_render_handle_t h, uint32_t *latency)
{
    (void)h;
    if (latency) *latency = 0;
    return 0;
}

static int lvgl_render_get_frame_buffer(video_render_handle_t h, av_render_frame_buffer_t *buffer)
{
    lvgl_render_t *lv = (lvgl_render_t *)h;
    if (!lv || !buffer) return ESP_MEDIA_ERR_INVALID_ARG;
    if (!lv->buf[0] || !lv->buf[1] || lv->buf_size_bytes == 0) return ESP_MEDIA_ERR_WRONG_STATE;

    int next = lv->sel ^ 1;
    if (lv->buf[next] == NULL || lv->buf_alloc[next] == 0) {
        return ESP_MEDIA_ERR_WRONG_STATE;
    }
    buffer->data = (uint8_t *)lv->buf[next];
    buffer->size = (int)lv->buf_alloc[next];
    return 0;
}

static int lvgl_render_get_frame_info(video_render_handle_t h, av_render_video_frame_info_t *info)
{
    lvgl_render_t *lv = (lvgl_render_t *)h;
    if (!lv || !info) return ESP_MEDIA_ERR_INVALID_ARG;
    memcpy(info, &lv->info, sizeof(*info));
    return 0;
}

static int lvgl_render_clear(video_render_handle_t h)
{
    lvgl_render_t *lv = (lvgl_render_t *)h;
    if (!lv) return ESP_MEDIA_ERR_INVALID_ARG;
    if (lv->buf[0]) {
        memset(lv->buf[0], 0, lv->buf_alloc[0]);
    }
    if (lv->buf[1]) {
        memset(lv->buf[1], 0, lv->buf_alloc[1]);
    }
    lv->frame_ver++;
    return 0;
}

static int lvgl_render_close(video_render_handle_t h)
{
    lvgl_render_t *lv = (lvgl_render_t *)h;
    if (!lv) return ESP_MEDIA_ERR_INVALID_ARG;
    if (lv->img) {
        lv_obj_del(lv->img);
        lv->img = NULL;
    }
    if (lv->timer) {
        lv_timer_del(lv->timer);
        lv->timer = NULL;
    }
    if (lv->buf[0]) esp_video_codec_free(lv->buf[0]);
    if (lv->buf[1]) esp_video_codec_free(lv->buf[1]);
    lv->buf_size_bytes = 0;
    s_target_parent = NULL;
    s_lv = NULL;
    memset(lv, 0, sizeof(*lv));
    media_lib_free(lv);
    return 0;
}

video_render_handle_t av_render_alloc_lvgl_render(void)
{
    video_render_cfg_t cfg = {
        .ops = {
            .open = lvgl_render_open,
            .format_support = lvgl_render_format_supported,
            .get_frame_buffer = lvgl_render_get_frame_buffer,
            .set_frame_info = lvgl_render_set_frame_info,
            .write = lvgl_render_write,
            .get_latency = lvgl_render_get_latency,
            .get_frame_info = lvgl_render_get_frame_info,
            .clear = lvgl_render_clear,
            .close = lvgl_render_close,
        },
        .cfg = NULL,
        .cfg_size = 0,
    };
    return video_render_alloc_handle(&cfg);
}

void av_render_lvgl_set_parent(lv_obj_t *parent)
{
    s_target_parent = parent;
    if (parent == NULL && s_lv) {
        s_lv->consumed_ver = s_lv->frame_ver;
    }
}
