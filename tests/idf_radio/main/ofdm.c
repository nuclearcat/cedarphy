/*
 * Isolated, two-board OFDM test for the original ESP32. The other board
 * is an independent I/Q receiver. See spec/narrowband.md experiments B
 * and F. No network, no automatic tests on boot, no saved register edits.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "cedar_phy.h"
#include "cedar_reg.h"

#if !defined(CEDARPHY_STANDALONE) || !defined(CONFIG_CEDARMAC_FULL_API)
#error "This role needs standalone cedarphy and CedarMAC's full ESP-IDF API"
#endif

/* Use the same MAC stop/resume pair as the CedarMAC channel switch. */
extern bool esp32_radio_pause(void);
extern void esp32_radio_resume(void);

/* SHORT and DOUBLE have nominal 96 and 192 us PPDUs at 6 Mb/s. */
enum { CHAN = 6, MAX_MS = 8000, POWER_QDBM = 8 };
enum { FRAME_LEN = 1400, SHORT_LEN = 48, DOUBLE_LEN = 120 };
#define TERM_A (CEDAR_BASE_FE2 + 0xc4u)
#define TERM_B (CEDAR_BASE_FE2 + 0xc8u)
#define UNITY 1000000u

typedef struct {
    unsigned width, a, b, bypass;
} settings_t;

static const struct {
    const char *name;
    settings_t set;
} cases[] = {
    {"base", {0, UNITY, UNITY, 0}},   /* untouched */
    {"bb0",  {0, UNITY, UNITY, 0}},   /* reset control */
    {"bb1",  {1, UNITY, UNITY, 0}},   /* digital field only, no HT40 change */
    {"bb2",  {2, UNITY, UNITY, 0}},
    {"bb3",  {3, UNITY, UNITY, 0}},
    {"amax", {0, 1048575, UNITY, 0}},
    {"bmax", {0, UNITY, 1048575, 0}},
    {"b103", {0, UNITY, 1030000, 0}},
    {"b102", {0, UNITY, 1020000, 0}},
    {"b101", {0, UNITY, 1010000, 0}},
    {"b999", {0, UNITY, 999000, 0}},
    {"b99",  {0, UNITY, 990000, 0}},
    {"b98",  {0, UNITY, 980000, 0}},
    {"b97",  {0, UNITY, 970000, 0}},
    {"b96",  {0, UNITY, 960000, 0}},
    {"b95",  {0, UNITY, 950000, 0}},
    {"b94",  {0, UNITY, 940000, 0}},
    {"a90",  {0, 900000, UNITY, 0}},
    {"b90",  {0, UNITY, 900000, 0}},
    {"a75",  {0, 750000, UNITY, 0}},
    {"b75",  {0, UNITY, 750000, 0}},
    {"a50",  {0, 500000, UNITY, 0}},
    {"b50",  {0, UNITY, 500000, 0}},
    {"b25",  {0, UNITY, 250000, 0}},
    {"ab50", {0, 500000, 500000, 0}}, /* unity ratio */
    {"b50off", {0, UNITY, 500000, 1}}, /* bypass control */
};

static uint8_t packet[FRAME_LEN];
static QueueHandle_t complete;

static settings_t read_settings(void)
{
    return (settings_t) {
        cedar_reg_get_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_CLOCK_MODE),
        cedar_reg_get_field(TERM_A, 19, 0), cedar_reg_get_field(TERM_B, 19, 0),
        cedar_reg_get_field(CEDAR_REG_FETX_STATUS, 30, 30)
    };
}

static bool equal(settings_t x, settings_t y)
{
    return x.width == y.width && x.a == y.a && x.b == y.b && x.bypass == y.bypass;
}

static void report(const char *tag)
{
    settings_t s = read_settings();
    printf("OFDM %s bb=%u a=%u b=%u bypass=%u cfg=%08" PRIx32 "\n",
           tag, s.width, s.a, s.b, s.bypass,
           cedar_hal_reg_read(CEDAR_REG_WIFI_BB_CFG));
}

static bool apply(settings_t s)
{
    if (!esp32_radio_pause()) {
        esp32_radio_resume();
        return false;
    }
    cedar_agc_disable();
    uint32_t level = cedar_hal_enter_critical();
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_CLOCK_MODE, s.width);
    cedar_reg_set_field(TERM_A, 19, 0, s.a);
    cedar_reg_set_field(TERM_B, 19, 0, s.b);
    cedar_reg_set_field(CEDAR_REG_FETX_STATUS, 30, 30, s.bypass);
    cedar_hal_exit_critical(level);
    cedar_bb_reset();
    esp32_radio_resume();
    cedar_agc_enable();
    return equal(read_settings(), s);
}

static void sent(const esp_80211_tx_info_t *info)
{
    bool ok = info && info->rate == WIFI_PHY_RATE_6M && info->tx_status == WIFI_SEND_SUCCESS;
    xQueueSend(complete, &ok, 0);
}

