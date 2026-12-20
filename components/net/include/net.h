/*
 * Network: Wi-Fi station via the ESP32-C6 co-processor (esp_hosted + esp_wifi_remote).
 * The regular esp_wifi API is routed to the C6 over SDIO.
 */
#pragma once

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

#ifdef __cplusplus
}
#endif
