/*
 * Teufel MYND over BLE (its app protocol): battery, audio sources and the
 * speaker's own volume. Finds the speaker by its manufacturer data, connects and keeps
 * reconnecting. No pairing needed. Runs the NimBLE host on the P4 against the C6 controller.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Audio sources the speaker reports as connected (bit mask) */
#define MYND_SOURCE_BT   0x01
#define MYND_SOURCE_USB  0x02
#define MYND_SOURCE_AUX  0x04

typedef struct {
    bool connected;         /* BLE link up and the values below were read */
    int8_t battery;         /* percent, -1: unknown */
    uint8_t sources;        /* MYND_SOURCE_* */
    uint8_t volume;         /* speaker volume 0..100 */
} mynd_status_t;

/**
 * @brief Start BLE and look for the speaker. Call after the Wi-Fi/BT co-processor link is up.
 *
 * @param volume  speaker volume 0..100 to set on every connect
 */
esp_err_t mynd_ble_init(uint8_t volume);

/**
 * @brief Copy the current state. Safe from any task.
 */
void mynd_ble_get_status(mynd_status_t *out);

/**
 * @brief Change the speaker volume, now if connected and on every later connect. Safe from any task.
 */
void mynd_ble_set_volume(uint8_t volume);

#ifdef __cplusplus
}
#endif
