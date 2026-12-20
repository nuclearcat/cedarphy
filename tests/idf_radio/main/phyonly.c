/*
 * The PHY with no MAC at all: no Wi-Fi library call is made, only
 * esp_phy_enable() and esp_phy_disable().  Initialisation and wake
 * wait for two MAC-side bits to clear before they retune
 * (spec/init_entry.md, MAC protection), without a time-out; this shows
 * whether that wait ends when nothing has ever started the MAC.
 */
#include <stdio.h>

#include "esp_phy_init.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "cedar_hal.h"
#if __has_include("cedar_wrap_stats.h")
#include "cedar_wrap_stats.h"
#endif

static void stats(const char *tag)
{
#if __has_include("cedar_wrap_stats.h")
    const struct cedar_wrap_stats *s = cedar_wrap_stats();
    printf("phyonly: stats %s: init %u (mode %u, result %d) wake %u close %u nested %u\n",
           tag, (unsigned)s->init_calls, s->last_init_mode, s->last_init_result,
           (unsigned)s->wake_calls, (unsigned)s->close_calls, (unsigned)s->nested_calls);
#endif
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
#if defined(CEDARPHY_PASSTHROUGH)
    printf("phyonly: PHY original\n");
#else
    printf("phyonly: PHY cedarphy hybrid\n");
#endif
    int64_t t0 = esp_timer_get_time();
    esp_phy_enable(PHY_MODEM_WIFI);
    printf("phyonly: first enable took %lld us, protection register %08x\n",
           (long long)(esp_timer_get_time() - t0), (unsigned)cedar_hal_reg_read(0x60033cb8));
    stats("enabled");
    for (int i = 0; i < 5; i++) {
        t0 = esp_timer_get_time();
        esp_phy_disable(PHY_MODEM_WIFI);
        int64_t t1 = esp_timer_get_time();
        esp_phy_enable(PHY_MODEM_WIFI);
        printf("phyonly: cycle %d disable %lld us enable %lld us, protection register %08x\n", i,
               (long long)(t1 - t0), (long long)(esp_timer_get_time() - t1),
               (unsigned)cedar_hal_reg_read(0x60033cb8));
    }
    stats("cycled");
    printf("phyonly: end\n");
    for (;;)
        vTaskDelay(pdMS_TO_TICKS(1000));
}
