/*
 * Sleep paths: a station that associates with the test access point
 * (role tx built with -DRT_FIXED=ON on the other board), stays in
 * maximum modem sleep for a while, and then goes through deep sleep
 * twice.  Modem sleep closes and wakes the PHY around every beacon it
 * listens to; after deep sleep ESP-IDF initialises the PHY from stored
 * calibration data without being asked to.
 */
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_event.h"
#include "esp_pm.h"
#include "esp_netif.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "radio_test.h"

#if defined(WITH_CEDARPHY) && __has_include("cedar_wrap_stats.h")
#include "cedar_wrap_stats.h"
static void stats(const char *tag)
{
    const struct cedar_wrap_stats *s = cedar_wrap_stats();
    printf("sleeper: stats %s: init %u (mode %u, result %d) wake %u close %u nested %u, hooks",
           tag, (unsigned)s->init_calls, s->last_init_mode, s->last_init_result,
           (unsigned)s->wake_calls, (unsigned)s->close_calls, (unsigned)s->nested_calls);
    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++)
        if (s->hook_calls[i])
            printf(" %s=%u", cedar_wrap_hook_name(i), (unsigned)s->hook_calls[i]);
    printf("\n");
}
#else
static void stats(const char *tag) { printf("sleeper: stats %s: not available\n", tag); }
#endif

static RTC_DATA_ATTR int boots;
static volatile int connects, disconnects, got_ip;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        connects++;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        disconnects++;
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        got_ip++;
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
    esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, RT_SSID, strlen(RT_SSID));
    cfg.sta.listen_interval = 3;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
#ifdef CONFIG_PM_ENABLE
    /* Automatic light sleep: the chip sleeps between the beacons the
     * station listens to, not just the radio. */
    esp_pm_config_t pm = {.max_freq_mhz = 160, .min_freq_mhz = 40, .light_sleep_enable = true};
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
    printf("sleeper: automatic light sleep on\n");
#endif
    int64_t t0 = esp_timer_get_time();
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MAX_MODEM));

#if defined(CEDARPHY_PASSTHROUGH) || !defined(WITH_CEDARPHY)
    printf("sleeper: PHY original, ");
#else
    printf("sleeper: PHY cedarphy hybrid, ");
#endif
    printf("boot %d, wake cause %d, start took %lld us\n", boots,
           (int)esp_sleep_get_wakeup_cause(), (long long)(esp_timer_get_time() - t0));
    stats("start");

    for (int s = 1; s <= 20; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (s % 5 == 0) {
            wifi_ap_record_t ap;
            int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
            printf("sleeper: %2d s: connects %d disconnects %d ip %d rssi %d\n",
                   s, connects, disconnects, got_ip, rssi);
            stats("modem sleep");
        }
    }
    if (boots++ < 2) {
        printf("sleeper: deep sleep\n");
        esp_wifi_stop();
        esp_sleep_enable_timer_wakeup(2000000);
        esp_deep_sleep_start();
    }
    printf("sleeper: end\n");
    for (;;)
        vTaskDelay(pdMS_TO_TICKS(1000));
}
