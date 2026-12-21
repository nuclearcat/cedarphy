/*
 * cedarphy hardware layer for the ESP32.
 *
 * Maps each cedar_hal_ function onto what the chip and its firmware
 * provide:
 *  - registers: ESP-IDF's protected read, plain volatile stores;
 *  - the internal I2C bus and the helper routines that stay in the
 *    ROM: through the ROM's table of PHY function pointers;
 *  - critical sections, the crystal frequency, logging and the SAR
 *    ADC's power: the firmware's PHY support code.
 *
 * The file serves two builds.
 *
 * Beside the original PHY library (the hybrid build): the table
 * pointer g_phyFuns is the original's variable, and the original's
 * install routine fills the table, reached through the shim.  The
 * low-level I2C entries are then the original's versions, which pause
 * the channel sequencer around each transfer; the thin ROM wrappers
 * used here (entries 38, 40, 41, 42) end up in those.
 *
 * Without the original (CEDAR_STANDALONE defined): g_phyFuns and the
 * install belong to cedar_link_esp32.c, the table holds our entries,
 * and the same ROM wrappers end up in our entries 37 and 39.  Nothing
 * else changes: every other import below comes from ESP-IDF, the RTC
 * support library or the ROM in both builds.
 *
 * No ESP-IDF header is included; the few firmware and ROM functions
 * used are declared here with the prototypes the ESP-IDF sources give,
 * so the file also compiles outside ESP-IDF.
 *
 * Everything except the log output is marked for RAM (cedar_place.h):
 * these functions are what RAM-resident PHY code ends in.  Of what
 * they call, the protected register read, the interrupt lock, the
 * temperature read and the ROM are RAM-safe; set_xpd_sar is flash
 * code of the firmware, as it is for the reference library.
 *
 * spec/hybrid_link.md "Hardware layer on the target",
 * spec/standalone.md sections 1.5, 4 and 5.
 * Written from the specifications in spec/.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "cedar_hal.h"
#include "cedar_place.h"

/* ------------------------------------------------------------------ */
/* Imports (spec/interface.md section 3)                               */
/* ------------------------------------------------------------------ */

/* Register read that is safe against the dual-core bus erratum. */
uint32_t esp_dport_access_reg_read(uint32_t reg);
/* ROM busy-wait. */
void ets_delay_us(uint32_t us);
/* The PHY's interrupt lock; enter returns the state to restore. */
uint32_t phy_enter_critical(void);
void phy_exit_critical(uint32_t level);
/* printf-style log output of the PHY support code. */
int phy_printf(const char *format, ...);
/* ESP-IDF declares the result as an enumeration whose values are the
 * crystal frequency in MHz; the spec has it declared as int, which
 * has the same size and calling convention on this target. */
int rtc_get_xtal(void);
/* SAR ADC power for the TX power detector.  ESP-IDF's esp_phy
 * component supplies it and counts references, because the
 * application's ADC driver shares the same power control. */
void set_xpd_sar(bool en);
/* The temperature sensor read of the RTC support library (the
 * spelling is the library's).  The sensor code is 8 bits; the original
 * uses the whole result register, hence the 32-bit result here. */
uint32_t temprature_sens_read(void);

/* The ROM function table: 106 function pointers, indexed by entry
 * number (spec/rom_table.md).  ROM code cannot be patched, so its PHY
 * functions call each other through this table in RAM and firmware
 * swaps in corrected versions.  The pointer is the original library's
 * variable or, without that library, cedar_link_esp32.c's; either way
 * it is set early in the initialisation, before any entry is used
 * here. */
typedef void (*cedar_rom_entry)(void);
extern cedar_rom_entry *g_phyFuns;

