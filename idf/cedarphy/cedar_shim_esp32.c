/*
 * Hybrid shim for the ESP32: where the original library keeps the state
 * that spec/state.md describes, and the routines of the original that
 * the hybrid build still runs.
 *
 * This is the only file that names the original's variables and
 * functions. The names are link names of the pinned library build
 * (ref/esp32/libphy.a.sha256). Variables are used for nothing but
 * taking addresses, and are declared as byte arrays: the layout is in
 * spec/state.md, not here. Functions are called and nothing else: each
 * cedar_shim_ function below is one call, with the arguments
 * spec/hybrid_link.md "Entry points taken over in M3" gives.
 *
 * Every function named here is a global symbol of the original; the
 * one file-local symbol is the variable marked below.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cedar_hybrid.h"
#include "cedar_shim.h"

#define ORIG(name) extern uint8_t name[]

ORIG(chip7_sleep_params);
ORIG(chip7_phy_init_ctrl);
ORIG(phy_rxrf_dc);
ORIG(phy_rxbb_dc);
ORIG(wifi_bbgain_max);
ORIG(rfbb_gain_swp);            /* file-local in the original; made global at build time */
ORIG(chan14_mic_most_power);
ORIG(phy_in_most_power_bk);
ORIG(phy_in_most_power);
ORIG(tx_rf_ana_gain);
ORIG(corr_cca_thr);
ORIG(lr_enable);
ORIG(chan14_mic_en);
ORIG(re_entry);
ORIG(force_hw_set_freq_flag);
ORIG(phy_init_flag);
ORIG(phy_set_most_tpw_index);
ORIG(target_power_backoff_qdb);
ORIG(phy_set_most_tpw_flag);
ORIG(phy_set_most_tpw_disbg);
ORIG(set_most_tpw);
ORIG(force_tx_gain_en);
ORIG(phy_dis_pwdet_one);
ORIG(phy_in_vdd33_offset);
ORIG(phy_chan_pwr_index);
ORIG(phy_chan_gain_table);
ORIG(phy_chan_target_power);
ORIG(rfpll_offset_delta);
ORIG(phy_sw_set_chan_en);
ORIG(phy_force_wifi_chan_en);
ORIG(phy_freq_wifi_only);
ORIG(phy_freq_offset);
ORIG(bt_wifi_chan_data);
ORIG(freq_i2c_addr);
ORIG(init_wifi_disable);
ORIG(phy_meas_noise_floor);
ORIG(sw_scan_mode);
ORIG(phy_version_str);
ORIG(phy_wifi_pll_track_en);
ORIG(pwrdet_offset);
ORIG(phy_pwdet_onetime_flag);
ORIG(phy_tx_pwr_correct_old);
ORIG(phy_tx_pwr_error_old);
ORIG(phy_tx_pwr_error);
ORIG(tx_pwctrl_track_num);
ORIG(phy_tx_power_out);
ORIG(btpwr_tsen_init);
ORIG(bt_tx_pa_gain);
ORIG(dreg_1p2_set);
ORIG(bt_dig_gain_force);
ORIG(btpwr_atten_offset);
ORIG(btpwr_tsen_old);
ORIG(wifi_txband_ht40);
ORIG(wifi_txband);
ORIG(rfcal_bb_atten_init);
ORIG(phy_bt_power_track_en);

