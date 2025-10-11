/*
 * NS Pro (Noise Suppression) GMF Element Wrapper
 */

#include <string.h>
#include "esp_log.h"
#include "esp_gmf_oal_mem.h"
#include "esp_gmf_oal_mutex.h"
#include "esp_gmf_node.h"
#include "esp_gmf_ns.h"
#include "esp_gmf_audio_element.h"
#include "esp_gmf_info.h"
#include "esp_ns.h"

#define TAG "GMF_NS"

/**
 * @brief NS Pro element context
 */
typedef struct {
    esp_gmf_audio_element_t parent;  /*!< Parent GMF audio element */
    ns_handle_t             ns_inst; /*!< NS Pro instance handle */
    uint8_t                 bytes_per_sample; /*!< Bytes per sample */
    bool                    need_reopen : 1; /*!< Need to reopen flag */
} esp_gmf_ns_t;

static esp_gmf_err_t esp_gmf_ns_new(void *cfg, esp_gmf_obj_handle_t *handle)
{
    return esp_gmf_ns_init(cfg, (esp_gmf_element_handle_t *)handle);
}

static esp_gmf_job_err_t esp_gmf_ns_open(esp_gmf_element_handle_t self, void *para)
{
    esp_gmf_ns_t *ns = (esp_gmf_ns_t *)self;
    esp_ae_ns_cfg_t *config = (esp_ae_ns_cfg_t *)OBJ_GET_CFG(self);
    ESP_GMF_NULL_CHECK(TAG, config, { return ESP_GMF_JOB_ERR_FAIL; });

    ESP_LOGI(TAG, "Opening NS Pro: sample_rate=%lu, bits=%d, channel=%d, mode=%d",
             (unsigned long)config->sample_rate, config->bits_per_sample, config->channel, config->mode);

    // Validate configuration
    if (config->sample_rate != 16000) {
        ESP_LOGE(TAG, "NS Pro only supports 16kHz sample rate");
        return ESP_GMF_JOB_ERR_FAIL;
    }
    if (config->bits_per_sample != 16) {
        ESP_LOGE(TAG, "NS Pro only supports 16-bit samples");
        return ESP_GMF_JOB_ERR_FAIL;
    }
    if (config->channel != 1) {
        ESP_LOGE(TAG, "NS Pro only supports mono audio");
        return ESP_GMF_JOB_ERR_FAIL;
    }

    ns->bytes_per_sample = (config->bits_per_sample >> 3) * config->channel;

    // Create NS Pro instance: frame_length=10ms, mode, sample_rate
    ns->ns_inst = ns_pro_create(10, config->mode, config->sample_rate);
    if (!ns->ns_inst) {
        ESP_LOGE(TAG, "Failed to create NS Pro instance");
        return ESP_GMF_JOB_ERR_FAIL;
    }

    // Update sound info
    esp_gmf_info_sound_t snd_info = {0};
    esp_gmf_audio_el_get_snd_info(self, &snd_info);
    snd_info.sample_rates = config->sample_rate;
    snd_info.channels = config->channel;
    snd_info.bits = config->bits_per_sample;
    esp_gmf_audio_el_set_snd_info(self, &snd_info);
    esp_gmf_element_notify_snd_info(self, &snd_info);

    ns->need_reopen = false;
    ESP_LOGI(TAG, "NS Pro opened successfully");
    return ESP_GMF_JOB_ERR_OK;
}

static esp_gmf_job_err_t esp_gmf_ns_close(esp_gmf_element_handle_t self, void *para)
{
    esp_gmf_ns_t *ns = (esp_gmf_ns_t *)self;
    ESP_LOGD(TAG, "Closing NS Pro");
    if (ns->ns_inst) {
        ns_destroy(ns->ns_inst);
        ns->ns_inst = NULL;
    }
    return ESP_GMF_JOB_ERR_OK;
}

