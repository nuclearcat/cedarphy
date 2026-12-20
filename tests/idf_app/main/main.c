/*
 * Hybrid link test for the ESP32, with an on-chip A/B check.
 *
 * The original library initialises and calibrates the radio. Then, for
 * each channel, the channel is set three times from the same starting
 * channel: twice by the original and once by cedarphy. After each, the
 * registers a channel change writes, the filter and TX-capacitor I2C
 * registers and the original's saved calibration block are read back.
 *
 *   A/A: original against original: what differs is hardware noise
 *        (lock results, status bits), not a defect.
 *   A/B: original against cedarphy: anything beyond the A/A differences
 *        is a defect.
 *
 * It transmits nothing.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_phy_init.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cedar_hybrid.h"
#include "cedar_shim.h"

void chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg);        /* cedarphy, through --wrap */
void __real_chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg); /* the original */
void phy_set_most_tpw(int8_t power);        /* cedarphy, through --wrap */
void __real_phy_set_most_tpw(int8_t power); /* the original */
void disable_wifi_agc(void);
void enable_wifi_agc(void);
void phy_dis_hw_set_freq(void);
void phy_en_hw_set_freq(void);
uint32_t esp_dport_access_reg_read(uint32_t reg);
extern void (**g_phyFuns)(void);

/* Registers written by a channel change (spec/). */
static const uint32_t regs[] = {
    0x3ff00024, 0x3ff4504c, 0x3ff45050, 0x3ff45054, 0x3ff45058, 0x3ff4505c,
    0x3ff45060, 0x3ff45064, 0x3ff45068, 0x3ff450f0, 0x3ff46000, 0x3ff46004,
    0x3ff46008, 0x3ff460a0, 0x3ff4e0c4, 0x3ff4e130, 0x3ff4e134, 0x3ff4e138,
    0x3ff5103c, 0x3ff5c018, 0x3ff5c01c, 0x3ff5c02c, 0x3ff5c030, 0x3ff5c038,
    0x3ff5c07c, 0x3ff5c080, 0x3ff5c0a0, 0x3ff5c0d0, 0x3ff5c400, 0x3ff5c450,
    0x3ff5cc0c, 0x3ff5cc48, 0x3ff5d000, 0x3ff5d014, 0x3ff5d018, 0x3ff5d01c,
    0x3ff5d020, 0x3ff5d030, 0x6001cc18, 0x6001cc1c, 0x6001cc20, 0x6001cc24,
    0x6001ccb0, 0x6001d018, 0x6001d01c, 0x60033c6c,
};
#define NREG (sizeof regs / sizeof regs[0])

/* Internal I2C registers written by a channel change: block, host, register. */
static const uint8_t i2c[][3] = {
    {0x67, 1, 1}, {0x67, 1, 2}, {0x67, 1, 3}, {0x67, 1, 4}, {0x67, 1, 9}, {0x67, 1, 10},
    {0x6b, 2, 1}, {0x6b, 2, 2},
};
#define NI2C (sizeof i2c / sizeof i2c[0])

struct snap {
    uint32_t reg[NREG];
    uint8_t i2c[NI2C];
    uint8_t cal[CEDAR_ORIG_CAL_BLOCK_LEN];
};

static void take(struct snap *s)
{
    /* ROM-table entry 38: internal I2C read */
    uint8_t (*i2c_read)(uint8_t, uint8_t, uint8_t) =
        (uint8_t (*)(uint8_t, uint8_t, uint8_t))g_phyFuns[38];

    for (unsigned i = 0; i < NREG; i++)
        s->reg[i] = esp_dport_access_reg_read(regs[i]);
    for (unsigned i = 0; i < NI2C; i++)
        s->i2c[i] = i2c_read(i2c[i][0], i2c[i][1], i2c[i][2]);
    memcpy(s->cal, cedar_shim_orig_map()->cal_block, sizeof s->cal);
}

/* Number of differing items, without printing: used as a control. */
static int count(const struct snap *a, const struct snap *b)
{
    int n = 0;
    for (unsigned i = 0; i < NREG; i++)
        n += a->reg[i] != b->reg[i];
    for (unsigned i = 0; i < NI2C; i++)
        n += a->i2c[i] != b->i2c[i];
    for (unsigned i = 0; i < sizeof a->cal; i++)
        n += a->cal[i] != b->cal[i];
    return n;
}

