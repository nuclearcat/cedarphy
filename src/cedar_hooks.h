/*
 * Calibrations that can run outside this code.
 *
 * Every calibration the init sequence runs is implemented in this
 * code.  Each also has a hook in this file, a function the build
 * supplies: a build that keeps the original library beside this code
 * can route a hook to the original's routine; a host test supplies
 * stubs.  The portable code attaches no behaviour to a hook beyond
 * what its comment states.
 *
 * Which of the two runs is a build-time choice, one macro per
 * calibration, so that a hybrid build can hand any one of them back to
 * the original while the others stay:
 *
 *   CEDAR_USE_HOOK_SYNTH_CAL    step A6 through cedar_hook_synth_calibrate_all
 *   CEDAR_USE_HOOK_RC_FILTER    step B2's measurement through
 *                           cedar_hook_rc_filter_measure
 *   CEDAR_USE_HOOK_CAL_COMPARE  the comparison through cedar_hook_cal_compare
 *   CEDAR_USE_HOOK_CAL_EXPORT   the export through cedar_hook_cal_export
 *   CEDAR_USE_HOOK_TX_CAP       step B4 through cedar_hook_tx_cap_tune
 *   CEDAR_USE_HOOK_SUPPLY_REF   step B5 through cedar_hook_supply_temp_ref
 *   CEDAR_USE_HOOK_TX_POWER     step B6's calibration through
 *                               cedar_hook_tx_power_cal
 *   CEDAR_USE_HOOK_TX_DC        step B3 through cedar_hook_tx_dc_cal
 *   CEDAR_USE_HOOK_TX_IQ        step B7 through cedar_hook_tx_iq_cal
 *   CEDAR_USE_HOOK_BT_TX_DC     the first calibration of step B10
 *                               through cedar_hook_bt_tx_dc_cal
 *   CEDAR_USE_HOOK_BT_TX_IQ     the second through cedar_hook_bt_tx_iq_cal
 *   CEDAR_USE_HOOK_BT_TX_POWER  the third through
 *                               cedar_hook_bt_tx_power_cal
 *   CEDAR_USE_HOOK_RX_DC        both RX DC calibrations of step B12
 *                               through cedar_hook_rx_dc_cal; the RX IQ
 *                               calibration then runs inside the hook
 *   CEDAR_USE_HOOK_RX_IQ        the RX IQ calibration inside our Wi-Fi
 *                               RX DC calibration through
 *                               cedar_hook_rx_iq_cal
 *
 * With none defined all of these run in this code.  The cedar_cal_run_...
 * macros at the end of this file are what the init sequence calls.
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
 * set the flag.  Called only while the flag is clear.  The caller
 * sets the filters up from the codes afterwards; a hook that does so
 * too only repeats those writes. */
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
 * (RX IQ) itself.  n_total and codes are not used by the calibration. */
void cedar_hook_rx_dc_cal(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                          uint8_t n_total, const uint16_t *codes,
                          uint8_t n_rf);

/* Inside the Wi-Fi RX DC calibration, flag bit 10: the RX IQ
 * calibration into cal.rx_iq, from cal.loopback_iq.  Called only while
 * the flag is clear, with the receive chain forced on through the
 * parallel bus and the RX sample clock running; the caller sets the
 * flag.  It returns with the loopback off and both sample clocks
 * gated off, and has made no retune. */
void cedar_hook_rx_iq_cal(struct cedar_phy *phy);

/* Entry point, phase 8: count how many calibration results differ by
 * 5 or more from the reference copy taken before calibrating
 * (spec/cal_data.md section 5, the "compare" form).  ref is 196 bytes
 * laid out like the saved block. */
int cedar_hook_cal_compare(struct cedar_phy *phy, const uint8_t *ref);

/* Entry point, phase 8: write the state into the calibration data
 * (spec/cal_data.md section 4).  The frequency memory is read back
 * from the hardware. */
void cedar_hook_cal_export(struct cedar_phy *phy, uint8_t *cal_data);

/* What the init sequence runs for each. */
#ifdef CEDAR_USE_HOOK_SYNTH_CAL
#define cedar_cal_run_synth(phy)         cedar_hook_synth_calibrate_all(phy)
#else
#define cedar_cal_run_synth(phy)         cedar_synth_calibrate_all(phy)
#endif