static esp_gmf_job_err_t esp_gmf_ns_process(esp_gmf_element_handle_t self, void *para)
{
    esp_gmf_ns_t *ns = (esp_gmf_ns_t *)self;
    esp_gmf_job_err_t out_len = ESP_GMF_JOB_ERR_OK;

    if (ns->need_reopen) {
        esp_gmf_ns_close(self, NULL);
        out_len = esp_gmf_ns_open(self, NULL);
        if (out_len != ESP_GMF_JOB_ERR_OK) {
            ESP_LOGE(TAG, "NS reopen failed");
            return out_len;
        }
    }

    esp_gmf_port_handle_t in_port = ESP_GMF_ELEMENT_GET(self)->in;
    esp_gmf_port_handle_t out_port = ESP_GMF_ELEMENT_GET(self)->out;
    esp_gmf_payload_t *in_load = NULL;
    esp_gmf_payload_t *out_load = NULL;

    int samples_num = ESP_GMF_ELEMENT_GET(ns)->in_attr.data_size / ns->bytes_per_sample;
    int bytes = samples_num * ns->bytes_per_sample;

    esp_gmf_err_io_t load_ret = esp_gmf_port_acquire_in(in_port, &in_load, bytes, ESP_GMF_MAX_DELAY);
    if (load_ret < ESP_GMF_IO_OK || !in_load) {
        ESP_LOGE(TAG, "Failed to acquire input payload: %d", load_ret);
        return ESP_GMF_JOB_ERR_FAIL;
    }

    samples_num = in_load->valid_size / ns->bytes_per_sample;
    bytes = samples_num * ns->bytes_per_sample;

    if ((bytes != in_load->valid_size) || (load_ret < ESP_GMF_IO_OK)) {
        ESP_LOGE(TAG, "Invalid input size %d, ret %d", in_load->valid_size, load_ret);
        out_len = ESP_GMF_JOB_ERR_FAIL;
        goto __ns_release;
    }

    if (in_port->is_shared == 1) {
        out_load = in_load;
    }

    load_ret = esp_gmf_port_acquire_out(out_port, &out_load,
                                       samples_num ? bytes : in_load->buf_length, ESP_GMF_MAX_DELAY);
    ESP_GMF_PORT_ACQUIRE_OUT_CHECK(TAG, load_ret, out_len, { goto __ns_release; });

    if (samples_num) {
        int16_t *in_buf = (int16_t *)in_load->buf;
        int16_t *out_buf = (int16_t *)out_load->buf;
        int frame_samples = 160; // 10ms @ 16kHz = 160 samples
        int processed = 0;

        esp_gmf_oal_mutex_lock(((esp_gmf_audio_element_t *)self)->lock);

        // Process in 10ms frames
        while (processed + frame_samples <= samples_num) {
            ns_process(ns->ns_inst, in_buf + processed, out_buf + processed);
            processed += frame_samples;
        }

        // Process remaining samples (zero-padding if needed)
        if (processed < samples_num) {
            int remaining = samples_num - processed;
            int16_t temp_in[160] = {0};
            int16_t temp_out[160] = {0};

            // Copy remaining samples and zero-pad to 160
            memcpy(temp_in, in_buf + processed, remaining * sizeof(int16_t));

            // Process full frame
            ns_process(ns->ns_inst, temp_in, temp_out);

            // Copy back only the valid samples
            memcpy(out_buf + processed, temp_out, remaining * sizeof(int16_t));
        }

        esp_gmf_oal_mutex_unlock(((esp_gmf_audio_element_t *)self)->lock);
    }

    out_load->valid_size = samples_num * ns->bytes_per_sample;
    out_load->is_done = in_load->is_done;
    out_load->pts = in_load->pts;
    esp_gmf_audio_el_update_file_pos((esp_gmf_element_handle_t)self, out_load->valid_size);

    if (in_load->is_done) {
        out_len = ESP_GMF_JOB_ERR_DONE;
        ESP_LOGD(TAG, "NS done, out len: %d", out_load->valid_size);
    }

__ns_release:
    if (out_load != NULL) {
        load_ret = esp_gmf_port_release_out(out_port, out_load, ESP_GMF_MAX_DELAY);
        if ((load_ret < ESP_GMF_IO_OK) && (load_ret != ESP_GMF_IO_ABORT)) {
            ESP_LOGE(TAG, "OUT port release error: %d", load_ret);
            out_len = ESP_GMF_JOB_ERR_FAIL;
        }
    }
    if (in_load != NULL) {
        load_ret = esp_gmf_port_release_in(in_port, in_load, ESP_GMF_MAX_DELAY);
        if ((load_ret < ESP_GMF_IO_OK) && (load_ret != ESP_GMF_IO_ABORT)) {
            ESP_LOGE(TAG, "IN port release error: %d", load_ret);
            out_len = ESP_GMF_JOB_ERR_FAIL;
        }
    }
    return out_len;
}

