/*
 * On-chip check of the initialisation path: bring the radio up, then
 * print everything initialisation leaves behind (PHY registers,
 * internal I2C blocks, frequency memory, the original's saved state),
 * stop and start Wi-Fi a few times so that the close and wake paths
 * run, and print it all again.
 *
 * The same firmware is built twice, with cedarphy taking over
 * (-DWITH_CEDARPHY=ON) and with it only linked
 * (-DCEDARPHY_PASSTHROUGH=ON), and the two outputs are compared on the
 * host.  Two boots of the same build show which registers are live
 * status and differ anyway.
 */
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "cedar_hal.h"
#include "cedar_hybrid.h"
#include "cedar_phy.h"
#include "cedar_reg.h"
#include "cedar_shim.h"
#if __has_include("cedar_wrap_stats.h")
#include "cedar_wrap_stats.h"
#define HAVE_STATS 1
#endif

/* Register ranges the specifications place PHY state in. */
static const struct { uint32_t first, last; } ranges[] = {
    {0x3ff45000, 0x3ff450fc},   /* front end, TX side and gain memory port */
    {0x3ff46000, 0x3ff460fc},   /* front end */
    {0x3ff4e000, 0x3ff4e1fc},   /* I2C masters, sequencer, detector */
    {0x3ff5c000, 0x3ff5c0fc},   /* AGC */
    {0x3ff5c400, 0x3ff5c4fc},   /* TX baseband */
    {0x3ff5c800, 0x3ff5c8fc},   /* 802.11b receiver */
    {0x3ff5cc00, 0x3ff5cdfc},   /* OFDM receiver */
    {0x3ff5d000, 0x3ff5d0fc},   /* watchdog and noise */
};
static const struct { uint8_t block, host; } blocks[] = {
    {0x62, 1}, {0x66, 4}, {0x67, 1}, {0x6a, 2},
};

static uint32_t mem[256];

static void hold_radio_on(void)
{
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    ESP_ERROR_CHECK(esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE));
    vTaskDelay(pdMS_TO_TICKS(300));
}

static void dump(const char *tag)
{
    printf("dump %s: begin\n", tag);
    for (unsigned r = 0; r < sizeof ranges / sizeof ranges[0]; r++)
        for (uint32_t a = ranges[r].first; a <= ranges[r].last; a += 4)
            printf("dump %s: R %08x %08x\n", tag, (unsigned)a, (unsigned)cedar_hal_reg_read(a));
    printf("dump %s: R 3ff00024 %08x\n", tag, (unsigned)cedar_hal_reg_read(0x3ff00024));
    for (unsigned b = 0; b < sizeof blocks / sizeof blocks[0]; b++) {
        printf("dump %s: I %02x", tag, blocks[b].block);
        for (unsigned i = 0; i < 16; i++)
            printf(" %02x", cedar_hal_i2c_read(blocks[b].block, blocks[b].host, i));
        printf("\n");
    }
    uint32_t level = cedar_hal_enter_critical();
    uint32_t ctrl = cedar_hal_reg_read(CEDAR_REG_SEQ_CTRL);
    for (unsigned a = 0; a < 256; a++)
        mem[a] = cedar_freq_mem_read(a);
    cedar_hal_reg_write(CEDAR_REG_SEQ_CTRL, ctrl);
    cedar_hal_exit_critical(level);
    for (unsigned a = 0; a < 255; a += 3)
        printf("dump %s: M %3u %08x %08x %08x\n", tag, a / 3,
               (unsigned)mem[a], (unsigned)mem[a + 1], (unsigned)mem[a + 2]);

    const struct cedar_orig_map *m = cedar_shim_orig_map();
    for (unsigned i = 0; i < 196; i += 14) {
        printf("dump %s: S %3u", tag, i);
        for (unsigned j = i; j < i + 14 && j < 196; j++)
            printf(" %02x", m->cal_block[j]);
        printf("\n");
    }
    for (unsigned i = 0; i < 94; i += 16) {
        printf("dump %s: B %3u", tag, i);
        for (unsigned j = i; j < i + 16 && j < 94; j++)
            printf(" %02x", m->board_block[j]);
        printf("\n");
    }
    printf("dump %s: V init %u keepoff %u reentry %u srcmap", tag,
           *m->initialised, *m->keep_hw_switch_off, *m->reentry);
    for (unsigned i = 0; i < 11; i++)
        printf(" %02x", m->chan_src_map[i]);
    printf("\n");
    printf("dump %s: end\n", tag);
}