const struct cedar_orig_map *cedar_shim_orig_map(void)
{
    static const struct cedar_orig_map map = {
        .cal_block = chip7_sleep_params,
        .board_block = chip7_phy_init_ctrl,
        .rf_dc = phy_rxrf_dc,
        .bb_dc = phy_rxbb_dc,
        .rx_bb_entries = wifi_bbgain_max,
        .rx_top_rf_gain = rfbb_gain_swp,
        .ch14_max_power = chan14_mic_most_power,
        .normal_max_power = phy_in_most_power_bk,
        .max_power = phy_in_most_power,
        .cur_gain = tx_rf_ana_gain,
        .cca_correction = corr_cca_thr,
        .long_range = lr_enable,
        .ch14_filter_en = chan14_mic_en,
        .reentry = re_entry,
        .keep_hw_switch_off = force_hw_set_freq_flag,
        .initialised = phy_init_flag,
        .floor_level = phy_set_most_tpw_index,
        .user_backoff = target_power_backoff_qdb,
        .limit_changed = phy_set_most_tpw_flag,
        .tracking_disabled = phy_set_most_tpw_disbg,
        .effective_max_power = set_most_tpw,
        .gain_forced = force_tx_gain_en,
        .skip_power_detect = phy_dis_pwdet_one,
        .vdd_offset = phy_in_vdd33_offset,
        .class_level = phy_chan_pwr_index,
        .slot_gain = phy_chan_gain_table,
        .class_power = phy_chan_target_power,
        .freq_corr_applied = rfpll_offset_delta,
        .sw_retune_active = phy_sw_set_chan_en,
        .hold_wifi_channel = phy_force_wifi_chan_en,
        .wifi_channels_only = phy_freq_wifi_only,
        .freq_offset = phy_freq_offset,
        .chan_data = bt_wifi_chan_data,
        .chan_src_map = freq_i2c_addr,
        .init_option = init_wifi_disable,
        .last_noise_meas = phy_meas_noise_floor,
        .alt_noise_mapping = sw_scan_mode,
        .version_str = phy_version_str,
        .synth_track_enabled = phy_wifi_pll_track_en,
        .pwdet_offset = pwrdet_offset,
        .pwdet_armed = phy_pwdet_onetime_flag,
        .track_last_step = phy_tx_pwr_correct_old,
        .track_last_step_err = phy_tx_pwr_error_old,
        .track_err = phy_tx_pwr_error,
        .track_passes = tx_pwctrl_track_num,
        .track_meas_power = phy_tx_power_out,
        .ref_temp_code = btpwr_tsen_init,
        .bt_pa_code = bt_tx_pa_gain,
        .bias_value = dreg_1p2_set,
        .bt_gain_forced = bt_dig_gain_force,
        .bt_atten_offset = btpwr_atten_offset,
        .temp_code_at_init = btpwr_tsen_old,
        .tx_corner_40 = wifi_txband_ht40,
        .tx_corner_20 = wifi_txband,
        .tone_atten_start = rfcal_bb_atten_init,
        .bt_power_track_en = phy_bt_power_track_en,
    };
    return &map;
}

/* ------------------------------------------------------------------ */
/* Routines of the original that the hybrid build runs                 */
/* (spec/hybrid_link.md "Entry points taken over in M3")               */
/* ------------------------------------------------------------------ */

/* What the target layer calls. The same declarations belong in the
 * target layer's own header; they are repeated here so that this file
 * does not depend on that. */
void cedar_shim_rom_table_install(void);
void cedar_shim_synth_calibrate_all(void);
void cedar_shim_rc_filter(void);
void cedar_shim_tx_dc_cal(void);
void cedar_shim_tx_cap_tune(void);
void cedar_shim_supply_temp_ref(int arg);
void cedar_shim_tx_iq_cal(void);
void cedar_shim_tx_power_cal(int arg);
void cedar_shim_bt_tx_dc_cal(void);
void cedar_shim_bt_tx_iq_cal(void);
void cedar_shim_bt_tx_power_cal(void);
void cedar_shim_rx_dc_cal(bool bt, const uint8_t *rf, uint8_t n_rf);
void cedar_shim_rx_iq_cal(void);
int cedar_shim_cal_compare(const uint8_t *ref);
void cedar_shim_cal_export(uint8_t *cal_data);

/* The original's routines, all global symbols of the library. */
void phy_get_romfunc_addr(void);
void get_rf_freq_init(void);
void rc_cal(void);
void tx_cap_init(void);
void txpwr_offset(int16_t arg);
void txiq_cal_init(void);
void tx_pwctrl_init(uint8_t arg);
void bt_txdc_cal(void);
void bt_txiq_cal(void);
void bt_tx_pwctrl_init(void);
void set_rx_gain_testchip_70(bool bt, uint32_t *flags, uint8_t *rf,
                             uint8_t n_table, uint32_t *table, uint8_t n_rf);
