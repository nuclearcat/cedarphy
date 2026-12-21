/*
 * Host test of the link layer of the build without the reference
 * library (target/esp32/cedar_link_esp32.c): the file is compiled as
 * it is and linked with the portable code, the fake HAL and a stand-in
 * for the one ROM function it uses.
 *
 * What is checked is what spec/standalone.md 1.5 asks of the layer:
 * every link name exists with its prototype, one state that survives
 * from the first call on, and the table install.  What the functions
 * do is the business of the other tests.
 */
#include <stdio.h>
#include <string.h>
#include "cedar_phy.h"
#include "fake_hal.h"
#include "radio_model.h"

static int failures;
static int checks;

#define CHECK_EQ(got, want) do { \
    long long g_ = (long long)(got), w_ = (long long)(want); \
    checks++; \
    if (g_ != w_) { \
        failures++; \
        printf("FAIL %s:%d: %s = %lld (0x%llx), want %lld (0x%llx)\n", \
               __func__, __LINE__, #got, g_, (unsigned long long)g_, \
               w_, (unsigned long long)w_); \
    } \
} while (0)

/* The link names, as their importers declare them. */
int register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data,
                        int cal_mode);
void phy_wakeup_init(void);
void phy_close_rf(void);
void phy_init_param_set(uint8_t param);
uint32_t phy_get_rf_cal_version(void);
char *get_phy_version_str(void);
void ant_dft_cfg(bool default_ant);
void ant_tx_cfg(uint8_t ant0);
void ant_rx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1);
void phy_wifi_enable_set(uint8_t enable);
void disable_wifi_agc(void);
void enable_wifi_agc(void);
void noise_check_loop(int unused, int update);
int read_hw_noisefloor(void);
void tx_pwctrl_background(int apply, int print);
void bb_wdt_int_enable(uint8_t enable);
void bb_wdt_timeout_clear(void);
void phy_disable_low_rate(void);
void set_rx_sense(int dbm);
uint32_t bb_wdt_get_status(void);
int phy_change_channel_nomac(uint16_t freq_mhz, bool home, bool reset,
                             int8_t bw_cfg);
void phy_enable_low_rate(void);
int register_chipv7_phy_init_param(const int8_t *init_data);
void chip_v7_set_chan_misc(int8_t channel);
void chip_v7_set_chan_nomac(uint8_t center, uint8_t side);
void phy_set_most_tpw(int8_t power);
int8_t phy_get_most_tpw(void);
void phy_chan_dump_cfg(int manual, int shift, int legacy, int ht, int stbc);
void phy_chan_filt_set(int filter, int merge);
void ant_wifitx_cfg(uint8_t ant0, uint8_t ant1);
void ant_wifirx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1);
void phy_dis_hw_set_freq(void);
void phy_en_hw_set_freq(void);
void phy_force_wifi_chan(void);
void phy_unforce_wifi_chan(void);
uint16_t phy_get_fetx_delay(void);
extern void (**g_phyFuns)(void);
extern const uint8_t cedarphy_link_anchor;

/* The ROM's table and its accessor. */
static void rom_routine(void)
{
}

static void (*rom_table[106])(void);
static unsigned romfuncs_calls;

void (**phy_get_romfuncs(void))(void);
void (**phy_get_romfuncs(void))(void)
{
    romfuncs_calls++;
    return rom_table;
}

static unsigned replaced(void)
{
    unsigned n = 0;

    for (unsigned i = 0; i < 106; i++)
        n += rom_table[i] != rom_routine;
    return n;
}

static uint8_t init_data[128];
static uint8_t cal_data[1904];
static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };

/* A power-up of the chip: registers at their reset values, the table
 * the ROM's. */
static void power_up(void)
{
    fake_reset();
    fake_set_i2c(0x62, 7, 0x80);
    fake_set_i2c(0x62, 5, 140);
    fake_set_i2c(0x6a, 5, 22);
    radio_model_reinstall();
    fake_set_temp_sens(120);
    for (unsigned i = 0; i < 106; i++)
        rom_table[i] = rom_routine;
}

