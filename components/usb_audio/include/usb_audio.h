/*
 * USB audio output: plays to a USB speaker or sound card (USB Audio Class 1.0) on the
 * ESP32-P4's USB port. The board does not supply VBUS on that port: use an OTG adapter with
 * power input. A hub only works for High-Speed devices: the host does no split transactions,
 * so Full-Speed speakers behind a High-Speed hub fail.
 *
 * Format accepted: 16-bit signed PCM, stereo interleaved. Conversion to the device's
 * sample rate, sample size and channel count happens here.
 * All functions are safe to call from any task.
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
 * @brief Install the USB host and the UAC class driver; devices are picked up when plugged in.
 */
esp_err_t usb_audio_init(void);

/**
 * @brief A USB speaker is connected and usable.
 */
bool usb_audio_connected(void);

/**
 * @brief Product name of the connected speaker (empty if none).
 */
void usb_audio_get_name(char *out, size_t size);

/**
 * @brief Start streaming; input has the given sample rate. Restarts if the rate changes.
 */
esp_err_t usb_audio_start(uint32_t sample_rate_hz);

/**
 * @brief Queue stereo frames; blocks until queued or timeout.
 * @return ESP_ERR_INVALID_STATE if no speaker is streaming (e.g. it was unplugged)
 */
esp_err_t usb_audio_write(const int16_t *frames, size_t frame_count, uint32_t timeout_ms);

/**
 * @brief Stop streaming (the device stays open).
 */
void usb_audio_stop(void);

/* Media keys on the speaker (sent as HID consumer control, e.g. by the Teufel MYND) */
typedef enum {
    USB_AUDIO_KEY_VOLUME_UP,
    USB_AUDIO_KEY_VOLUME_DOWN,
    USB_AUDIO_KEY_MUTE,
    USB_AUDIO_KEY_PLAY_PAUSE,
    USB_AUDIO_KEY_NEXT,
    USB_AUDIO_KEY_PREV,
    USB_AUDIO_KEY_STOP,
} usb_audio_key_t;

/** Called from a USB task on key press and release - keep it short. */
typedef void (*usb_audio_key_cb_t)(usb_audio_key_t key, bool pressed, void *ctx);

void usb_audio_set_key_callback(usb_audio_key_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