static void stats(const char *tag)
{
#ifdef HAVE_STATS
    const struct cedar_wrap_stats *s = cedar_wrap_stats();
    printf("stats %s: init %u (mode %u, result %d) wake %u close %u nested %u, hooks",
           tag, (unsigned)s->init_calls, s->last_init_mode, s->last_init_result,
           (unsigned)s->wake_calls, (unsigned)s->close_calls, (unsigned)s->nested_calls);
    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++)
        if (s->hook_calls[i])
            printf(" %s=%u", cedar_wrap_hook_name(i), (unsigned)s->hook_calls[i]);
    printf("\n");
#else
    printf("stats %s: not available\n", tag);
#endif
}

#ifdef DELAY_TRACE
/*
 * Timing trace: every ets_delay_us() call made from outside the ROM
 * during the first start is recorded with the cycle counter, and the
 * list is printed afterwards. The same list from a build with the
 * original PHY shows where the two differ in time.
 */
#include <stdlib.h>
#include "esp_cpu.h"
void __real_ets_delay_us(uint32_t us);
#define DTR_MAX 9000
static struct { uint32_t cc, us, ra; } *dtr;
static volatile unsigned dtr_n;
static volatile int dtr_on;
void __wrap_ets_delay_us(uint32_t us)
{
    if (dtr_on && dtr_n < DTR_MAX) {
        dtr[dtr_n].cc = esp_cpu_get_cycle_count();
        dtr[dtr_n].us = us;
        dtr[dtr_n].ra = (uint32_t)__builtin_return_address(0);
        dtr_n++;
    }
    __real_ets_delay_us(us);
}
static void dtrace_print(void)
{
    printf("dtrace: %u calls\n", dtr_n);
    /* Runs of calls from one place with one argument take one line. */
    for (unsigned i = 0; i < dtr_n;) {
        unsigned j = i + 1;
        while (j < dtr_n && dtr[j].ra == dtr[i].ra && dtr[j].us == dtr[i].us)
            j++;
        printf("dtrace: %u t %lu us %lu ra %08lx x%u to %lu\n", i,
               (unsigned long)((dtr[i].cc - dtr[0].cc) / 160),
               (unsigned long)dtr[i].us, (unsigned long)dtr[i].ra, j - i,
               (unsigned long)((dtr[j - 1].cc - dtr[0].cc) / 160));
        i = j;
    }
}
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
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

#ifdef DELAY_TRACE
#ifndef DELAY_TRACE_FWD
    dtr = malloc(DTR_MAX * sizeof *dtr);
    dtr_on = dtr != NULL;
#endif
#endif
    int64_t t0 = esp_timer_get_time();
    ESP_ERROR_CHECK(esp_wifi_start());
    int64_t t1 = esp_timer_get_time();
#ifdef DELAY_TRACE
    dtr_on = 0;
    dtrace_print();
#endif
#if defined(CEDARPHY_PASSTHROUGH)
    printf("initdump: PHY original, ");
#else
    printf("initdump: PHY cedarphy hybrid, ");
#endif
    printf("first start took %lld us\n", (long long)(t1 - t0));
    hold_radio_on();
    stats("boot");
    dump("boot");

    for (int i = 0; i < 5; i++) {
        t0 = esp_timer_get_time();
        ESP_ERROR_CHECK(esp_wifi_stop());
        t1 = esp_timer_get_time();
        ESP_ERROR_CHECK(esp_wifi_start());
        int64_t t2 = esp_timer_get_time();
        printf("initdump: cycle %d stop %lld us start %lld us\n", i,
               (long long)(t1 - t0), (long long)(t2 - t1));
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    hold_radio_on();
    stats("cycled");
    dump("cycled");
    printf("initdump: end\n");
    for (;;)
        vTaskDelay(pdMS_TO_TICKS(1000));
}
