/*
 * Network: Wi-Fi station via the ESP32-C6 co-processor (esp_hosted + esp_wifi_remote).
 *
 * Keeps a list of known networks in NVS (the Wi-Fi driver itself only remembers one).
 * A network task does all scanning and connecting: at start and after a connection loss it
 * scans and joins the strongest known network. All functions are safe to call from any task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NET_SSID_MAX        32
#define NET_PASSWORD_MAX    64
#define NET_MAX_KNOWN       8

typedef enum {
    NET_STATE_DISCONNECTED,
    NET_STATE_CONNECTING,
    NET_STATE_CONNECTED,
} net_state_t;

typedef struct {
    net_state_t state;
    char ssid[NET_SSID_MAX + 1];    /* network connected to / being joined */
    int8_t rssi;                    /* dBm, when connected */
    char ip[16];
    bool auth_failed;               /* last attempt failed: wrong password */
} net_status_t;

typedef struct {
    char ssid[NET_SSID_MAX + 1];
    int8_t rssi;
    bool secure;                    /* needs a password */
    bool known;                     /* saved in the list of known networks */
} net_ap_t;

/**
 * @brief Init NVS, netif and Wi-Fi, start the network task and join the best known network.
 */
esp_err_t net_init(void);

void net_get_status(net_status_t *status);

/**
 * @brief Start a scan in the background. Results: net_get_scan_results() once
 *        net_scan_generation() has changed.
 */
esp_err_t net_request_scan(void);

uint32_t net_scan_generation(void);

/**
 * @brief Copy the last scan results (strongest first, one entry per SSID).
 * @return number of entries copied
 */
size_t net_get_scan_results(net_ap_t *aps, size_t max);

/**
 * @brief Join a network. A new password is saved once the connection succeeds.
 *        Pass NULL as password to use the saved one (or for open networks).
 */
esp_err_t net_connect(const char *ssid, const char *password);

/**
 * @brief Remove a network from the known list (disconnects if it is the current one).
 */
esp_err_t net_forget(const char *ssid);

bool net_is_known(const char *ssid);

/**
 * @brief Firmware version of the Wi-Fi co-processor ("2.3.0"), empty if unknown.
 */
const char *net_coprocessor_version(void);

/**
 * @brief Update the C6 co-processor firmware (OTA over the hosted link) from an app image file,
 *        e.g. network_adapter.bin of tools/c6_firmware. Stops Wi-Fi. The file is renamed to
 *        *.done or *.failed afterwards so it runs only once. Restart afterwards to boot it.
 *
 * @return ESP_ERR_NOT_FOUND when there is no such file
 */
esp_err_t net_coprocessor_update(const char *path);

/**
 * @brief Add a network to the known list without connecting (e.g. provisioning defaults).
 */
esp_err_t net_add_known(const char *ssid, const char *password);

#ifdef __cplusplus
}
#endif