static int diff(const char *tag, uint8_t ch, const struct snap *a, const struct snap *b)
{
    int n = 0;
    for (unsigned i = 0; i < NREG; i++)
        if (a->reg[i] != b->reg[i]) {
            printf("  %s ch%u reg %08lx: %08lx / %08lx\n", tag, ch, (unsigned long)regs[i],
                   (unsigned long)a->reg[i], (unsigned long)b->reg[i]);
            n++;
        }
    for (unsigned i = 0; i < NI2C; i++)
        if (a->i2c[i] != b->i2c[i]) {
            printf("  %s ch%u i2c %02x.%u.%02x: %02x / %02x\n", tag, ch, i2c[i][0], i2c[i][1],
                   i2c[i][2], a->i2c[i], b->i2c[i]);
            n++;
        }
    for (unsigned i = 0; i < sizeof a->cal; i++)
        if (a->cal[i] != b->cal[i]) {
            printf("  %s ch%u state +%u: %02x / %02x\n", tag, ch, i, a->cal[i], b->cal[i]);
            n++;
        }
    return n;
}

static struct snap o1, o2, c, other;

void app_main(void)
{
    static const uint8_t bw_cfgs[] = {0, 2, 3};
    int aa = 0, ab = 0, cases = 0, blind = 0;

    esp_phy_enable(PHY_MODEM_WIFI);
    printf("cedarphy hybrid test: PHY enabled\n");

    phy_dis_hw_set_freq();
    disable_wifi_agc();
    for (unsigned b = 0; b < sizeof bw_cfgs; b++) {
        for (uint8_t ch = 1; ch <= 14; ch++) {
            uint8_t from = (uint8_t)((ch + 6) % 14 + 1);
            uint8_t bw = bw_cfgs[b];

            __real_chip_v7_set_chan_nomac(from, 0);
            take(&other);
            __real_chip_v7_set_chan_nomac(ch, bw);
            take(&o1);
            __real_chip_v7_set_chan_nomac(from, 0);
            __real_chip_v7_set_chan_nomac(ch, bw);
            take(&o2);
            __real_chip_v7_set_chan_nomac(from, 0);
            chip_v7_set_chan_nomac(ch, bw);
            take(&c);

            int n_aa = diff("A/A", ch, &o1, &o2);
            int n_ab = diff("A/B", ch, &o1, &c);
            /* Control: the starting channel must look different, or the
             * check sees nothing. */
            int n_ctl = count(&other, &o1);
            printf("ch %2u bw %u: A/A %d, A/B %d (other channel: %d)\n", ch, bw, n_aa, n_ab, n_ctl);
            blind += n_ctl == 0;
            aa += n_aa;
            ab += n_ab;
            cases++;
            vTaskDelay(1);
        }
    }
    /* The TX power ceiling, on a fixed channel.  Low ceilings push the
     * PA code off the original's table (spec/tx_power.md 9), which is
     * where a reimplementation can differ without a channel change
     * showing it. */
    int p_aa = 0, p_ab = 0, p_cases = 0;
    __real_chip_v7_set_chan_nomac(6, 0);
    for (int power = 80; power >= 0; power -= 4) {
        __real_phy_set_most_tpw(78);
        __real_phy_set_most_tpw((int8_t)power);
        take(&o1);
        __real_phy_set_most_tpw(78);
        __real_phy_set_most_tpw((int8_t)power);
        take(&o2);
        __real_phy_set_most_tpw(78);
        phy_set_most_tpw((int8_t)power);
        take(&c);
        int n_aa = diff("A/A", 6, &o1, &o2);
        int n_ab = diff("A/B", 6, &o1, &c);
        printf("power %2d: A/A %d, A/B %d, gain words %08lx %08lx\n", power, n_aa, n_ab,
               (unsigned long)o1.reg[11], (unsigned long)o1.reg[12]);
        p_aa += n_aa;
        p_ab += n_ab;
        p_cases++;
        vTaskDelay(1);
    }
    __real_phy_set_most_tpw(78);
    printf("cedarphy hybrid test: power ceiling, %d cases, A/A differences %d, A/B differences %d\n",
           p_cases, p_aa, p_ab);

    enable_wifi_agc();
    phy_en_hw_set_freq();
    printf("cedarphy hybrid test: done, %d cases, A/A differences %d, A/B differences %d, "
           "blind cases %d\n", cases, aa, ab, blind);
}
