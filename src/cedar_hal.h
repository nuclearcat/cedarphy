/*
 * cedarphy hardware abstraction layer.
 *
 * Everything the portable code does to the outside world goes through
 * the functions declared here.  The portable code never dereferences a
 * hardware address itself.  A target build supplies these on top of the
 * SoC and the ROM function table; a host build supplies a model.
 *
 * Specs: spec/channel_change.md "Conventions", spec/interface.md
 * section 3, spec/rom_table.md.
 */
#ifndef CEDAR_HAL_H
#define CEDAR_HAL_H

#include <stdint.h>
#include <stdbool.h>

/* Peripheral register read through esp_dport_access_reg_read(). */
uint32_t cedar_hal_reg_read(uint32_t addr);
/* Plain 32-bit load; only where a spec says "plain load". */
uint32_t cedar_hal_reg_read_raw(uint32_t addr);
/* Plain 32-bit store. */
void cedar_hal_reg_write(uint32_t addr, uint32_t value);
/* ets_delay_us(). */
void cedar_hal_delay_us(uint32_t us);

/* Internal I2C: ROM-table entries 38, 40, 41, 42. */
uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg);
void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data);
uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb);
void cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                              uint8_t msb, uint8_t lsb, uint8_t data);

/* Kept ROM-table entries, used as black boxes. */
/* Entry 11, rom_get_data_sat: (value, upper bound, lower bound). */
int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower);
/* Entry 24, rom_spur_reg_write_one_tone: (notch number 1..3, coef). */
void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef);
/* Entry 61, rom_set_channel_freq: (channel, crystal select, offset). */
uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset);
/* Entry 99, rom_target_power_add_backoff: (out[6], in[6], backoff). */
void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff);

/* phy_enter_critical() / phy_exit_critical(). */
uint32_t cedar_hal_enter_critical(void);
void cedar_hal_exit_critical(uint32_t level);

/* rtc_get_xtal(): crystal frequency in MHz. */
int cedar_hal_rtc_get_xtal(void);

/* The one error message of the channel-change path (phy_printf). */
void cedar_hal_log(const char *msg);

#endif /* CEDAR_HAL_H */
