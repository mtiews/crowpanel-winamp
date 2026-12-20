/*
 * Network: Wi-Fi station via the ESP32-C6 co-processor (esp_hosted + esp_wifi_remote).
 * The regular esp_wifi API is routed to the C6 over SDIO.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Init NVS, netif, event loop and Wi-Fi in station mode (brings up the C6 link).
 */
esp_err_t net_init(void);

/**
 * @brief Blocking scan; logs the access points found.
 */
esp_err_t net_scan_log(void);

/**
 * @brief Connect to an access point (WPA2 or better) and keep reconnecting when the link drops.
 *        Returns immediately; use net_wait_connected() to wait for an IP address.
 */
esp_err_t net_connect(const char *ssid, const char *password);

/**
 * @brief Wait until the station has an IP address.
 * @return ESP_OK when connected, ESP_ERR_TIMEOUT otherwise
 */
esp_err_t net_wait_connected(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
