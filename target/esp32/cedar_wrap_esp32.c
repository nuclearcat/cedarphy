/*
 * Entry points taken over from the original PHY library.
 *
 * The firmware keeps the original library for initialisation,
 * the calibrations, and is linked with --wrap=NAME for each of the
 * functions below (the list is in cedar_wrap_list.h).  A call to NAME then arrives at
 * __wrap_NAME here, and that includes the calls the original library
 * makes to these functions itself wherever the call goes through the
 * symbol.  So the original's initialisation runs these replacements
 * too, and one can be entered before initialisation has finished.
 *
 * The two frequency-switching functions are in the set not only
 * because the channel set uses them: the original's I2C path and the
 * RTC library call them to pause the channel sequencer around their
 * own bus traffic.
 *
 * State.  The portable code keeps its own state structure; the
 * original's variables are reached through a map supplied by a
 * separate shim, the only file that knows their names.  A wrapper that
 * needs state resets the structure, imports the original's state and
 * runs the portable entry point; a wrapper whose entry point can change
 * state exports it back afterwards.
 *
 * The state goes back in three groups, each with its own export, and a
 * wrapper writes back only the groups its entry point can change: an
 * export rewrites everything in its group and could undo a change the
 * original made meanwhile, so none is called without need.  The
 * groups: "channel" is the channel, bandwidth and TX power state
 * (cedar_hybrid_export); "run-time" the noise floor and its estimate,
 * the sensitivity request, the long-range flag, the two flags of the
 * Wi-Fi channel hold and the init option
 * (cedar_hybrid_export_runtime); "tracking" the power tracking loop's
 * state (cedar_hybrid_export_tracking).  What each entry point can
 * change, as the portable code stands:
 *
 *   wrapper                  imports  exports    why
 *   chip_v7_set_chan_nomac   yes      channel    channel, width, gains
 *   disable_wifi_agc         no       -          registers only
 *   enable_wifi_agc          no       -          registers only
 *   phy_dis_hw_set_freq      no       -          registers only
 *   phy_en_hw_set_freq       yes      -          reads an interlock
 *   read_hw_noisefloor       no       -          one register read
 *   noise_check_loop         yes      run-time   estimate, noise floor,
 *                                                last reading; the
 *                                                sensitivity procedure
 *                                                it can end in stores
 *                                                only its request again
 *   bb_wdt_int_enable        no       -          registers only
 *   bb_wdt_timeout_clear     no       -          registers only
 *   ant_dft_cfg              no       -          registers only
 *   ant_tx_cfg               no       -          registers only
 *   ant_rx_cfg               no       -          registers only
 *   phy_force_wifi_chan      yes      run-time   the two hold flags
 *   phy_unforce_wifi_chan    yes      run-time   the two hold flags
 *   phy_get_fetx_delay       no       -          one register read
 *   phy_disable_low_rate     yes      run-time   long-range flag; the
 *                                                slot table it rewrites
 *                                                is registers only
 *   phy_wifi_enable_set      no       -          registers only
 *   phy_init_param_set       yes      run-time   the init option
 *   phy_get_rf_cal_version   no       -          a constant
 *   phy_set_most_tpw         yes      channel    ceiling, levels, gains
 *   phy_get_most_tpw         yes      -          reads only
 *   set_rx_sense             yes      run-time   the request
 *   tx_pwctrl_background     yes      tracking   loop state; the gain
 *                                                table rewrite and the
 *                                                capacitor tracking
 *                                                change registers and
 *                                                the frequency memory,
 *                                                no state variable
 *
 * get_phy_version_str is deliberately not taken over: it returns the
 * address of a buffer, and callers keep seeing the original's.
 *
 * As in the original, nothing here protects against two tasks being
 * inside these entry points at once: the original relies on its
 * callers for that, and so does this.
 *
 * spec/hybrid_link.md "Mechanism", "Entry points taken over in M1" and
 * "Entry points taken over in M2".
 * Written from the specifications in spec/.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cedar_phy.h"
#include "cedar_hybrid.h"
#include "cedar_shim.h"

void __wrap_chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg);
void __wrap_disable_wifi_agc(void);
void __wrap_enable_wifi_agc(void);
void __wrap_phy_dis_hw_set_freq(void);
void __wrap_phy_en_hw_set_freq(void);
int __wrap_read_hw_noisefloor(void);
void __wrap_noise_check_loop(int unused, int update);
void __wrap_bb_wdt_int_enable(uint8_t enable);
void __wrap_bb_wdt_timeout_clear(void);
void __wrap_ant_dft_cfg(bool default_ant);
void __wrap_ant_tx_cfg(uint8_t ant0);
void __wrap_ant_rx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1);
void __wrap_phy_force_wifi_chan(void);
void __wrap_phy_unforce_wifi_chan(void);
uint16_t __wrap_phy_get_fetx_delay(void);
void __wrap_phy_disable_low_rate(void);
void __wrap_phy_wifi_enable_set(uint8_t enable);
void __wrap_phy_init_param_set(uint8_t param);
uint32_t __wrap_phy_get_rf_cal_version(void);
void __wrap_phy_set_most_tpw(int8_t power);
int8_t __wrap_phy_get_most_tpw(void);
void __wrap_set_rx_sense(int dbm);
void __wrap_tx_pwctrl_background(int apply, int print);

/* Every name in the list must have its wrapper here: a listed name
 * without one fails to compile on this line.  (The reverse, a wrapper
 * missing from the list, is not caught.) */