/* Entry numbers used here, with the ROM's public names. */
enum {
    ROM_SET_LOOPBACK_GAIN     = 8,   /* rom_set_loopback_gain */
    ROM_LOOPBACK_MODE_EN      = 10,  /* rom_loopback_mode_en */
    ROM_GET_DATA_SAT          = 11,  /* rom_get_data_sat */
    ROM_START_TX_TONE_STEP    = 17,  /* rom_start_tx_tone_step */
    ROM_STOP_TX_TONE          = 19,  /* rom_stop_tx_tone */
    ROM_SPUR_WRITE_ONE_TONE   = 24,  /* rom_spur_reg_write_one_tone */
    ROM_NOISE_FLOOR_AUTO_SET  = 30,  /* rom_noise_floor_auto_set */
    ROM_I2C_READ              = 38,  /* rom_i2c_readReg */
    ROM_I2C_WRITE             = 40,  /* rom_i2c_writeReg */
    ROM_I2C_READ_MASK         = 41,  /* rom_i2c_readReg_Mask */
    ROM_I2C_WRITE_MASK        = 42,  /* rom_i2c_writeReg_Mask */
    ROM_PBUS_RD               = 47,  /* rom_pbus_rd */
    ROM_PBUS_WORKMODE         = 49,  /* rom_pbus_workmode */
    ROM_PBUS_SET_RXGAIN       = 50,  /* rom_pbus_set_rxgain */
    ROM_PBUS_XPD_RX_OFF       = 51,  /* rom_pbus_xpd_rx_off */
    ROM_PBUS_XPD_RX_ON        = 52,  /* rom_pbus_xpd_rx_on */
    ROM_PBUS_XPD_TX_OFF       = 53,  /* rom_pbus_xpd_tx_off */
    ROM_PBUS_SET_DCO          = 55,  /* rom_pbus_set_dco */
    ROM_WRITE_RFPLL_SDM       = 58,  /* rom_write_rfpll_sdm */
    ROM_SET_CHANNEL_FREQ      = 61,  /* rom_set_channel_freq */
    ROM_PHY_FREQ_CORRECT      = 62,  /* rom_phy_freq_correct */
    ROM_SET_RF_FREQ_OFFSET    = 63,  /* rom_set_rf_freq_offset */
    ROM_TXDC_CAL_INIT         = 69,  /* rom_txdc_cal_init */
    ROM_TXIQ_SET_REG          = 74,  /* rom_txiq_set_reg */
    ROM_TXTONE_LINEAR_PWR     = 77,  /* rom_txtone_linear_pwr */
    ROM_ABS_TEMP              = 80,  /* rom_abs_temp */
    ROM_GET_RFCAL_RXIQ_DATA   = 89,  /* rom_get_rfcal_rxiq_data */
    ROM_GET_POWER_DB          = 94,  /* rom_get_power_db */
    ROM_TARGET_POWER_BACKOFF  = 99,  /* rom_target_power_add_backoff */
};

/* Signatures of those entries, from spec/rom_table.md. */
typedef int32_t (*rom11_fn)(int32_t, int32_t, int32_t);
typedef void (*rom24_fn)(uint8_t, int);
typedef uint8_t (*rom38_fn)(uint8_t, uint8_t, uint8_t);
typedef void (*rom40_fn)(uint8_t, uint8_t, uint8_t, uint8_t);
typedef uint8_t (*rom41_fn)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
typedef void (*rom42_fn)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t,
                         uint8_t);
typedef void (*rom_void_fn)(void);            /* 30, 49, 51, 53 */
typedef uint16_t (*rom47_fn)(uint8_t, uint8_t);
/* The ROM declares the two enables of entry 17 as flags but puts their
 * low eight bits into the register unmasked; they are handed on as
 * bytes so that a caller of entry 18 gets what the ROM would do. */
typedef void (*rom17_fn)(uint8_t, int16_t, uint8_t, uint8_t, int16_t,
                         uint8_t);
