/*
 * cedarphy HAL for the ESP32 target.
 * spec/hybrid_link.md "Hardware layer on the target".
 *
 * No ESP-IDF header is included; the few firmware and ROM functions
 * used are declared here with the prototypes the ESP-IDF sources give,
 * so the file also compiles outside ESP-IDF.
 */
#include <stdint.h>
#include "cedar_hal.h"

/* ------------------------------------------------------------------ */
/* Imports (spec/interface.md section 3)                               */
/* ------------------------------------------------------------------ */

uint32_t esp_dport_access_reg_read(uint32_t reg);
void ets_delay_us(uint32_t us);
uint32_t phy_enter_critical(void);
void phy_exit_critical(uint32_t level);
int phy_printf(const char *format, ...);
/* ESP-IDF declares the result as an enumeration whose values are the
 * crystal frequency in MHz; it is taken as int here. */
int rtc_get_xtal(void);

/* The ROM function table: 106 function pointers, indexed by entry
 * number (spec/rom_table.md).  Set by the original's initialisation
 * before any entry point of ours can run. */
typedef void (*cedar_rom_entry)(void);
extern cedar_rom_entry *g_phyFuns;

/* Signatures of the entries used, from spec/rom_table.md. */
typedef int32_t (*rom11_fn)(int32_t, int32_t, int32_t);
typedef void (*rom24_fn)(uint8_t, int);
typedef uint8_t (*rom38_fn)(uint8_t, uint8_t, uint8_t);
typedef void (*rom40_fn)(uint8_t, uint8_t, uint8_t, uint8_t);
typedef uint8_t (*rom41_fn)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
typedef void (*rom42_fn)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t,
                         uint8_t);
typedef uint16_t (*rom61_fn)(int8_t, uint8_t, int16_t);
typedef void (*rom99_fn)(uint8_t *, uint8_t *, int16_t);

/* Entry n of the table, as a function of type t. */
#define ROM_ENTRY(t, n) ((t)g_phyFuns[n])

/* A peripheral register as an lvalue.  Addresses are 32-bit; going
 * through uintptr_t keeps the cast clean on any host. */
#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/* ------------------------------------------------------------------ */
/* Registers and time                                                  */
/* ------------------------------------------------------------------ */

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

/* ------------------------------------------------------------------ */
/* Internal I2C: ROM-table entries 38, 40, 41, 42                      */
/* ------------------------------------------------------------------ */

uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg)
{
    return ROM_ENTRY(rom38_fn, 38)(block, host, reg);
}

void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data)
{
    ROM_ENTRY(rom40_fn, 40)(block, host, reg, data);
}

uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb)
{
    return ROM_ENTRY(rom41_fn, 41)(block, host, reg, msb, lsb);
}

void cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                              uint8_t msb, uint8_t lsb, uint8_t data)
{
    ROM_ENTRY(rom42_fn, 42)(block, host, reg, msb, lsb, data);
}

/* ------------------------------------------------------------------ */
/* Kept ROM entries: 11, 24, 61, 99                                    */
/* ------------------------------------------------------------------ */

int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower)
{
    return ROM_ENTRY(rom11_fn, 11)(value, upper, lower);
}

void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef)
{
    ROM_ENTRY(rom24_fn, 24)(notch, coef);
}

uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset)
{
    return ROM_ENTRY(rom61_fn, 61)(channel, xtal_sel, freq_offset);
}

void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff)
{
    ROM_ENTRY(rom99_fn, 99)(out, in, backoff);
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
    /* SPEC-GAP: spec/hybrid_link.md says the message is passed as a
     * "%s" argument but not whether the format carries anything else
     * (a line end, for instance).  The format is exactly "%s". */
    (void)phy_printf("%s", msg);
}