#define CEDAR_WRAP(name) \
    typedef char cedar_wrap_listed_##name[sizeof(&__wrap_##name) ? 1 : -1];
#include "cedar_wrap_list.h"
#undef CEDAR_WRAP

/* The portable code's state; refilled from the original on every
 * entry that needs it. */
static struct cedar_phy wrap_state;

/* Start from defaults, then take over the original's current state. */
static struct cedar_phy *state_begin(const struct cedar_orig_map *map)
{
    cedar_phy_reset(&wrap_state);
    cedar_hybrid_import(&wrap_state, map);
    return &wrap_state;
}

/*
 * Channel change.  channel: 1..14, for a 40 MHz channel the centre;
 * bw_cfg: bandwidth configuration, 0 = 20 MHz, 2 and 3 = 40 MHz with
 * the secondary above or below.
 *
 * spec/channel_change.md section 1.
 */
void __wrap_chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_set_channel(phy, channel, bw_cfg);
    cedar_hybrid_export(phy, map);
}

/* Stop the receiver reacting while the radio is disturbed.  Needs no
 * state.  spec/channel_change.md section 2. */
void __wrap_disable_wifi_agc(void)
{
    cedar_agc_disable();
}

/* Let it run again.  Needs no state.  spec/channel_change.md section
 * 2. */
void __wrap_enable_wifi_agc(void)
{
    cedar_agc_enable();
}

/* Stop the baseband from triggering retunes, before the sequencer or
 * the shared I2C masters are used by hand.  Needs no state.
 * spec/channel_change.md section 6, off. */
void __wrap_phy_dis_hw_set_freq(void)
{
    cedar_hw_freq_switch_off();
}

/* Allow hardware-triggered retunes again.  This reads the "keep
 * hardware switching off" interlock, so it imports the state.  It
 * changes none, and so does not export: an export writes back
 * everything it covers and could undo a change the original made in
 * between.  spec/channel_change.md section 6, on. */
void __wrap_phy_en_hw_set_freq(void)
{
    struct cedar_phy *phy = state_begin(cedar_shim_orig_map());

    cedar_hw_freq_switch_on(phy);
}

/* ------------------------------------------------------------------ */
/* Run-time entry points (spec/runtime.md)                             */
/* ------------------------------------------------------------------ */

/*
 * The wrappers that need no state hand the portable code a null state
 * pointer: those entry points take the pointer only for uniformity
 * and do not use it.
 */

/* The noise floor the receiver assumes, 0.25 dBm.  Section 1.1. */
int __wrap_read_hw_noisefloor(void)
{
    return cedar_read_hw_noisefloor(NULL);
}

