/*
 * Read-only survey of the clocking, filter and synthesiser settings in
 * force after a normal initialisation: experiment A of
 * spec/narrowband.md.  Writes nothing except the frequency memory
 * address field, which it puts back.
 *
 * Build with -DROLE=survey -DWITH_CEDARPHY=ON -DCEDARPHY_PASSTHROUGH=ON:
 * the original PHY does all the work, cedarphy is linked only for its
 * register access and for the map of the original's state.
 */
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_private/esp_clk.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "cedar_hal.h"
#include "cedar_hybrid.h"
#include "cedar_phy.h"
#include "cedar_reg.h"
#include "cedar_shim.h"

#define BLK_SYNTH   0x62, 1
#define BLK_BBPLL   0x66, 4
#define BLK_FILTER  0x67, 1
#define BLK_BIAS    0x6a, 2

static void dump_block(const char *name, uint8_t block, uint8_t host, unsigned n)
{
    printf("survey: %s", name);
    for (unsigned i = 0; i < n; i++)
        printf(" %02x", cedar_hal_i2c_read(block, host, i));
    printf("\n");
}

static void dump_reg(const char *name, uint32_t addr)
{
    printf("survey: %s %08x = %08x\n", name, (unsigned)addr, (unsigned)cedar_hal_reg_read(addr));
}

static uint32_t mem[256];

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
    ESP_ERROR_CHECK(esp_wifi_start());
    /* An idle station powers the radio down, and the analogue blocks and
     * the baseband then read as zero.  Monitor mode keeps it receiving. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    ESP_ERROR_CHECK(esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE));
    vTaskDelay(pdMS_TO_TICKS(500));

    printf("survey: begin, cpu %d Hz, apb %d Hz, xtal %d Hz\n",
           esp_clk_cpu_freq(), esp_clk_apb_freq(), esp_clk_xtal_freq());

    const struct cedar_orig_map *m = cedar_shim_orig_map();
    printf("survey: r %u, F %u %u %u %u, bt codes %u %u\n",
           cedar_hal_i2c_read_mask(BLK_BIAS, 5, 5, 0),
           m->cal_block[84], m->cal_block[85], m->cal_block[86], m->cal_block[87],
           m->cal_block[88], m->cal_block[89]);
    dump_block("filter 0x67:", BLK_FILTER, 16);
    dump_block("bbpll 0x66:", BLK_BBPLL, 13);
    dump_block("synth 0x62:", BLK_SYNTH, 8);
    dump_block("bias 0x6a:", BLK_BIAS, 8);
    dump_reg("bbcfg", 0x3ff00024);
    dump_reg("sysclk_conf", 0x3ff66000);
    dump_reg("tx ratio a", 0x3ff450c4);
    dump_reg("tx ratio b", 0x3ff450c8);
    dump_reg("tx ratio ctl", 0x3ff450d0);
    dump_reg("clk gates", 0x3ff460a0);
    dump_reg("tx dig filter", 0x3ff5c400);
    dump_reg("bw_b", 0x3ff5cc0c);

    /* The memory address shares its field with the channel command, so
     * the whole control word is restored before anyone can retune. */
    uint32_t level = cedar_hal_enter_critical();
    uint32_t ctrl = cedar_hal_reg_read(CEDAR_REG_SEQ_CTRL);
    for (unsigned a = 0; a < 256; a++)
        mem[a] = cedar_freq_mem_read(a);
    cedar_hal_reg_write(CEDAR_REG_SEQ_CTRL, ctrl);
    cedar_hal_exit_critical(level);

    printf("survey: seq ctrl %08x\n", (unsigned)ctrl);
    for (unsigned a = 0; a < 256; a += 4)
        printf("survey: mem %3u: %08x %08x %08x %08x\n", a,
               (unsigned)mem[a], (unsigned)mem[a + 1], (unsigned)mem[a + 2], (unsigned)mem[a + 3]);
    printf("survey: end\n");
    for (;;)
        vTaskDelay(pdMS_TO_TICKS(1000));
}
