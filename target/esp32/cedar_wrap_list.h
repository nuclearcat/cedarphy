/*
 * The link names taken over from the original PHY library, one
 * CEDAR_WRAP(name) per line.  The firmware is linked with --wrap=name
 * for each, and cedar_wrap_esp32.c defines __wrap_name.
 *
 * This is the one place the list is kept.  Build files read the lines
 * of the form CEDAR_WRAP(name); C code defines CEDAR_WRAP and includes
 * the file, which is why it has no include guard.
 *
 * spec/hybrid_link.md "Entry points taken over in M1", "... in M2" and
 * "... in M3".
 * Written from the specifications in spec/.
 */
CEDAR_WRAP(chip_v7_set_chan_nomac)
CEDAR_WRAP(disable_wifi_agc)
CEDAR_WRAP(enable_wifi_agc)
CEDAR_WRAP(phy_dis_hw_set_freq)
CEDAR_WRAP(phy_en_hw_set_freq)
CEDAR_WRAP(read_hw_noisefloor)
CEDAR_WRAP(noise_check_loop)
CEDAR_WRAP(bb_wdt_int_enable)
CEDAR_WRAP(bb_wdt_timeout_clear)
CEDAR_WRAP(ant_dft_cfg)
CEDAR_WRAP(ant_tx_cfg)
CEDAR_WRAP(ant_rx_cfg)
CEDAR_WRAP(phy_force_wifi_chan)
CEDAR_WRAP(phy_unforce_wifi_chan)
CEDAR_WRAP(phy_get_fetx_delay)
CEDAR_WRAP(phy_disable_low_rate)
CEDAR_WRAP(phy_wifi_enable_set)
CEDAR_WRAP(phy_init_param_set)
CEDAR_WRAP(phy_get_rf_cal_version)
CEDAR_WRAP(phy_set_most_tpw)
CEDAR_WRAP(phy_get_most_tpw)
CEDAR_WRAP(set_rx_sense)
CEDAR_WRAP(tx_pwctrl_background)
CEDAR_WRAP(register_chipv7_phy)
CEDAR_WRAP(phy_wakeup_init)
CEDAR_WRAP(phy_close_rf)
