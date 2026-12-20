/*
 * Receiver: stock Wi-Fi library in monitor mode. For each test channel
 * it listens for a full transmitter cycle and counts the test beacons,
 * split by the channel the beacon itself declares.
 */
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "radio_test.h"

static volatile unsigned on_count, off_count;
static volatile int on_rssi_sum, off_rssi_sum;
static volatile unsigned off_by_channel[15];   /* by the channel the beacon declares */
static volatile unsigned char listen_channel;
static unsigned char bssid[6];
static volatile int have_bssid;

static void sniff(void *buf, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *p = buf;
    const unsigned char *f = p->payload;
    unsigned len = p->rx_ctrl.sig_len;

    if (type != WIFI_PKT_MGMT || len < 38 || f[0] != 0x80)
        return;
    /* tagged parameters start after the 24-byte header and 12 fixed bytes */
    int ssid_ok = 0, declared = -1;
    for (unsigned i = 36; i + 2 <= len - 4 && i + 2 + f[i + 1] <= len - 4; i += 2 + f[i + 1]) {
        if (f[i] == 0)
            ssid_ok = f[i + 1] == strlen(RT_SSID) && memcmp(f + i + 2, RT_SSID, f[i + 1]) == 0;
        else if (f[i] == 3 && f[i + 1] == 1)
            declared = f[i + 2];
    }
    if (!ssid_ok)
        return;
    if (!have_bssid) {
        memcpy(bssid, f + 16, 6);
        have_bssid = 1;
    }
    if (declared == listen_channel) {
        on_count++;
        on_rssi_sum += p->rx_ctrl.rssi;
    } else {
        off_count++;
        off_rssi_sum += p->rx_ctrl.rssi;
        if (declared >= 0 && declared < 15)
            off_by_channel[declared]++;
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_NULL));
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous_filter(&filter));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous_rx_cb(sniff));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    printf("rx: listening for \"%s\"\n", RT_SSID);

    for (unsigned pass = 1;; pass++) {
        unsigned total = 0;
        for (unsigned i = 0; i < RT_NCHAN; i++) {
            listen_channel = rt_channels[i];
            ESP_ERROR_CHECK(esp_wifi_set_channel(listen_channel, WIFI_SECOND_CHAN_NONE));
            on_count = off_count = 0;
            on_rssi_sum = off_rssi_sum = 0;
            memset((void *)off_by_channel, 0, sizeof off_by_channel);
            vTaskDelay(pdMS_TO_TICKS(RT_RX_DWELL_MS));
            unsigned n = on_count;
            printf("rx: pass %u channel %2u: %3u beacons, mean rssi %d, other-channel %u\n", pass,
                   listen_channel, n, n ? on_rssi_sum / (int)n : 0, off_count);
            if (off_count) {
                printf("rx:   other-channel mean rssi %d, declared", off_rssi_sum / (int)off_count);
                for (unsigned c = 0; c < 15; c++)
                    if (off_by_channel[c])
                        printf(" ch%u x%u", c, off_by_channel[c]);
                printf("\n");
            }
            total += n;
        }
        printf("rx: pass %u done, %u beacons", pass, total);
        if (have_bssid)
            printf(", bssid %02x:%02x:%02x:%02x:%02x:%02x", bssid[0], bssid[1], bssid[2], bssid[3],
                   bssid[4], bssid[5]);
        printf("\n");
    }
}
