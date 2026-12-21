/*
 * cedarphy hardware abstraction layer.
 *
 * Everything the portable code does to the outside world goes through
 * the functions declared here; it never dereferences a hardware address
 * itself.  That keeps the radio logic testable on a host: a model of
 * the registers can stand in for the chip and record every access in
 * order.  On the target these map onto the SoC, the firmware and the
 * mask ROM (target/esp32/cedar_hal_esp32.c).
 *
 * Three kinds of service are needed:
 *  - memory-mapped registers and a microsecond delay;
 *  - the internal I2C bus on which the analogue blocks sit, reached
 *    through accessors that live in the ROM;
 *  - a handful of ROM routines that are kept and used as they are.
 * The ROM exposes its PHY code through a table of function pointers;
 * "entry N" below is index N of that table (spec/rom_table.md).
 *
 * Specs: spec/channel_change.md "Conventions", spec/interface.md
 * section 3, spec/rom_table.md, spec/hybrid_link.md.
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_HAL_H
#define CEDAR_HAL_H

#include <stdint.h>
#include <stdbool.h>

/*
 * Read a peripheral register.  On the target this is ESP-IDF's
 * esp_dport_access_reg_read(): on dual-core chip revisions a plain
 * load of these registers can return wrong data when the other core is
 * on the bus at the same moment.
 */
uint32_t cedar_hal_reg_read(uint32_t addr);
/*
 * Plain 32-bit load with no protection.  Used for the single access
 * made through the 0x6000xxxx view of the peripherals, which appears
 * not to need the workaround.
 */
uint32_t cedar_hal_reg_read_raw(uint32_t addr);
/* Plain 32-bit store. */
void cedar_hal_reg_write(uint32_t addr, uint32_t value);
/* Busy-wait for the given number of microseconds (ets_delay_us). */
void cedar_hal_delay_us(uint32_t us);

/*
 * Internal I2C.  A register of an analogue block is addressed by
 * (block, host, reg); the masked forms read or replace bits msb..lsb of
 * it.  These are ROM-table entries 38, 40, 41 and 42.  A masked write
 * is a read-modify-write on the bus.
 */
uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg);
void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data);
uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb);
void cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                              uint8_t msb, uint8_t lsb, uint8_t data);

/* ROM routines kept and called as they are. */

/* Entry 11, rom_get_data_sat: clamp value to lower..upper.  Note the
 * argument order: upper bound before lower. */
int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower);
/*
 * Entry 24, rom_spur_reg_write_one_tone: program spur notch number
 * 1..3 at the given offset from the carrier.  coef is the offset as a
 * signed fraction of 40 MHz scaled by 4096 (so 32 units are one OFDM
 * subcarrier, 312.5 kHz).
 */
void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef);
/*
 * Entry 61, rom_set_channel_freq: tune to a channel the slow way,
 * calibrating the VCO on the spot.  Needed before the frequency memory
 * has been filled.  Arguments are the channel number, the crystal
 * select (0 = 40, 1 = 26, 2 = 24 MHz) and the frequency offset;
 * returns the centre frequency in MHz.
 */
uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset);
/*
 * Entry 99, rom_target_power_add_backoff: out[k] = in[k] - min(backoff,
 * 24) for the six power levels, in 0.25 dBm (so the backoff is capped
 * at 6 dB).
 */
void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff);

/*
 * Parallel bus helpers that stay in the ROM.  Each is a short sequence
 * of calls, through the ROM table, of entry 46 (force one word), 43
 * (forced mode) or 44/45 (where a word reads back); those entries are
 * replaced, by cedar_rom46_pbus_force_test() and so on, so the
 * register traffic is the portable code's either way.
 *
 * Entry 47 (rom_pbus_rd): read back word (bus, word), 9 bits.
 * Entry 49 (rom_pbus_workmode): back to memory-driven mode.
 * Entry 51 (rom_pbus_xpd_rx_off): receive chain words to "off".
 * Entry 53 (rom_pbus_xpd_tx_off): transmit chain words to "off".
 * Entry 55 (rom_pbus_set_dco): force the four DC correction words.
 * Entry 50 (rom_pbus_set_rxgain): force an RX gain code: the baseband
 * gain word from bits [8:0] rearranged, and the RF gain bits [14:10]
 * into the chain-enable word, which it reads back first (entry 47).
 * Entry 8 (rom_set_loopback_gain): the five words of a TX-to-RX
 * loopback measurement: transmit driver on, the PA code, the
 * chain-enable word, the second enable word 0x1f9, the baseband gain
 * word.
 */
uint16_t cedar_hal_rom47_pbus_rd(uint8_t bus, uint8_t word);
void cedar_hal_rom49_pbus_workmode(void);
void cedar_hal_rom51_pbus_xpd_rx_off(void);
void cedar_hal_rom53_pbus_xpd_tx_off(void);
void cedar_hal_rom55_pbus_set_dco(uint16_t *words);
void cedar_hal_rom50_pbus_set_rxgain(uint32_t code);
void cedar_hal_rom8_set_loopback_gain(uint16_t pa, uint16_t chain_en,
                                      uint16_t bb);

/*
 * More routines that stay in the ROM.
 *
 * Entry 30 (rom_noise_floor_auto_set): switch the hardware's noise
 * floor estimator on and arm its first measurement.  Four register
 * updates, made with plain loads through the 0x6001xxxx view.
 *
 * Entry 58 (rom_write_rfpll_sdm): write three divider bytes to the
 * synthesiser's divider block, five I2C writes in all.
 *
 * Entry 62 (rom_phy_freq_correct): baseband side of a crystal
 * frequency correction; offset in 1/1024 MHz.  Eight register updates
 * with plain loads.
 *
 * Entry 63 (rom_set_rf_freq_offset): set a synthesiser frequency in
 * MHz and calibrate the VCO for it.  It calls, through the ROM table,
 * entries 56, 60, 57 and 59, which are replaced (cedar_rom56_... and
 * so on), and entry 58, which writes the divider bytes over I2C.
 */