typedef void (*rom19_fn)(int);
typedef void (*rom52_fn)(uint16_t);
typedef void (*rom55_fn)(uint16_t *);
typedef void (*rom10_fn)(bool);
typedef void (*rom69_fn)(uint16_t *, uint16_t, uint16_t, bool);
typedef int8_t (*rom74_fn)(int8_t, bool);
typedef int16_t (*rom77_fn)(bool);
typedef int32_t (*rom80_fn)(int32_t);
typedef int16_t (*rom94_fn)(uint16_t);
typedef void (*rom8_fn)(uint16_t, uint16_t, uint16_t);
typedef void (*rom50_fn)(uint32_t);
typedef uint16_t (*rom89_fn)(int16_t, uint8_t, bool);
typedef void (*rom58_fn)(uint8_t *);
typedef uint16_t (*rom61_fn)(int8_t, uint8_t, int16_t);
typedef void (*rom62_fn)(bool, int16_t);
typedef void (*rom63_fn)(uint8_t, uint16_t, int16_t);
typedef void (*rom99_fn)(uint8_t *, uint8_t *, int16_t);

/* Entry n of the table, as a function of type t.  The table is read
 * at every call, so a replacement installed later is picked up. */
#define ROM_ENTRY(t, n) ((t)g_phyFuns[n])

/* A peripheral register as an lvalue.  Addresses are 32-bit; going
 * through uintptr_t keeps the cast clean on any host. */
#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/* ------------------------------------------------------------------ */
/* Registers and time                                                  */
/* ------------------------------------------------------------------ */

/* Every ordinary register read goes through the protected read. */
CEDAR_RAM_ALWAYS
uint32_t cedar_hal_reg_read(uint32_t addr)
{
    return esp_dport_access_reg_read(addr);
}

/* One volatile load, for the single access made through the
 * 0x6000xxxx view of the peripherals. */
CEDAR_RAM_ALWAYS
uint32_t cedar_hal_reg_read_raw(uint32_t addr)
{
    return REG32(addr);
}

/* One volatile store. */
CEDAR_RAM_ALWAYS
void cedar_hal_reg_write(uint32_t addr, uint32_t value)
{
    REG32(addr) = value;
}

CEDAR_RAM_ALWAYS
void cedar_hal_delay_us(uint32_t us)
{
    ets_delay_us(us);
}

/* ------------------------------------------------------------------ */
/* Internal I2C: ROM-table entries 38, 40, 41, 42                      */
/* ------------------------------------------------------------------ */

CEDAR_RAM_ALWAYS
uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg)
{
    return ROM_ENTRY(rom38_fn, ROM_I2C_READ)(block, host, reg);
}

CEDAR_RAM_ALWAYS
void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data)
{
    ROM_ENTRY(rom40_fn, ROM_I2C_WRITE)(block, host, reg, data);
}

CEDAR_RAM_ALWAYS
uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb)
{
    return ROM_ENTRY(rom41_fn, ROM_I2C_READ_MASK)(block, host, reg, msb, lsb);
}

CEDAR_RAM_ALWAYS
void cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                              uint8_t msb, uint8_t lsb, uint8_t data)
{
    ROM_ENTRY(rom42_fn, ROM_I2C_WRITE_MASK)(block, host, reg, msb, lsb, data);
}

/* ------------------------------------------------------------------ */
/* Kept ROM entries: 11, 24, 61, 99                                    */
/* ------------------------------------------------------------------ */

/* 11 clamps a value; 24 programs one spur notch; 61 is the slow
 * tune-with-calibration used before the frequency memory is ready; 99
 * subtracts a capped backoff from the six power levels. */

CEDAR_RAM_ALWAYS
int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower)
{
    return ROM_ENTRY(rom11_fn, ROM_GET_DATA_SAT)(value, upper, lower);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef)
{
    ROM_ENTRY(rom24_fn, ROM_SPUR_WRITE_ONE_TONE)(notch, coef);
}

CEDAR_RAM_ALWAYS
uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset)
{
    return ROM_ENTRY(rom61_fn, ROM_SET_CHANNEL_FREQ)(channel, xtal_sel, freq_offset);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff)
{
    ROM_ENTRY(rom99_fn, ROM_TARGET_POWER_BACKOFF)(out, in, backoff);
}

