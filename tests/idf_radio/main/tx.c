/*
 * Transmitter: an open access point that moves through a cycle of
 * channels. Its beacons are the test signal. Uses only the public
 * Wi-Fi API, so the same source runs on the stock library and on
 * CedarMAC, with or without cedarphy.
 */
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "radio_test.h"

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));

    wifi_config_t cfg = {0};
    memcpy(cfg.ap.ssid, RT_SSID, strlen(RT_SSID));
    cfg.ap.ssid_len = strlen(RT_SSID);
    cfg.ap.channel = rt_channels[0];
    cfg.ap.authmode = WIFI_AUTH_OPEN;
    cfg.ap.max_connection = 1;
    cfg.ap.beacon_interval = 100;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_AP, mac);
#ifdef WITH_CEDARPHY
    printf("tx: PHY cedarphy hybrid, ");
#else
    printf("tx: PHY original, ");
#endif
    printf("bssid " MACSTR "\n", MAC2STR(mac));

    for (unsigned i = 0;; i = (i + 1) % RT_NCHAN) {
        cfg.ap.channel = rt_channels[i];
        err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
        if (err != ESP_OK) {
            /* CedarMAC does not move a running access point: restart it. */
            esp_wifi_stop();
            err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
            if (err == ESP_OK)
                err = esp_wifi_start();
        }
        uint8_t now = 0;
        wifi_second_chan_t second;
        esp_wifi_get_channel(&now, &second);
        printf("tx: channel %u requested, %u reported, err %d\n", rt_channels[i], now, err);
        vTaskDelay(pdMS_TO_TICKS(RT_TX_DWELL_MS));
    }
}
