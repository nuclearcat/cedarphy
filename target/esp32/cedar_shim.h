/*
 * Hybrid link on the ESP32 target: what the target layer needs from
 * the shim.
 *
 * The wrapped entry points exchange state with the original PHY
 * library through a map of pointers to its blocks and variables, and
 * the init sequence runs the original's table install and
 * calibrations through forwarding functions.  The shim that supplies
 * both is the only place that knows the original library's link
 * names; it is not part of this directory's sources.
 *
 * spec/hybrid_link.md "Entry points taken over in M1" and "... in
 * M3", parts (c) and (d).
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_SHIM_H
#define CEDAR_SHIM_H

#include "cedar_hybrid.h"

/* Where the original keeps its state.  The map returned is valid for
 * the life of the program. */
const struct cedar_orig_map *cedar_shim_orig_map(void);

/* The original's ROM table install: fetches the table, stores the
 * original's 47 replacements in it and sets g_phyFuns.  No hardware
 * access. */
void cedar_shim_rom_table_install(void);

/* The original's calibrations, each working on the original's own
 * variables.  The matching hooks are in src/cedar_hooks.h; which
 * calibration-done flag each one sets is described there. */
void cedar_shim_synth_calibrate_all(void);
void cedar_shim_rc_filter(void);            /* measures, then also sets
                                               the filters up */
void cedar_shim_tx_dc_cal(void);            /* ROM-table entry 69 */
void cedar_shim_tx_cap_tune(void);
void cedar_shim_supply_temp_ref(int arg);
void cedar_shim_tx_iq_cal(void);
void cedar_shim_tx_power_cal(int arg);
void cedar_shim_bt_tx_dc_cal(void);
void cedar_shim_bt_tx_iq_cal(void);
void cedar_shim_bt_tx_power_cal(void);
/* bt: Bluetooth table; rf: the list of RF gain settings; n_rf: its
 * length. */
void cedar_shim_rx_dc_cal(bool bt, const uint8_t *rf, uint8_t n_rf);
/* The original's RX IQ calibration alone, the routine its Wi-Fi RX DC
 * calibration calls while flag bit 10 is clear, with the arguments
 * that caller passes: not Bluetooth, tone step 128, the four RX IQ
 * words of the original's saved block (offset 56) as the destination,
 * no prints.  It neither tests nor sets the flag. */
void cedar_shim_rx_iq_cal(void);
/* Number of results that differ by 5 or more from the 196-byte
 * reference copy. */
int cedar_shim_cal_compare(const uint8_t *ref);
/* Write the original's results into the calibration data block. */
void cedar_shim_cal_export(uint8_t *cal_data);

#endif /* CEDAR_SHIM_H */