static esp_gmf_err_t ns_received_event_handler(esp_gmf_event_pkt_t *evt, void *ctx)
{
    ESP_GMF_NULL_CHECK(TAG, ctx, { return ESP_GMF_ERR_INVALID_ARG; });
    ESP_GMF_NULL_CHECK(TAG, evt, { return ESP_GMF_ERR_INVALID_ARG; });

    if ((evt->type != ESP_GMF_EVT_TYPE_REPORT_INFO)
        || (evt->sub != ESP_GMF_INFO_SOUND)
        || (evt->payload == NULL)) {
        return ESP_GMF_ERR_OK;
    }

    esp_gmf_element_handle_t self = (esp_gmf_element_handle_t)ctx;
    esp_gmf_event_state_t state = ESP_GMF_EVENT_STATE_NONE;
    esp_gmf_element_get_state(self, &state);
    esp_gmf_info_sound_t *info = (esp_gmf_info_sound_t *)evt->payload;
    esp_ae_ns_cfg_t *config = (esp_ae_ns_cfg_t *)OBJ_GET_CFG(self);
    ESP_GMF_NULL_CHECK(TAG, config, return ESP_GMF_ERR_FAIL);

    esp_gmf_ns_t *ns = (esp_gmf_ns_t *)self;
    ns->need_reopen = (config->sample_rate != info->sample_rates)
                      || (info->channels != config->channel)
                      || (config->bits_per_sample != info->bits);

    config->sample_rate = info->sample_rates;
    config->channel = info->channels;
    config->bits_per_sample = info->bits;

    if (state == ESP_GMF_EVENT_STATE_NONE) {
        esp_gmf_element_set_state(self, ESP_GMF_EVENT_STATE_INITIALIZED);
    }
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t esp_gmf_ns_destroy(esp_gmf_element_handle_t self)
{
    ESP_LOGD(TAG, "Destroying NS Pro");
    void *cfg = OBJ_GET_CFG(self);
    if (cfg) {
        esp_gmf_oal_free(cfg);
    }
    esp_gmf_audio_el_deinit(self);
    esp_gmf_oal_free(self);
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_gmf_ns_init(esp_ae_ns_cfg_t *config, esp_gmf_element_handle_t *handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG; });
    *handle = NULL;
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;

    esp_gmf_ns_t *ns = esp_gmf_oal_calloc(1, sizeof(esp_gmf_ns_t));
    ESP_GMF_MEM_VERIFY(TAG, ns, { return ESP_GMF_ERR_MEMORY_LACK; }, "NS", sizeof(esp_gmf_ns_t));

    esp_gmf_obj_t *obj = (esp_gmf_obj_t *)ns;
    obj->new_obj = esp_gmf_ns_new;
    obj->del_obj = esp_gmf_ns_destroy;

    esp_ae_ns_cfg_t *cfg = esp_gmf_oal_calloc(1, sizeof(esp_ae_ns_cfg_t));
    ESP_GMF_MEM_VERIFY(TAG, cfg, ret = ESP_GMF_ERR_MEMORY_LACK; goto NS_INIT_FAIL, "NS config", sizeof(esp_ae_ns_cfg_t));
    esp_gmf_obj_set_config(obj, cfg, sizeof(esp_ae_ns_cfg_t));

    if (config) {
        memcpy(cfg, config, sizeof(esp_ae_ns_cfg_t));
    } else {
        esp_ae_ns_cfg_t dcfg = DEFAULT_ESP_GMF_NS_CONFIG();
        memcpy(cfg, &dcfg, sizeof(esp_ae_ns_cfg_t));
    }

    ret = esp_gmf_obj_set_tag(obj, "aud_ns");
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto NS_INIT_FAIL, "Failed to set obj tag");

    esp_gmf_element_cfg_t el_cfg = {0};
    ESP_GMF_ELEMENT_IN_PORT_ATTR_SET(el_cfg.in_attr, ESP_GMF_EL_PORT_CAP_SINGLE, 0, 0,
                                     ESP_GMF_PORT_TYPE_BLOCK | ESP_GMF_PORT_TYPE_BYTE,
                                     ESP_GMF_ELEMENT_PORT_DATA_SIZE_DEFAULT);
    ESP_GMF_ELEMENT_OUT_PORT_ATTR_SET(el_cfg.out_attr, ESP_GMF_EL_PORT_CAP_SINGLE, 0, 0,
                                      ESP_GMF_PORT_TYPE_BLOCK | ESP_GMF_PORT_TYPE_BYTE,
                                      ESP_GMF_ELEMENT_PORT_DATA_SIZE_DEFAULT);
    el_cfg.dependency = true;

    ret = esp_gmf_audio_el_init(ns, &el_cfg);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto NS_INIT_FAIL, "Failed to initialize NS element");

    ESP_GMF_ELEMENT_GET(ns)->ops.open = esp_gmf_ns_open;
    ESP_GMF_ELEMENT_GET(ns)->ops.process = esp_gmf_ns_process;
    ESP_GMF_ELEMENT_GET(ns)->ops.close = esp_gmf_ns_close;
    ESP_GMF_ELEMENT_GET(ns)->ops.event_receiver = ns_received_event_handler;

    *handle = obj;
    ESP_LOGI(TAG, "NS Pro element initialized: %p", obj);
    return ESP_GMF_ERR_OK;

NS_INIT_FAIL:
    esp_gmf_ns_destroy(obj);
    return ret;
}
