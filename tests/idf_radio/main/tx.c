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

int read_hw_noisefloor(void);   /* PHY library: noise floor in force, 0.25 dBm */

#ifdef WITH_CEDARPHY
#include "cedar_hybrid.h"
#include "cedar_shim.h"

/* The original's TX power tracking state (spec/state.md, spec/tx_tracking.md),
 * read where the original keeps it, so that the same line can be printed
 * whether the original or cedarphy is doing the tracking. */
static void print_tracking(void)
{
    const struct cedar_orig_map *m = cedar_shim_orig_map();
    const uint8_t *cal = m->cal_block;
    printf("tx: track acc %d corr %d corr2 %d passes %u meas %d err %d armed %u | "
           "pa %02x%02x bb %02x%02x cal-pa %02x%02x cal-bb %02x%02x maxp %d eff %d dis %u\n",
           (int16_t)(cal[180] | cal[181] << 8), (int8_t)cal[184], (int8_t)cal[185],
           *m->track_passes, (int16_t)(m->track_meas_power[0] | m->track_meas_power[1] << 8),
           (int16_t)(m->track_err[0] | m->track_err[1] << 8), *m->pwdet_armed,
           m->cur_gain[1], m->cur_gain[0], m->cur_gain[3], m->cur_gain[2],
           cal[189], cal[188], cal[191], cal[190],
           (int8_t)*m->max_power, (int8_t)*m->effective_max_power, *m->tracking_disabled);
}
#else
static void print_tracking(void) {}
#endif

#if defined(WITH_CEDARPHY) && __has_include("cedar_wrap_stats.h")
#include "cedar_wrap_stats.h"
/* How often the init, wake and close entry points and each calibration
 * hook have been entered: shows whether a boot calibrated or not. */
static void print_stats(void)
{
    const struct cedar_wrap_stats *s = cedar_wrap_stats();
    printf("tx: stats init %u (mode %u, result %d) wake %u close %u nested %u, hooks",
           (unsigned)s->init_calls, s->last_init_mode, s->last_init_result,
           (unsigned)s->wake_calls, (unsigned)s->close_calls, (unsigned)s->nested_calls);
    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++)
        if (s->hook_calls[i])
            printf(" %s=%u", cedar_wrap_hook_name(i), (unsigned)s->hook_calls[i]);
    printf("\n");
}
#else
static void print_stats(void) {}
#endif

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
#if defined(CEDARPHY_PASSTHROUGH)
    printf("tx: PHY original (cedarphy linked, nothing taken over), ");
#elif defined(WITH_CEDARPHY)
    printf("tx: PHY cedarphy hybrid, ");
#elif defined(CEDARPHY_STANDALONE)
    printf("tx: PHY cedarphy alone (no original PHY library linked), ");
#else
    printf("tx: PHY original, ");
#endif
    printf("bssid " MACSTR "\n", MAC2STR(mac));

#ifdef RT_FIXED
    /* A plain access point on the first test channel, for tests that
     * need something to associate with. */
    for (;;) {
        wifi_sta_list_t sta;
        esp_wifi_ap_get_sta_list(&sta);
        printf("tx: fixed channel %u, %d stations\n", rt_channels[0], sta.num);
        vTaskDelay(pdMS_TO_TICKS(RT_TX_DWELL_MS));
    }
#endif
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
        printf("tx: channel %u noise floor %d\n", now, read_hw_noisefloor());
        print_tracking();
        print_stats();
#ifdef RT_RESTART
        /* Stop and start Wi-Fi on every dwell, so that the PHY close
         * and wake paths run between channels. */
        esp_wifi_stop();
        esp_wifi_start();
#endif
    }
}
