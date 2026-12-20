/*
 * Hybrid shim for the ESP32: where the original library keeps the state
 * that spec/state.md describes.
 *
 * This is the only file that names the original's variables. The names
 * are link names of the pinned library build (ref/esp32/libphy.a.sha256)
 * and are used for nothing but taking addresses. Everything is declared
 * as a byte array: the layout is in spec/state.md, not here.
 */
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
    };
    return &map;
}
