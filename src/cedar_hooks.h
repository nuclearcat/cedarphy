/*
 * Work that is not specified yet.
 *
 * Initialisation from stored calibration data is implemented; the
 * calibrations themselves, and the comparison and export of their
 * results, are not.  Where the init sequence would run one of them it
 * calls a hook from this file instead.  A build that keeps the
 * original library beside this code routes each hook to the original's
 * routine; a host test supplies stubs.  The portable code attaches no
 * behaviour to a hook beyond what its comment states.
 *
 * Each hook's comment names the step of spec/init_overview.md section
 * 3 it stands for and the calibration-done flag that guards it.
 *
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_HOOKS_H
#define CEDAR_HOOKS_H

#include "cedar_phy.h"

/* Step A6, flag bit 4: calibrate the synthesiser at every frequency
 * and fill the frequency memory.  Sets the flag itself. */
void cedar_hook_synth_calibrate_all(struct cedar_phy *phy);

/* Step B2, flag bit 23: measure the RC time constant, compute the six
 * filter capacitor codes (cal.rc_raw, filter_cap, bt_filter_cap) and
 * set the flag.  Called only while the flag is clear. */
void cedar_hook_rc_filter_measure(struct cedar_phy *phy);

/* Step B3, flag bit 19: TX DC calibration for the five baseband gain
 * settings into cal.tx_dc (ROM-table entry 69 with four arguments:
 * the table, the current PA code, the current baseband gain, and 0).
 * Called only while the flag is clear; the caller sets the flag. */
void cedar_hook_tx_dc_cal(struct cedar_phy *phy);

/* Steps B4, B5, B7; flag bits 18, 22, 14: TX capacitor tuning, supply
 * and temperature reference, TX IQ calibration.  Always called; each
 * must return at once, touching nothing, when its flag is set, and
 * otherwise sets it. */
void cedar_hook_tx_cap_tune(struct cedar_phy *phy);
void cedar_hook_supply_temp_ref(struct cedar_phy *phy, int arg);
void cedar_hook_tx_iq_cal(struct cedar_phy *phy);

/* Step B6, flag bit 20: TX power calibration.  Called only while the
 * flag is clear, with the argument the init sequence passes (1). */
void cedar_hook_tx_power_cal(struct cedar_phy *phy, int arg);

/* Step B10, flag bits 12, 11, 15: Bluetooth TX DC, IQ and power
 * calibration.  The first two are called only while their flag is
 * clear; the power calibration is always called and returns at once
 * when bit 15 is set. */
void cedar_hook_bt_tx_dc_cal(struct cedar_phy *phy);
void cedar_hook_bt_tx_iq_cal(struct cedar_phy *phy);
void cedar_hook_bt_tx_power_cal(struct cedar_phy *phy);

/* Step B12, flag bits 8 (Bluetooth) and 17 (Wi-Fi, which contains the
 * RX IQ step): RX DC calibration over a generated gain table.  rf: the
 * list of RF gain settings; n_total: number of table entries; codes:
 * the table; n_rf: number of RF settings.  Called only while the flag
 * is clear; the caller sets the flag.  The Wi-Fi run sets flag bit 10
 * (RX IQ) itself. */
void cedar_hook_rx_dc_cal(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                          uint8_t n_total, const uint16_t *codes,
                          uint8_t n_rf);

/* Entry point, phase 8: count how many calibration results differ by
 * 5 or more from the reference copy taken before calibrating
 * (spec/cal_data.md section 5, the "compare" form).  ref is 196 bytes
 * laid out like the saved block. */
int cedar_hook_cal_compare(struct cedar_phy *phy, const uint8_t *ref);

/* Entry point, phase 8: write the state into the calibration data
 * (spec/cal_data.md section 4).  The frequency memory is read back
 * from the hardware. */
void cedar_hook_cal_export(struct cedar_phy *phy, uint8_t *cal_data);

#endif /* CEDAR_HOOKS_H */