void set_rx_gain_cal_iq(bool bt, int16_t tone, uint16_t *out, bool print);
uint16_t phy_rfcal_data_check_value(uint8_t *cal_data, void *ref, bool compare);
void rf_cal_data_backup(uint8_t *cal_data);

/* The ROM function table (spec/rom_table.md); a public name. */
extern void (**g_phyFuns)(void);

/* Fetch the ROM table and put the original's replacements in it. */
void cedar_shim_rom_table_install(void)
{
    phy_get_romfunc_addr();
}

/* Step A6. Returns at once when flag bit 4 is set. */
void cedar_shim_synth_calibrate_all(void)
{
    get_rf_freq_init();
}

/* Step B2, the whole of it: the measurement unless flag bit 23 is set,
 * then the filter set-up from the codes. */
void cedar_shim_rc_filter(void)
{
    rc_cal();
}

/* Step B3: ROM-table entry 69 on the original's TX DC table (saved
 * block offset 12) with its current PA code and baseband gain. */
void cedar_shim_tx_dc_cal(void)
{
    typedef void (*entry69_fn)(uint8_t *table, uint16_t pa_code,
                               uint16_t bb_gain, int zero);
    uint16_t pa_code = (uint16_t)(tx_rf_ana_gain[0] | tx_rf_ana_gain[1] << 8);
    uint16_t bb_gain = (uint16_t)(tx_rf_ana_gain[2] | tx_rf_ana_gain[3] << 8);

    ((entry69_fn)g_phyFuns[69])(chip7_sleep_params + 12, pa_code, bb_gain, 0);
}

/* Step B4. Returns at once when flag bit 18 is set. */
void cedar_shim_tx_cap_tune(void)
{
    tx_cap_init();
}

/* Step B5. Returns at once when flag bit 22 is set. */
void cedar_shim_supply_temp_ref(int arg)
{
    txpwr_offset((int16_t)arg);
}

/* Step B7. Returns at once when flag bit 14 is set. */
void cedar_shim_tx_iq_cal(void)
{
    txiq_cal_init();
}

/* Step B6, the whole of it: the calibration unless flag bit 20 is set,
 * otherwise the saved gain pair becomes the current one. */
void cedar_shim_tx_power_cal(int arg)
{
    tx_pwctrl_init((uint8_t)arg);
}

/* Step B10, its three calibrations. Each returns at once when its flag
 * bit (12, 11, 15) is set. */
void cedar_shim_bt_tx_dc_cal(void)
{
    bt_txdc_cal();
}

void cedar_shim_bt_tx_iq_cal(void)
{
    bt_txiq_cal();
}

void cedar_shim_bt_tx_power_cal(void)
{
    bt_tx_pwctrl_init();
}

/* Step B12, one RX DC calibration run. The original takes six
 * arguments and uses three: the mode, the list of RF gain settings and
 * its length. The second is given as the original's own caller gives
 * it (the address of the flags word); the table and its length are not
 * looked at. */
void cedar_shim_rx_dc_cal(bool bt, const uint8_t *rf, uint8_t n_rf)
{
    set_rx_gain_testchip_70(bt, (uint32_t *)(void *)chip7_sleep_params,
                            (uint8_t *)rf, 0, NULL, n_rf);
}

/* The RX IQ calibration inside the Wi-Fi run of step B12
 * (spec/cal_rx.md 5.3): four words into the original's saved block at
 * offset 56, Wi-Fi mode, tone step 128, no prints. It neither tests
 * nor sets flag bit 10; the caller does. */
void cedar_shim_rx_iq_cal(void)
{
    set_rx_gain_cal_iq(false, 128,
                       (uint16_t *)(void *)(chip7_sleep_params + 56), false);
}

/* Phase 8: how many results in the original's saved block differ by 5
 * or more from the 196-byte reference copy. The calibration data
 * argument is not used in this form. */
int cedar_shim_cal_compare(const uint8_t *ref)
{
    return phy_rfcal_data_check_value(NULL, (void *)ref, true);
}

/* Phase 8: write the original's state and the frequency memory into
 * the calibration data. */
void cedar_shim_cal_export(uint8_t *cal_data)
{
    rf_cal_data_backup(cal_data);
}