/* ------------------------------------------------------------------ */
/* Kept ROM entries used by initialisation                             */
/* ------------------------------------------------------------------ */

/* Parallel bus: 47 reads one word back, 49 returns the bus to
 * memory-driven mode, 51 and 53 power the receive and transmit chains
 * down through forced words, 55 forces the four DC correction words.
 * Where these call entries 43 and 46 they do so through the table and
 * reach whatever is installed there. */

CEDAR_RAM_ALWAYS
uint16_t cedar_hal_rom47_pbus_rd(uint8_t bus, uint8_t word)
{
    return ROM_ENTRY(rom47_fn, ROM_PBUS_RD)(bus, word);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom49_pbus_workmode(void)
{
    ROM_ENTRY(rom_void_fn, ROM_PBUS_WORKMODE)();
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom51_pbus_xpd_rx_off(void)
{
    ROM_ENTRY(rom_void_fn, ROM_PBUS_XPD_RX_OFF)();
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom53_pbus_xpd_tx_off(void)
{
    ROM_ENTRY(rom_void_fn, ROM_PBUS_XPD_TX_OFF)();
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom52_pbus_xpd_rx_on(uint16_t bb)
{
    ROM_ENTRY(rom52_fn, ROM_PBUS_XPD_RX_ON)(bb);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom50_pbus_set_rxgain(uint32_t code)
{
    ROM_ENTRY(rom50_fn, ROM_PBUS_SET_RXGAIN)(code);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom8_set_loopback_gain(uint16_t pa, uint16_t chain_en,
                                      uint16_t bb)
{
    ROM_ENTRY(rom8_fn, ROM_SET_LOOPBACK_GAIN)(pa, chain_en, bb);
}

/* The RX I/Q measurement.  It runs the estimator through entries 81
 * and 82 of the table. */
CEDAR_RAM_ALWAYS
uint16_t cedar_hal_rom89_get_rfcal_rxiq_data(int16_t tone, uint8_t atten,
                                             bool print)
{
    return ROM_ENTRY(rom89_fn, ROM_GET_RFCAL_RXIQ_DATA)(tone, atten, print);
}

/* The test tone and the detector readings the ROM serves.  77 and 94
 * make their conversions through entry 76 of the table. */
CEDAR_RAM_ALWAYS
void cedar_hal_rom17_start_tx_tone_step(uint8_t en1, int16_t step1,
                                        uint8_t att1, uint8_t en2,
                                        int16_t step2, uint8_t att2)
{
    ROM_ENTRY(rom17_fn, ROM_START_TX_TONE_STEP)(en1, step1, att1, en2,
                                                step2, att2);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom19_stop_tx_tone(int which)
{
    ROM_ENTRY(rom19_fn, ROM_STOP_TX_TONE)(which);
}

/* What the TX DC and TX IQ calibrations take from the ROM.  69 runs
 * its searches through entry 70 of the table. */
CEDAR_RAM_ALWAYS
void cedar_hal_rom10_loopback_mode_en(bool en)
{
    ROM_ENTRY(rom10_fn, ROM_LOOPBACK_MODE_EN)(en);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom69_txdc_cal_init(uint16_t *table, uint16_t pa,
                                   uint16_t bb, bool flag)
{
    ROM_ENTRY(rom69_fn, ROM_TXDC_CAL_INIT)(table, pa, bb, flag);
}

CEDAR_RAM_ALWAYS
int8_t cedar_hal_rom74_txiq_set_reg(int8_t value, bool gain)
{
    return ROM_ENTRY(rom74_fn, ROM_TXIQ_SET_REG)(value, gain);
}

CEDAR_RAM_ALWAYS
int32_t cedar_hal_rom80_abs_temp(int32_t value)
{
    return ROM_ENTRY(rom80_fn, ROM_ABS_TEMP)(value);
}

CEDAR_RAM_ALWAYS
int16_t cedar_hal_rom77_txtone_linear_pwr(bool mean)
{
    return ROM_ENTRY(rom77_fn, ROM_TXTONE_LINEAR_PWR)(mean);
}

CEDAR_RAM_ALWAYS
int16_t cedar_hal_rom94_get_power_db(uint16_t offset)
{
    return ROM_ENTRY(rom94_fn, ROM_GET_POWER_DB)(offset);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom55_pbus_set_dco(uint16_t *words)
{
    ROM_ENTRY(rom55_fn, ROM_PBUS_SET_DCO)(words);
}

/* 58 writes the synthesiser's divider bytes; 30 switches the hardware
 * noise floor estimator on; 62 is the
 * baseband side of a crystal frequency correction; 63 sets a
 * synthesiser frequency and calibrates the VCO for it, calling entries
 * 56, 60, 58, 57 and 59 through the table. */

CEDAR_RAM_ALWAYS
void cedar_hal_rom58_write_rfpll_sdm(uint8_t *divider)
{
    ROM_ENTRY(rom58_fn, ROM_WRITE_RFPLL_SDM)(divider);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom30_noise_floor_auto_set(void)
{
    ROM_ENTRY(rom_void_fn, ROM_NOISE_FLOOR_AUTO_SET)();
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom62_phy_freq_correct(bool en, int16_t offset)
{
    ROM_ENTRY(rom62_fn, ROM_PHY_FREQ_CORRECT)(en, offset);
}

CEDAR_RAM_ALWAYS
void cedar_hal_rom63_set_rf_freq_offset(uint8_t xtal_sel, uint16_t freq_mhz,
                                        int16_t offset)
{
    ROM_ENTRY(rom63_fn, ROM_SET_RF_FREQ_OFFSET)(xtal_sel, freq_mhz, offset);
}

/* The table's replacements.  While the original library is linked in,
 * its own install routine is the one to run: it puts all 47 of the
 * original's replacements in place.  The shim that knows the
 * original's link names provides it; without one nothing is done
 * here, and the table must have been installed by other means before
 * the init code runs.
 *
 * Without the original library the install is ours and lives with
 * the state it needs, in cedar_link_esp32.c. */
#ifndef CEDAR_STANDALONE
void cedar_shim_rom_table_install(void) __attribute__((weak));

void cedar_hal_rom_table_install(void)
{
    if (cedar_shim_rom_table_install)
        cedar_shim_rom_table_install();
}
#endif

/* ------------------------------------------------------------------ */
/* Firmware services                                                   */
/* ------------------------------------------------------------------ */

CEDAR_RAM_ALWAYS
uint32_t cedar_hal_enter_critical(void)
{
    return phy_enter_critical();
}

CEDAR_RAM_ALWAYS
void cedar_hal_exit_critical(uint32_t level)
{
    phy_exit_critical(level);
}

CEDAR_RAM_ALWAYS
int cedar_hal_rtc_get_xtal(void)
{
    return rtc_get_xtal();
}

void cedar_hal_log(const char *msg)
{
    /* The format is exactly "%s": the message is data, never a
     * format string. */
    (void)phy_printf("%s", msg);
}

void cedar_hal_printf(const char *fmt, ...)
{
    /* phy_printf has no va_list form, so the line is formatted here
     * and handed over as data.  The firmware's own buffer is 80
     * bytes; a diagnostic line may be longer than that and is then
     * cut there. */
    char line[160];
    va_list args;

    va_start(args, fmt);
    (void)vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    (void)phy_printf("%s", line);
}

CEDAR_RAM_ALWAYS
void cedar_hal_set_xpd_sar(bool on)
{
    set_xpd_sar(on);
}

CEDAR_RAM_ALWAYS
uint32_t cedar_hal_temp_sens_read(void)
{
    return temprature_sens_read();
}