static void run(unsigned index, unsigned ms, unsigned length)
{
    settings_t saved = read_settings(), test = cases[index].set;
    if (!equal(saved, cases[0].set)) {
        report("UNEXPECTED");
        return;
    }
    if (index && !apply(test)) {
        puts("OFDM ERROR apply");
        if (!apply(saved))
            esp_restart();
        return;
    }
    report("SET");
    printf("OFDM BEGIN %s %u length=%u\n", cases[index].name, ms, length);
    fflush(stdout);
    int64_t start = esp_timer_get_time();
    unsigned count = 0, failed = 0, min_us = UINT32_MAX, max_us = 0, sum_us = 0;
    uint32_t random = 137;
    while (esp_timer_get_time() - start < ms * 1000LL && count < 4096) {
        if (!equal(read_settings(), test)) {
            puts("OFDM ERROR changed");
            ++failed;
            break;
        }
        memcpy(packet + 32, &count, sizeof count);
        int64_t t = esp_timer_get_time();
        esp_err_t err = esp_wifi_80211_tx(WIFI_IF_STA, packet, length, true);
        if (err != ESP_OK) {
            printf("OFDM ERROR submit=%d\n", (int)err);
            ++failed;
            break;
        }
        bool ok = false;
        if (xQueueReceive(complete, &ok, pdMS_TO_TICKS(150)) != pdTRUE) {
            /* Do not touch the registers with an unconfirmed DMA in flight. */
            puts("OFDM ERROR callback timeout, rebooting");
            fflush(stdout);
            esp_restart();
        }
        if (!ok) {
            puts("OFDM ERROR TX status");
            ++failed;
            break;
        }
        unsigned elapsed = (unsigned)(esp_timer_get_time() - t);
        if (elapsed < min_us) min_us = elapsed;
        if (elapsed > max_us) max_us = elapsed;
        sum_us += elapsed;
        ++count;
        random = random * 1664525u + 1013904223u;
        unsigned gap = length == FRAME_LEN ? 2u + (random >> 30) : 1u + (random >> 31);
        TickType_t ticks = pdMS_TO_TICKS(gap);
        vTaskDelay(ticks ? ticks : 1);
    }
    int64_t duration = esp_timer_get_time() - start;
    report("END");
    if (index && !apply(saved)) {
        puts("OFDM ERROR restore, rebooting");
        esp_restart();
    }
    report("IDLE");
    printf("OFDM DONE %s count=%u fail=%u elapsed=%" PRId64 " min=%u avg=%u max=%u\n",
           cases[index].name, count, failed, duration, count ? min_us : 0,
           count ? sum_us / count : 0, max_us);
    fflush(stdout);
}

static void command(const char *cmd)
{
    if (!strcmp(cmd, "INFO")) {
        report("IDLE");
        return;
    }
    char op[8], name[12], extra;
    unsigned ms;
    if (sscanf(cmd, "%7s %11s %4u %c", op, name, &ms, &extra) == 3 &&
        ms >= 10 && ms <= MAX_MS) {
        unsigned length = 0;
        if (!strcmp(op, "RUN")) length = FRAME_LEN;
        if (!strcmp(op, "SHORT")) length = SHORT_LEN;
        if (!strcmp(op, "DOUBLE")) length = DOUBLE_LEN;
        for (unsigned i = 0; length && i < sizeof cases / sizeof cases[0]; ++i) {
            if (!strcmp(name, cases[i].name)) {
                run(i, ms, length);
                return;
            }
        }
    }
    puts("OFDM ERROR command");
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_config_80211_tx_rate(WIFI_IF_STA, WIFI_PHY_RATE_6M));
    complete = xQueueCreate(1, sizeof(bool));
    ESP_ERROR_CHECK(complete ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(CHAN, WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(POWER_QDBM));
    int8_t p;
    ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&p));
    ESP_ERROR_CHECK(esp_wifi_register_80211_tx_cb(sent));
    /* Broadcast vendor action, lab data only. No unicast retries. */
    packet[0] = 0xd0;
    memset(packet + 4, 0xff, 6);
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, packet + 10));
    memset(packet + 16, 0xff, 6);
    memcpy(packet + 24, (uint8_t[]){127, 2, 0, 0, 'O', 'F', 'D', 'M'}, 8);
    uint32_t r = 1001;
    for (size_t i = 36; i < sizeof packet; ++i) {
        r = r * 1664525u + 1013904223u;
        packet[i] = r >> 24;
    }
    printf("OFDM READY ch=%u rate=6 cap=%d\n", CHAN, (int)p);
    report("IDLE");
    char line[56];
    size_t n = 0;
    for (;;) {
        char c;
        if (read(STDIN_FILENO, &c, 1) != 1) {
            vTaskDelay(1);
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (n && n < sizeof line) {
                line[n] = 0;
                command(line);
                fflush(stdout);
            }
            n = 0;
        } else if (n < sizeof line) {
            line[n++] = c;
        }
    }
}
