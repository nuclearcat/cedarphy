/*
 * How the RC filter measurement responds to timing: does its result
 * depend on how long the analogue block has been running before the
 * measurement starts, or on the conversion time allowed?
 *
 * The firmware interposes on two functions of cedarphy's hardware
 * layer (linker --wrap, see CMakeLists.txt), adds a chosen delay
 * before the measurement's first write or to its conversion delay,
 * lets the PHY initialise in the default calibration mode, prints the
 * result and restarts with the next setting.  It changes no cedarphy
 * source and transmits nothing beyond what initialisation does.
 *
 * Build with -DROLE=rcsweep -DWITH_CEDARPHY=ON.
 */
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "cedar_hybrid.h"
#include "cedar_shim.h"

void __real_cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                                     uint8_t msb, uint8_t lsb, uint8_t data);
void __real_cedar_hal_delay_us(uint32_t us);
void ets_delay_us(uint32_t us);

/* {delay before the measurement, added to the conversion delay}, us */
static const struct { uint32_t pre, extra; } settings[] = {
    {0, 0}, {20, 0}, {50, 0}, {100, 0}, {200, 0}, {500, 0}, {2000, 0}, {10000, 0},
    {0, 10}, {0, 50}, {0, 200}, {0, 1000},
};
#define NSET (sizeof settings / sizeof settings[0])
#define REPEATS 4

static RTC_NOINIT_ATTR uint32_t magic, step;

static uint32_t pre_us, extra_us;
/* t_first_bias: the first write to block 0x6a through this function,
 * which turned out to be the measurement's own first write, so the
 * "bias to measurement" figure printed is just the added delay. */
static int64_t t_first_bias = -1, t_measure = -1, t_read = -1;
static unsigned measure_writes;
static bool in_measure;

/* The measurement is the only user of register 6 of block 0x6a
 * (spec/cal_synth_rc.md 4.1 step 1). */
void __wrap_cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                                     uint8_t msb, uint8_t lsb, uint8_t data)
{
    if (block == 0x6a && t_first_bias < 0)
        t_first_bias = esp_timer_get_time();
    if (block == 0x6a && reg == 6) {
        measure_writes++;
        if (pre_us)
            ets_delay_us(pre_us);
        t_measure = esp_timer_get_time();
        in_measure = true;
    }
    __real_cedar_hal_i2c_write_mask(block, host, reg, msb, lsb, data);
}

void __wrap_cedar_hal_delay_us(uint32_t us)
{
    if (in_measure && us == 100) {
        us += extra_us;
        in_measure = false;
        __real_cedar_hal_delay_us(us);
        t_read = esp_timer_get_time();
        return;
    }
    __real_cedar_hal_delay_us(us);
}

void app_main(void)
{
    if (magic != 0x52435357) {
        magic = 0x52435357;
        step = 0;
    }
    unsigned s = step / REPEATS;
    if (s >= NSET) {
        printf("rcsweep: end\n");
        magic = 0;
        for (;;)
            vTaskDelay(pdMS_TO_TICKS(1000));
    }
    pre_us = settings[s].pre;
    extra_us = settings[s].extra;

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
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    const uint8_t *cal = cedar_shim_orig_map()->cal_block;
    printf("rcsweep: step %u pre %u extra %u: r %u F %u %u bt %u | "
           "bias to measurement %lld us, start to read %lld us, writes to reg 6: %u\n",
           (unsigned)step, (unsigned)pre_us, (unsigned)extra_us, cal[80], cal[84], cal[86], cal[88],
           (long long)(t_measure - t_first_bias), (long long)(t_read - t_measure), measure_writes);
    step++;
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}