#ifdef CEDAR_USE_HOOK_RC_FILTER
#define cedar_cal_run_rc_filter(phy)     cedar_hook_rc_filter_measure(phy)
#else
#define cedar_cal_run_rc_filter(phy)     cedar_rc_filter_measure(phy)
#endif

#ifdef CEDAR_USE_HOOK_CAL_COMPARE
#define cedar_cal_run_compare(phy, ref)  cedar_hook_cal_compare(phy, ref)
#else
#define cedar_cal_run_compare(phy, ref)  cedar_cal_data_compare(phy, ref)
#endif

#ifdef CEDAR_USE_HOOK_CAL_EXPORT
#define cedar_cal_run_export(phy, k)     cedar_hook_cal_export(phy, k)
#else
#define cedar_cal_run_export(phy, k)     cedar_cal_data_export(phy, k)
#endif

#ifdef CEDAR_USE_HOOK_TX_CAP
#define cedar_cal_run_tx_cap(phy)        cedar_hook_tx_cap_tune(phy)
#else
#define cedar_cal_run_tx_cap(phy)        cedar_tx_cap_tune(phy)
#endif

#ifdef CEDAR_USE_HOOK_SUPPLY_REF
#define cedar_cal_run_supply_ref(phy)    cedar_hook_supply_temp_ref(phy, 0)
#else
#define cedar_cal_run_supply_ref(phy)    cedar_supply_temp_ref(phy)
#endif

#ifdef CEDAR_USE_HOOK_TX_POWER
#define cedar_cal_run_tx_power(phy)      cedar_hook_tx_power_cal(phy, 1)
#else
#define cedar_cal_run_tx_power(phy)      cedar_tx_power_calibrate(phy, 1)
#endif

#ifdef CEDAR_USE_HOOK_TX_DC
#define cedar_cal_run_tx_dc(phy)         cedar_hook_tx_dc_cal(phy)
#else
#define cedar_cal_run_tx_dc(phy)         cedar_tx_dc_calibrate(phy)
#endif

#ifdef CEDAR_USE_HOOK_TX_IQ
#define cedar_cal_run_tx_iq(phy)         cedar_hook_tx_iq_cal(phy)
#else
#define cedar_cal_run_tx_iq(phy)         cedar_tx_iq_calibrate(phy)
#endif

#ifdef CEDAR_USE_HOOK_BT_TX_DC
#define cedar_cal_run_bt_tx_dc(phy)      cedar_hook_bt_tx_dc_cal(phy)
#else
#define cedar_cal_run_bt_tx_dc(phy)      cedar_bt_tx_dc_calibrate(phy)
#endif

#ifdef CEDAR_USE_HOOK_BT_TX_IQ
#define cedar_cal_run_bt_tx_iq(phy)      cedar_hook_bt_tx_iq_cal(phy)
#else
#define cedar_cal_run_bt_tx_iq(phy)      cedar_bt_tx_iq_calibrate(phy)
#endif

#ifdef CEDAR_USE_HOOK_BT_TX_POWER
#define cedar_cal_run_bt_tx_power(phy)   cedar_hook_bt_tx_power_cal(phy)
#else
#define cedar_cal_run_bt_tx_power(phy)   cedar_bt_tx_power_calibrate(phy)
#endif

#ifdef CEDAR_USE_HOOK_RX_DC
#define cedar_cal_run_rx_dc(phy, bt, rf, n_total, codes, n_rf) \
    cedar_hook_rx_dc_cal(phy, bt, rf, n_total, codes, n_rf)
#else
#define cedar_cal_run_rx_dc(phy, bt, rf, n_total, codes, n_rf) \
    cedar_rx_dc_calibrate(phy, bt, rf, n_rf)
#endif

/* Tone step 128 is the one the Wi-Fi calibrations use. */
#ifdef CEDAR_USE_HOOK_RX_IQ
#define cedar_cal_run_rx_iq(phy)         cedar_hook_rx_iq_cal(phy)
#else
#define cedar_cal_run_rx_iq(phy) \
    cedar_rx_iq_calibrate(phy, false, 128, (phy)->cal.rx_iq, false)
#endif

#endif /* CEDAR_HOOKS_H */
