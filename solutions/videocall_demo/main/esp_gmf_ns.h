/*
 * NS Pro (Noise Suppression) GMF Element Wrapper
 */

#pragma once

#include "esp_gmf_element.h"
#include "esp_gmf_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief NS Pro configuration
 */
typedef struct {
    uint32_t sample_rate;      /*!< Sample rate (must be 16000 for NS Pro) */
    uint8_t  bits_per_sample;  /*!< Bits per sample (must be 16) */
    uint8_t  channel;          /*!< Channel (must be 1) */
    int      mode;             /*!< NS mode: 0=Mild, 1=Medium, 2=Aggressive */
} esp_ae_ns_cfg_t;

/**
 * @brief Default NS Pro configuration (Aggressive mode, 16kHz)
 */
#define DEFAULT_ESP_GMF_NS_CONFIG() {       \
    .sample_rate     = 16000,               \
    .bits_per_sample = 16,                  \
    .channel         = 1,                   \
    .mode            = 2,                   \
}

/**
 * @brief Initialize NS Pro element
 *
 * @param[in]   config  NS configuration
 * @param[out]  handle  NS element handle
 *
 * @return
 *       - ESP_GMF_ERR_OK           Success
 *       - ESP_GMF_ERR_INVALID_ARG  Invalid configuration
 *       - ESP_GMF_ERR_MEMORY_LACK  Failed to allocate memory
 */
esp_gmf_err_t esp_gmf_ns_init(esp_ae_ns_cfg_t *config, esp_gmf_element_handle_t *handle);

#ifdef __cplusplus
}
#endif
