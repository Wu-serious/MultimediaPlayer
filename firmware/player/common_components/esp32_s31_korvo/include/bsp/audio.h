/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ESP32-S31-Korvo BSP audio interface
 */

#pragma once

#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_codec_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @defgroup audio Audio
 *  @brief ES8389 codec BSP API
 *  @{
 */

/* W04：与 GMF rate_cvt 目标 CONFIG_GMF_AUDIO_EFFECT_RATE_CVT_DEST_RATE=44100 对齐。
   若 BSP 初始化用 48000Hz 会先把 APLL 锁在 24576000Hz，esp_codec_dev_open 重配到
   44100Hz 时 APLL 已被占用无法改频（22579200Hz），导致 MCLK jitter 35% → 播放噪声。 */
#define BSP_AUDIO_DEFAULT_SAMPLE_RATE     (44100)
#define BSP_AUDIO_DEFAULT_BITS_PER_SAMPLE (16)
#define BSP_AUDIO_DEFAULT_CHANNELS        (2)

/**
 * @brief Initialize I2S channels used by the ES8389 codec.
 *
 * @param[in] i2s_config I2S standard mode configuration. NULL selects BSP default stereo 48 kHz.
 *
 * @return ESP_OK on success, otherwise an ESP-IDF error code.
 */
esp_err_t bsp_audio_init(const i2s_std_config_t *i2s_config);

/**
 * @brief Create speaker codec device.
 *
 * The returned handle should be used with esp_codec_dev_open(), esp_codec_dev_write(),
 * esp_codec_dev_set_out_vol(), and esp_codec_dev_close().
 */
esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void);

/**
 * @brief Create microphone codec device.
 *
 * The returned handle should be used with esp_codec_dev_open(), esp_codec_dev_read(),
 * esp_codec_dev_set_in_gain(), and esp_codec_dev_close().
 */
esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void);

/** @} */

#ifdef __cplusplus
}
#endif
