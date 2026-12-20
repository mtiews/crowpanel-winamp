/*
 * Audio output of the CrowPanel Advanced 5": I2S into the on-board amplifier / speaker output.
 * Format: 16-bit signed PCM, stereo interleaved (L, R, L, R, ...).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Create and start the I2S output. Call after board_init(). The amp stays off.
 */
esp_err_t board_audio_init(uint32_t sample_rate_hz);

/**
 * @brief Change the output sample rate (e.g. to match a decoded file).
 */
esp_err_t board_audio_set_sample_rate(uint32_t sample_rate_hz);

/**
 * @brief Switch the speaker amplifier on or off.
 */
esp_err_t board_audio_set_amp(bool on);

/**
 * @brief Write stereo frames; blocks until queued or timeout.
 *
 * @param frames         interleaved L/R samples
 * @param frame_count    number of frames (one frame = L + R sample)
 * @param frames_written optional, frames actually queued
 */
esp_err_t board_audio_write(const int16_t *frames, size_t frame_count, size_t *frames_written,
                            uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
