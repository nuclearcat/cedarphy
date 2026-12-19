/*
 * Smallest firmware that goes through the hybrid link: the original
 * library initialises and calibrates the radio, then the channel is set
 * through the entry points cedarphy has taken over.
 *
 * It is a link and smoke test only: it transmits nothing.
 */
#include <stdint.h>
#include <stdio.h>

#include "esp_phy_init.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg);
void disable_wifi_agc(void);
void enable_wifi_agc(void);
void phy_dis_hw_set_freq(void);
void phy_en_hw_set_freq(void);

void app_main(void)
{
    esp_phy_enable(PHY_MODEM_WIFI);
    printf("cedarphy hybrid test: PHY enabled\n");

    for (uint8_t ch = 1; ch <= 14; ch++) {
        phy_dis_hw_set_freq();
        disable_wifi_agc();
        chip_v7_set_chan_nomac(ch, 0);
        enable_wifi_agc();
        phy_en_hw_set_freq();
        printf("channel %u set\n", ch);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    printf("cedarphy hybrid test: done\n");
}
