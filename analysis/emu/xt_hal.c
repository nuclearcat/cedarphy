/*
 * Hardware layer for running the portable code inside the emulator.
 *
 * analysis/emu/xt.py compiles src/ for the ESP32 together with this
 * file and links the result beside the reference image, so that our
 * code runs as Xtensa instructions in the same interpreter and against
 * the same register model as the original (compare.py --xt).  Each
 * cedar_hal_ function maps onto the chip the way the target's layer
 * does: a direct access to the register address, a call of the
 * firmware function the original imports as well, or a call through
 * the ROM's table of function pointers.  The firmware functions are
 * not linked: the linker gives each the address it has in the
 * reference image, where the emulator runs a Python function in its
 * place (machine.py), the same one for both sides.
 *
 * Analysis tooling, not part of the implementation.  It contains no
 * knowledge of the original beyond interface facts: imported names,
 * ROM-table entry numbers (spec/rom_table.md), register addresses.
 */
#include <stdbool.h>
#include <stdint.h>
#include "cedar_hal.h"
#include "cedar_phy.h"
#include "cedar_hybrid.h"

/* Imports of the original library that ours uses too
 * (spec/interface.md section 3). */
uint32_t esp_dport_access_reg_read(uint32_t reg);
void ets_delay_us(uint32_t us);
uint32_t phy_enter_critical(void);
void phy_exit_critical(uint32_t level);
int phy_printf(const char *format, ...);
int rtc_get_xtal(void);
uint32_t temprature_sens_read(void);

/* The pointer to the ROM function table: the original's variable. */
typedef void (*rom_entry)(void);
extern rom_entry *g_phyFuns;

/* The harness: install the table as the arrangement under test has
 * it (compare.py). */
void xt_rom_table_install(void);

#define ROM(type, n) ((type)g_phyFuns[n])
#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/* The state the entry points are called with, and the map of the
 * original's variables for the state exchange; the harness fills the
 * map in. */
struct cedar_phy xt_phy;
struct cedar_orig_map xt_map;

/* Registers and time. */

uint32_t cedar_hal_reg_read(uint32_t addr)
{
    return esp_dport_access_reg_read(addr);
}

uint32_t cedar_hal_reg_read_raw(uint32_t addr)
{
    return REG32(addr);
}

void cedar_hal_reg_write(uint32_t addr, uint32_t value)
{
    REG32(addr) = value;
}

void cedar_hal_delay_us(uint32_t us)
{
    ets_delay_us(us);
}

/* Internal I2C: ROM-table entries 38, 40, 41, 42. */

uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg)
{
    return ROM(uint8_t (*)(uint8_t, uint8_t, uint8_t), 38)(block, host, reg);
}

void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data)
{
    ROM(void (*)(uint8_t, uint8_t, uint8_t, uint8_t), 40)(block, host, reg,
                                                          data);
}

uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb)
{
    return ROM(uint8_t (*)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t), 41)
        (block, host, reg, msb, lsb);
}

void cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                              uint8_t msb, uint8_t lsb, uint8_t data)
{
    ROM(void (*)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t), 42)
        (block, host, reg, msb, lsb, data);
}

/* Kept ROM entries, by number. */

void cedar_hal_rom8_set_loopback_gain(uint16_t pa, uint16_t chain_en,
                                      uint16_t bb)
{
    ROM(void (*)(uint16_t, uint16_t, uint16_t), 8)(pa, chain_en, bb);
}

void cedar_hal_rom10_loopback_mode_en(bool en)
{
    ROM(void (*)(bool), 10)(en);
}

int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower)
{
    return ROM(int32_t (*)(int32_t, int32_t, int32_t), 11)(value, upper,
                                                           lower);
}

void cedar_hal_rom17_start_tx_tone_step(uint8_t en1, int16_t step1,
                                        uint8_t att1, uint8_t en2,
                                        int16_t step2, uint8_t att2)
{
    ROM(void (*)(uint8_t, int16_t, uint8_t, uint8_t, int16_t, uint8_t), 17)
        (en1, step1, att1, en2, step2, att2);
}

void cedar_hal_rom19_stop_tx_tone(int which)
{
    ROM(void (*)(int), 19)(which);
}

void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef)
{
    ROM(void (*)(uint8_t, int), 24)(notch, coef);
}

void cedar_hal_rom30_noise_floor_auto_set(void)
{
    ROM(void (*)(void), 30)();
}

uint16_t cedar_hal_rom47_pbus_rd(uint8_t bus, uint8_t word)
{
    return ROM(uint16_t (*)(uint8_t, uint8_t), 47)(bus, word);
}

void cedar_hal_rom49_pbus_workmode(void)
{
    ROM(void (*)(void), 49)();
}

void cedar_hal_rom50_pbus_set_rxgain(uint32_t code)
{
    ROM(void (*)(uint32_t), 50)(code);
}

void cedar_hal_rom51_pbus_xpd_rx_off(void)
{
    ROM(void (*)(void), 51)();
}

