#include "net.h"

#include "esp_check.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "net";

#define SCAN_MAX_APS 20

static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "NVS erase failed");
        err = nvs_flash_init();
    }
    return err;
}

static void log_coprocessor_version(void)
{
    esp_hosted_coprocessor_fwver_t ver = { 0 };
    if (esp_hosted_get_coprocessor_fwversion(&ver) == 0) {
        ESP_LOGI(TAG, "C6 co-processor firmware: %lu.%lu.%lu", (unsigned long)ver.major1,
                 (unsigned long)ver.minor1, (unsigned long)ver.patch1);
    } else {
        ESP_LOGW(TAG, "C6 co-processor firmware version unknown");
    }
}

esp_err_t net_init(void)
{
    ESP_RETURN_ON_ERROR(nvs_init(), TAG, "NVS init failed");
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init failed");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop create failed");
    esp_netif_create_default_wifi_sta();

    const wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "Wi-Fi init failed");
    log_coprocessor_version();
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set storage failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Wi-Fi start failed");
    ESP_LOGI(TAG, "Wi-Fi started (station)");
    return ESP_OK;
}

esp_err_t net_scan_log(void)
{
    ESP_RETURN_ON_ERROR(esp_wifi_scan_start(NULL, true), TAG, "scan failed");

    uint16_t total = 0;
    esp_wifi_scan_get_ap_num(&total);
    wifi_ap_record_t aps[SCAN_MAX_APS];
    uint16_t n = SCAN_MAX_APS;
    ESP_RETURN_ON_ERROR(esp_wifi_scan_get_ap_records(&n, aps), TAG, "get records failed");

    ESP_LOGI(TAG, "scan: %u access point(s)", total);
    for (uint16_t i = 0; i < n; i++) {
        ESP_LOGI(TAG, "  %-32s ch %2u  %4d dBm", (const char *)aps[i].ssid, aps[i].primary, aps[i].rssi);
    }
    return ESP_OK;
}