int main(void)
{
    int8_t ceiling;

    memcpy(init_data + 44, targets, 6);
    fake_reset();
    radio_model_install();
    radio_model_typical(16 * 30);
    power_up();

    /* Before the bring-up: no table yet, and the calls the firmware
     * makes this early work without one. */
    CHECK_EQ(g_phyFuns == NULL, 1);
    CHECK_EQ(cedarphy_link_anchor != 0, 1);
    CHECK_EQ(strncmp(get_phy_version_str(), "cedarphy", 8), 0);
    CHECK_EQ(strpbrk(get_phy_version_str(), "0123456789") == NULL, 1);
    CHECK_EQ(phy_get_rf_cal_version(), 4863);
    phy_init_param_set(1);
    phy_wifi_enable_set(1);
    CHECK_EQ(phy_get_most_tpw(), 0);
    CHECK_EQ(register_chipv7_phy_init_param((const int8_t *)init_data), 0);
    CHECK_EQ(phy_get_most_tpw(), 78);
    phy_set_most_tpw(70);
    /* nothing is calibrated yet, so every target is still 0; what
     * matters here is that the answer is no longer the board's */
    ceiling = phy_get_most_tpw();
    CHECK_EQ(ceiling, 0);
    CHECK_EQ(romfuncs_calls, 0);
    CHECK_EQ(replaced(), 0);

    /* The bring-up installs the table and keeps what was set before
     * it: a reset of the state here would make the ceiling query
     * answer with the board's highest target again. */
    CHECK_EQ(register_chipv7_phy(init_data, cal_data, 2), 1);
    CHECK_EQ(g_phyFuns == rom_table, 1);
    CHECK_EQ(romfuncs_calls, 1);
    CHECK_EQ(replaced(), 47);
    CHECK_EQ(rom_table[72] == rom_routine, 1);
    CHECK_EQ(phy_get_most_tpw() != 78, 1);

    /* Every other link name, once: they exist and run. */
    fake_reset();
    radio_model_reinstall();
    fake_set_reg(0x3ff5d008u, 0x12345678);
    CHECK_EQ(bb_wdt_get_status(), 0x12345678);
    CHECK_EQ(fake_count(), 1);
    bb_wdt_timeout_clear();
    CHECK_EQ(fake_count(), 3);
    CHECK_EQ(fake_reg(0x3ff5d040u), 1u << 29);
    bb_wdt_int_enable(1);
    CHECK_EQ(fake_reg(0x3ff5d040u), 3u << 29);
    chip_v7_set_chan_nomac(6, 0);
    CHECK_EQ(phy_change_channel_nomac(2462, false, false, 0), 0);
    chip_v7_set_chan_misc(11);
    disable_wifi_agc();
    enable_wifi_agc();
    noise_check_loop(0, 1);
    (void)read_hw_noisefloor();
    tx_pwctrl_background(1, 0);
    set_rx_sense(-70);
    phy_enable_low_rate();
    CHECK_EQ(fake_reg(0x3ff5c860u) & (3u << 10), 3u << 10);
    phy_disable_low_rate();
    CHECK_EQ(fake_reg(0x3ff5c860u) & (3u << 10), 0);
    phy_chan_dump_cfg(1, 3, 1, 1, 1);
    CHECK_EQ(fake_reg(0x3ff5cd0cu) & 0xff, 0x3f);
    /* an int whose low bit is clear is "off", as the reference has it */
    phy_chan_dump_cfg(2, 0x13, 2, 2, 2);
    CHECK_EQ(fake_reg(0x3ff5cd0cu) & 0xff, 0x30);
    phy_chan_filt_set(1, 0);
    CHECK_EQ(fake_reg(0x3ff5c074u) & (1u << 13), 1u << 13);
    ant_dft_cfg(true);
    ant_tx_cfg(1);
    ant_rx_cfg(false, 1, 2);
    ant_wifitx_cfg(3, 4);
    CHECK_EQ(fake_reg(0x3ff45104u) & 0x000f0f00u, 0x00040300u);
    ant_wifirx_cfg(true, 5, 6);
    CHECK_EQ(fake_reg(0x3ff45108u) & 0x000f0f0fu, 0x00060605u);
    phy_dis_hw_set_freq();
    phy_en_hw_set_freq();
    phy_force_wifi_chan();
    phy_unforce_wifi_chan();
    (void)phy_get_fetx_delay();
    phy_close_rf();
    phy_wakeup_init();
    CHECK_EQ(phy_get_most_tpw() != 78, 1);
    CHECK_EQ(romfuncs_calls, 1);

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
