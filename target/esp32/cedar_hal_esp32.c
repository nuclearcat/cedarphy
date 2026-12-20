/*
 * cedarphy hardware layer for the ESP32.
 *
 * Maps each cedar_hal_ function onto what the chip and its firmware
 * provide:
 *  - registers: ESP-IDF's protected read, plain volatile stores;
 *  - the internal I2C bus and four helper routines: the mask ROM,
 *    through its table of PHY function pointers;
 *  - critical sections, the crystal frequency, logging and the SAR
 *    ADC's power: the firmware's PHY support code.
 *
 * In a build that keeps the original PHY library beside this code, the
 * low-level I2C entries of the ROM table have been replaced by the
 * original's versions, which pause the channel sequencer around each
 * transfer; the thin ROM wrappers used here (entries 38, 40, 41, 42)
 * end up in those, so our I2C traffic is as safe as the original's.
 *
 * No ESP-IDF header is included; the few firmware and ROM functions
 * used are declared here with the prototypes the ESP-IDF sources give,
 * so the file also compiles outside ESP-IDF.  None of this has to be
 * placed in RAM.
 *
 * spec/hybrid_link.md "Hardware layer on the target".
 * Written from the specifications in spec/.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "cedar_hal.h"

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

/* The ROM function table: 106 function pointers, indexed by entry
 * number (spec/rom_table.md).  ROM code cannot be patched, so its PHY
 * functions call each other through this table in RAM and firmware
 * swaps in corrected versions.  The pointer is set early in the
 * original library's initialisation, before that initialisation first
 * calls any entry point of ours. */
typedef void (*cedar_rom_entry)(void);
extern cedar_rom_entry *g_phyFuns;

/* Entry numbers used here, with the ROM's public names. */
enum {
    ROM_GET_DATA_SAT          = 11,  /* rom_get_data_sat */
    ROM_SPUR_WRITE_ONE_TONE   = 24,  /* rom_spur_reg_write_one_tone */
    ROM_I2C_READ              = 38,  /* rom_i2c_readReg */
    ROM_I2C_WRITE             = 40,  /* rom_i2c_writeReg */
    ROM_I2C_READ_MASK         = 41,  /* rom_i2c_readReg_Mask */
    ROM_I2C_WRITE_MASK        = 42,  /* rom_i2c_writeReg_Mask */
    ROM_SET_CHANNEL_FREQ      = 61,  /* rom_set_channel_freq */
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
typedef uint16_t (*rom61_fn)(int8_t, uint8_t, int16_t);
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
uint32_t cedar_hal_reg_read(uint32_t addr)
{
    return esp_dport_access_reg_read(addr);
}

/* One volatile load, for the single access made through the
 * 0x6000xxxx view of the peripherals. */
uint32_t cedar_hal_reg_read_raw(uint32_t addr)
{
    return REG32(addr);
}

/* One volatile store. */
void cedar_hal_reg_write(uint32_t addr, uint32_t value)
{
    REG32(addr) = value;
}

void cedar_hal_delay_us(uint32_t us)
{
    ets_delay_us(us);
}

/* ------------------------------------------------------------------ */
/* Internal I2C: ROM-table entries 38, 40, 41, 42                      */
/* ------------------------------------------------------------------ */

uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg)
{
    return ROM_ENTRY(rom38_fn, ROM_I2C_READ)(block, host, reg);
}

void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data)
{
    ROM_ENTRY(rom40_fn, ROM_I2C_WRITE)(block, host, reg, data);
}

uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb)
{
    return ROM_ENTRY(rom41_fn, ROM_I2C_READ_MASK)(block, host, reg, msb, lsb);
}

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

int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower)
{
    return ROM_ENTRY(rom11_fn, ROM_GET_DATA_SAT)(value, upper, lower);
}

void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef)
{
    ROM_ENTRY(rom24_fn, ROM_SPUR_WRITE_ONE_TONE)(notch, coef);
}

uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset)
{
    return ROM_ENTRY(rom61_fn, ROM_SET_CHANNEL_FREQ)(channel, xtal_sel, freq_offset);
}

void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff)
{
    ROM_ENTRY(rom99_fn, ROM_TARGET_POWER_BACKOFF)(out, in, backoff);
}

/* ------------------------------------------------------------------ */
/* Firmware services                                                   */
/* ------------------------------------------------------------------ */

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

void cedar_hal_set_xpd_sar(bool on)
{
    set_xpd_sar(on);
}