void cedar_hal_rom58_write_rfpll_sdm(uint8_t *divider);

/*
 * The baseband test tone and the detector readings built on it, as far
 * as the ROM serves them.
 *
 * Entry 17 (rom_start_tx_tone_step): set up both tone generators; for
 * each an enable, a frequency step and an attenuation in 0.25 dB.  An
 * enable is 0 or 1 in every use of ours; the ROM puts its low eight
 * bits into the register as they are, which is why it is a byte here.
 * Entry 19 (rom_stop_tx_tone): switch one tone off; 1 is the first.
 * Entry 52 (rom_pbus_xpd_rx_on): force the receive chain words on,
 * with the given baseband setting, and clear the transmit words.
 * Entry 77 (rom_txtone_linear_pwr): four detector conversions (each
 * through entry 76 of the table), summed in 16 bits; the ratio of
 * signal to reference times 1024, or the mean sample when asked.
 * Entry 94 (rom_get_power_db): one conversion (entry 76); the offset
 * plus the logarithmic ratio of signal to reference, 1/16 dB.
 */
/*
 * Entry 10 (rom_loopback_mode_en): close or open the on-chip path from
 * the transmitter output back into the receiver, and with it switch
 * both sample clocks on or off.
 * Entry 69 (rom_txdc_cal_init): the whole Wi-Fi TX DC calibration:
 * the DC search (entry 70 of the table) at each
 * of the five baseband gains, twenty words into table.  flag selects
 * the Bluetooth transmit path.
 * Entry 74 (rom_txiq_set_reg): clamp a TX I/Q correction to its field
 * (gain: 15, phase: 31) and write it; returns the clamped value.
 * Entry 80 (rom_abs_temp): absolute value.
 * Entry 89 (rom_get_rfcal_rxiq_data): one RX I/Q correction word, gain
 * term in [10:6] and phase term in [5:0].  With the test tone at the
 * given step and attenuation it measures the mismatch and corrects it,
 * twice per measurement, and repeats the measurement until two in a
 * row agree within 1, four times at most.  It works through entries
 * 85 to 88 of the ROM, the tone entries 17 and 19, and entries 81 and
 * 82 of the table, the estimator, which are replaced.  It leaves the
 * RX I/Q correction fields at the last measurement.
 */
void cedar_hal_rom10_loopback_mode_en(bool en);
void cedar_hal_rom69_txdc_cal_init(uint16_t *table, uint16_t pa,
                                   uint16_t bb, bool flag);
int8_t cedar_hal_rom74_txiq_set_reg(int8_t value, bool gain);
int32_t cedar_hal_rom80_abs_temp(int32_t value);
uint16_t cedar_hal_rom89_get_rfcal_rxiq_data(int16_t tone, uint8_t atten,
                                             bool print);

void cedar_hal_rom17_start_tx_tone_step(uint8_t en1, int16_t step1,
                                        uint8_t att1, uint8_t en2,
                                        int16_t step2, uint8_t att2);
void cedar_hal_rom19_stop_tx_tone(int which);
void cedar_hal_rom52_pbus_xpd_rx_on(uint16_t bb);
int16_t cedar_hal_rom77_txtone_linear_pwr(bool mean);
int16_t cedar_hal_rom94_get_power_db(uint16_t offset);
void cedar_hal_rom30_noise_floor_auto_set(void);
void cedar_hal_rom62_phy_freq_correct(bool en, int16_t offset);
void cedar_hal_rom63_set_rf_freq_offset(uint8_t xtal_sel, uint16_t freq_mhz,
                                        int16_t offset);

/*
 * Put the replacements of ROM-table entries into the table and make
 * the table pointer valid (spec/rom_table.md).  After this, ROM code
 * that calls a replaced entry reaches the replacement.  How the
 * replacements, which need the state, are bound to table slots with
 * the ROM's signatures is the target's business.
 */
void cedar_hal_rom_table_install(void);

/*
 * Interrupt lock around multi-step register sequences
 * (phy_enter_critical / phy_exit_critical).  The value returned by
 * enter is handed back to exit.
 */
uint32_t cedar_hal_enter_critical(void);
void cedar_hal_exit_critical(uint32_t level);

/* Crystal frequency in MHz (rtc_get_xtal). */
int cedar_hal_rtc_get_xtal(void);

/* The one error message of the channel-change path (phy_printf). */
void cedar_hal_log(const char *msg);

/* Formatted diagnostic output (the firmware's phy_printf).  Only the
 * conversions %d, %x and %s are used. */
void cedar_hal_printf(const char *fmt, ...);

/* Power the SAR ADC up for the TX power detector, or release it (the
 * firmware's set_xpd_sar).  The ADC's power control is shared with
 * the application's ADC driver, so the firmware arbitrates; a
 * firmware without such a function writes 3 (on) or 0 to
 * SENS_SAR_MEAS_WAIT2_REG [19:18] instead. */
void cedar_hal_set_xpd_sar(bool on);

/* The firmware's temperature sensor read (temprature_sens_read of the
 * RTC support library).  The code is expected in 0..255; the whole
 * result is handed on. */
uint32_t cedar_hal_temp_sens_read(void);

#endif /* CEDAR_HAL_H */