/* One step of noise floor tracking.  Section 1.2. */
void __wrap_noise_check_loop(int unused, int update)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_noise_check_loop(phy, unused, update);
    cedar_hybrid_export_runtime(phy, map);
}

/* Baseband watchdog interrupt on or off.  Section 2.1. */
void __wrap_bb_wdt_int_enable(uint8_t enable)
{
    cedar_bb_wdt_int_enable(NULL, enable);
}

/* Acknowledge it; called from the MAC's interrupt handler.  Section
 * 2.2. */
void __wrap_bb_wdt_timeout_clear(void)
{
    cedar_bb_wdt_timeout_clear(NULL);
}

/* Antenna selection.  Section 3. */
void __wrap_ant_dft_cfg(bool default_ant)
{
    cedar_ant_dft_cfg(NULL, default_ant);
}

void __wrap_ant_tx_cfg(uint8_t ant0)
{
    cedar_ant_tx_cfg(NULL, ant0);
}

void __wrap_ant_rx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1)
{
    cedar_ant_rx_cfg(NULL, auto_en, ant0, ant1);
}

/*
 * Pin the radio to the Wi-Fi channel, and release it.  The portable
 * code takes the critical section itself, but the import and export
 * here happen outside it, as for every other wrapper.  Section 4.
 */
void __wrap_phy_force_wifi_chan(void)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_phy_force_wifi_chan(phy);
    cedar_hybrid_export_runtime(phy, map);
}

void __wrap_phy_unforce_wifi_chan(void)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_phy_unforce_wifi_chan(phy);
    cedar_hybrid_export_runtime(phy, map);
}

/* Front-end TX delay for Bluetooth timing.  Section 5. */
uint16_t __wrap_phy_get_fetx_delay(void)
{
    return cedar_phy_get_fetx_delay(NULL);
}

/* Long-range mode off.  The slot table is rewritten from the per-class
 * levels, which is why the state is imported.  Section 6. */
void __wrap_phy_disable_low_rate(void)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_phy_disable_low_rate(phy);
    cedar_hybrid_export_runtime(phy, map);
}

/* Wi-Fi receiver enabled or forced idle.  May be called before the
 * original's initialisation: it uses neither state nor the ROM table.
 * Section 7.1. */
void __wrap_phy_wifi_enable_set(uint8_t enable)
{
    cedar_phy_wifi_enable_set(NULL, enable);
}

/* Init option.  May also be called before initialisation; the state
 * is then still at its initial values, and importing and writing it
 * back needs nothing but the variables themselves.  Section 7.2. */
void __wrap_phy_init_param_set(uint8_t param)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_phy_init_param_set(phy, param);
    cedar_hybrid_export_runtime(phy, map);
}

/* Calibration data format version.  Section 8.1. */
uint32_t __wrap_phy_get_rf_cal_version(void)
{
    return cedar_phy_get_rf_cal_version(NULL);
}

/* TX power ceiling, 0.25 dBm.  Section 9. */
void __wrap_phy_set_most_tpw(int8_t power)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_phy_set_most_tpw(phy, power);
    cedar_hybrid_export(phy, map);
}

int8_t __wrap_phy_get_most_tpw(void)
{
    return cedar_phy_get_most_tpw(state_begin(cedar_shim_orig_map()));
}

/* Receiver sensitivity in dBm, 0 for normal.  Section 10. */
void __wrap_set_rx_sense(int dbm)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_set_rx_sense(phy, dbm);
    cedar_hybrid_export_runtime(phy, map);
}

/* ------------------------------------------------------------------ */
/* Background tracking (spec/tx_tracking.md)                           */
/* ------------------------------------------------------------------ */

/* One step of TX power and capacitor tracking; called by the MAC
 * every few transmitted frames.  Section 1. */
void __wrap_tx_pwctrl_background(int apply, int print)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_tx_pwctrl_background(phy, apply, print);
    cedar_hybrid_export_tracking(phy, map);
}