void cedar_hal_rom52_pbus_xpd_rx_on(uint16_t bb)
{
    ROM(void (*)(uint16_t), 52)(bb);
}

void cedar_hal_rom53_pbus_xpd_tx_off(void)
{
    ROM(void (*)(void), 53)();
}

void cedar_hal_rom55_pbus_set_dco(uint16_t *words)
{
    ROM(void (*)(uint16_t *), 55)(words);
}

void cedar_hal_rom58_write_rfpll_sdm(uint8_t *divider)
{
    ROM(void (*)(uint8_t *), 58)(divider);
}

uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset)
{
    return ROM(uint16_t (*)(int8_t, uint8_t, int16_t), 61)(channel, xtal_sel,
                                                           freq_offset);
}

void cedar_hal_rom62_phy_freq_correct(bool en, int16_t offset)
{
    ROM(void (*)(bool, int16_t), 62)(en, offset);
}

void cedar_hal_rom63_set_rf_freq_offset(uint8_t xtal_sel, uint16_t freq_mhz,
                                        int16_t offset)
{
    ROM(void (*)(uint8_t, uint16_t, int16_t), 63)(xtal_sel, freq_mhz, offset);
}

void cedar_hal_rom69_txdc_cal_init(uint16_t *table, uint16_t pa, uint16_t bb,
                                   bool flag)
{
    ROM(void (*)(uint16_t *, uint16_t, uint16_t, bool), 69)(table, pa, bb,
                                                            flag);
}

int8_t cedar_hal_rom74_txiq_set_reg(int8_t value, bool gain)
{
    return ROM(int8_t (*)(int8_t, bool), 74)(value, gain);
}

int16_t cedar_hal_rom77_txtone_linear_pwr(bool mean)
{
    return ROM(int16_t (*)(bool), 77)(mean);
}

int32_t cedar_hal_rom80_abs_temp(int32_t value)
{
    return ROM(int32_t (*)(int32_t), 80)(value);
}

uint16_t cedar_hal_rom89_get_rfcal_rxiq_data(int16_t tone, uint8_t atten,
                                             bool print)
{
    return ROM(uint16_t (*)(int16_t, uint8_t, bool), 89)(tone, atten, print);
}

int16_t cedar_hal_rom94_get_power_db(uint16_t offset)
{
    return ROM(int16_t (*)(uint16_t), 94)(offset);
}

void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff)
{
    ROM(void (*)(uint8_t *, uint8_t *, int16_t), 99)(out, in, backoff);
}

void cedar_hal_rom_table_install(void)
{
    xt_rom_table_install();
}

/* Firmware services. */

uint32_t cedar_hal_enter_critical(void)
{
    return phy_enter_critical();
}

void cedar_hal_exit_critical(uint32_t level)
{
    phy_exit_critical(level);
}

int cedar_hal_rtc_get_xtal(void)
{
    return rtc_get_xtal();
}

void cedar_hal_log(const char *msg)
{
    (void)phy_printf("%s", msg);
}

/* Nothing is formatted: the emulator's phy_printf ignores its
 * arguments. */
void cedar_hal_printf(const char *fmt, ...)
{
    (void)phy_printf(fmt);
}

/* What a firmware without set_xpd_sar() does (cedar_hal.h): the two
 * power bits of SENS_SAR_MEAS_WAIT2_REG. */
void cedar_hal_set_xpd_sar(bool on)
{
    uint32_t v = REG32(0x3ff4880c);

    REG32(0x3ff4880c) = (v & ~(3u << 18)) | (on ? 3u << 18 : 0u);
}

uint32_t cedar_hal_temp_sens_read(void)
{
    return temprature_sens_read();
}

/* An item of the state that no export of the hybrid map writes back
 * (compare.py, Case.carry): the harness reads it here. */
uint32_t xt_field_bt_power_track_en(void)
{
    return xt_phy.bt_power_track_en;
}

/* Table slots with the ROM's signatures for the replacements that take
 * the state first (25, 33, 37, 39, 95).  The harness stores these in
 * the table when the arrangement under test has our replacements
 * there. */

int xt_slot25(int8_t channel, uint16_t freq_mhz, int8_t bw_cfg)
{
    return cedar_rom25_spur_coef_cfg(&xt_phy, channel, freq_mhz, bw_cfg);
}

void xt_slot33(int16_t noise)
{
    cedar_rom33_set_noise_floor(&xt_phy, noise);
}

int16_t xt_slot95(int8_t atten)
{
    return cedar_rom95_meas_tone_pwr_db(&xt_phy, atten);
}

uint8_t xt_slot37(uint8_t block, uint8_t host, uint8_t reg)
{
    return cedar_rom37_chip_i2c_read_reg(&xt_phy, block, host, reg);
}

void xt_slot39(uint8_t block, uint8_t host, uint8_t reg, uint8_t data)
{
    cedar_rom39_chip_i2c_write_reg(&xt_phy, block, host, reg, data);
}
