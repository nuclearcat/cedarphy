/*
 * Entry points taken over from the original PHY library.
 *
 * The firmware keeps the original library for the calibrations a
 * build leaves to it and for everything not replaced yet, and is
 * linked with --wrap=NAME for each of the functions below (the list
 * is in cedar_wrap_list.h).  A call to NAME then arrives at
 * __wrap_NAME here.  That includes calls
 * the original library makes to these functions itself, but only
 * those that cross from one of its object files to another: the
 * linker redirects undefined references and nothing else, so a call
 * between two functions of one object file of the original still
 * runs the original's function.  In particular the original's
 * low-level I2C routines and its software retune keep calling the
 * original's frequency-switching functions, on the original's
 * variables.  Where a call is redirected, a replacement can be
 * entered before initialisation has finished.
 *
 * The two frequency-switching functions are in the set because the
 * channel set uses them and because the RTC library calls them to
 * pause the channel sequencer around its own bus traffic.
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
 *   register_chipv7_phy      yes      init       see "Initialisation"
 *   phy_wakeup_init          yes      two bytes  below
 *   phy_close_rf             yes      run-time
 *
 * get_phy_version_str is deliberately not taken over: it returns the
 * address of a buffer, and callers keep seeing the original's.
 *
 * As in the original, nothing here protects against two tasks being
 * inside these entry points at once: the original relies on its
 * callers for that, and so does this.
 *
 * spec/hybrid_link.md "Mechanism" and "Entry points taken over in M1",
 * "... in M2", "... in M3".
 * Written from the specifications in spec/.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cedar_phy.h"
#include "cedar_hal.h"
#include "cedar_hooks.h"
#include "cedar_hybrid.h"
#include "cedar_shim.h"
#include "cedar_wrap_stats.h"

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
int __wrap_register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data,
                               int cal_mode);
void __wrap_phy_wakeup_init(void);
void __wrap_phy_close_rf(void);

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

/* ------------------------------------------------------------------ */
/* Initialisation, wake and close (spec/init_entry.md)                 */
/* ------------------------------------------------------------------ */

/*
 * These three drive the whole bring-up from the portable code.  The
 * original library still supplies the ROM table install, and those
 * calibrations the build routes to it; the portable code reaches
 * them through the hooks at the end of this file.  A build that
 * routes none runs every calibration itself.
 *
 * They have a state structure of their own.  The other wrappers reset
 * and refill the shared one on every entry, and an init runs for a
 * long time with interrupts and other tasks alive and hands control
 * to the original at every hook: sharing would let any of them wipe
 * the init in progress.  The structure also has to keep, across the
 * hooks of one call, what exists nowhere in the original: the
 * generated RX gain tables and the image of the saved block.
 *
 * Two bytes of the original are written directly, before the entry
 * point runs: "initialised" and "keep hardware switching off".  The
 * original's low-level I2C routines, which every I2C access of ours
 * ends in, and its own phy_en_hw_set_freq read them.  Left at 0
 * during our init, every access to I2C hosts 0 and 1 would be wrapped
 * in a pause of the channel sequencer and would end by switching
 * hardware frequency control back on in the middle of init.  They are
 * set a little earlier and cleared a little later than the original
 * does it; in those windows our code makes no I2C access and enters
 * no code of the original.
 */
static struct cedar_phy init_state;

/* Set while one of the three is running on init_state.  Nothing
 * nests today; if one of them were ever entered from inside a hook it
 * must leave the state and the original's variables alone, so it only
 * runs its entry point on the state as it is. */
static uint8_t init_in_progress;

/* Diagnostics only: how often each of the three, and each hook, was
 * entered (cedar_wrap_stats.h). */
static struct cedar_wrap_stats stats;

const struct cedar_wrap_stats *cedar_wrap_stats(void)
{
    return &stats;
}

const char *cedar_wrap_hook_name(unsigned index)
{
    static const char *const name[CEDAR_HOOK_COUNT] = {
        "synth_cal", "rc_filter", "tx_dc", "tx_cap", "supply_temp",
        "tx_iq", "tx_power", "bt_tx_dc", "bt_tx_iq", "bt_tx_power",
        "rx_dc", "compare", "export", "rx_iq",
    };

    return index < CEDAR_HOOK_COUNT ? name[index] : "?";
}

static void store_init_bytes(const struct cedar_orig_map *map,
                             uint8_t initialised, uint8_t keep_off)
{
    if (map->initialised)
        *map->initialised = initialised;
    if (map->keep_hw_switch_off)
        *map->keep_hw_switch_off = keep_off;
}

/*
 * register_chipv7_phy.  init_data: the 128 bytes of board data;
 * cal_data: the 1904-byte calibration data block; cal_mode: 0
 * partial, 1 none, 2 full.  Returns 1 when cal_data holds results
 * the firmware should store.
 *
 * No critical section: the original takes none around its init, and
 * a calibration lasts far too long for one.  The export at the end
 * covers everything init writes, the three flag bytes included.
 */
int __wrap_register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data,
                               int cal_mode)
{
    const struct cedar_orig_map *map;
    int ret;

    if (init_in_progress) {
        stats.nested_calls++;
        return cedar_register_chipv7_phy(&init_state, init_data, cal_data,
                                         cal_mode);
    }
    stats.init_calls++;
    stats.last_init_mode = (uint8_t)cal_mode;

    map = cedar_shim_orig_map();
    cedar_phy_reset(&init_state);
    cedar_hybrid_import(&init_state, map);
    init_in_progress = 1;
    store_init_bytes(map, 1, 1);
    ret = cedar_register_chipv7_phy(&init_state, init_data, cal_data,
                                    cal_mode);
    cedar_hybrid_export_init(&init_state, map);
    init_in_progress = 0;
    stats.last_init_result = ret;
    return ret;
}

/*
 * phy_wakeup_init.  Wake leaves every variable of the original as it
 * found it, so nothing is exported; only the two bytes are put back
 * from our state, where both are 0 again.
 *
 * The critical section is ours, not the original's behaviour as
 * such: the original does all of its wake inside this critical
 * section, and taking it here makes the import and the byte stores
 * atomic with the entry point in the same way.  The entry point takes
 * it again inside; it nests.
 */
void __wrap_phy_wakeup_init(void)
{
    const struct cedar_orig_map *map;
    uint32_t key;

    if (init_in_progress) {
        stats.nested_calls++;
        cedar_phy_wakeup_init(&init_state);
        return;
    }
    stats.wake_calls++;

    key = cedar_hal_enter_critical();
    map = cedar_shim_orig_map();
    cedar_phy_reset(&init_state);
    cedar_hybrid_import(&init_state, map);
    init_in_progress = 1;
    store_init_bytes(map, 1, 1);
    cedar_phy_wakeup_init(&init_state);
    store_init_bytes(map, init_state.initialised ? 1 : 0,
                     init_state.keep_hw_switch_off);
    init_in_progress = 0;
    cedar_hal_exit_critical(key);
}

/*
 * phy_close_rf.  Runs with the two bytes at 0, as in the original.
 * What it writes, the last noise reading and what the noise check
 * inside it stores, is all in the run-time group.
 */
void __wrap_phy_close_rf(void)
{
    const struct cedar_orig_map *map;
    uint32_t key;

    if (init_in_progress) {
        stats.nested_calls++;
        cedar_phy_close_rf(&init_state);
        return;
    }
    stats.close_calls++;

    key = cedar_hal_enter_critical();
    map = cedar_shim_orig_map();
    cedar_phy_reset(&init_state);
    cedar_hybrid_import(&init_state, map);
    init_in_progress = 1;
    cedar_phy_close_rf(&init_state);
    cedar_hybrid_export_runtime(&init_state, map);
    init_in_progress = 0;
    cedar_hal_exit_critical(key);
}

/* ------------------------------------------------------------------ */
/* Calibrations handed to the original (src/cedar_hooks.h)             */
/* ------------------------------------------------------------------ */

/*
 * A calibration of the original works on the original's own
 * variables: it reads the saved block, the board parameters, the RX
 * DC words, the current gain pair and the flag bytes, and leaves its
 * results in the saved block and in single variables.  So every hook
 * first writes our whole state across, all three groups, then runs
 * the original's routine through the shim, then takes every item of
 * the map back.  The state is not reset in between: what the map
 * does not cover (the RX gain tables of the call in progress) must
 * survive.
 *
 * An M1 or M2 wrapper entered from the original's code meanwhile
 * therefore imports current state, and whatever it exports is picked
 * up by the import here.
 */
static const struct cedar_orig_map *hook_enter(const struct cedar_phy *phy,
                                               enum cedar_hook_index hook)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();

    stats.hook_calls[hook]++;
    cedar_hybrid_export_init(phy, map);
    cedar_hybrid_export_runtime(phy, map);
    cedar_hybrid_export_tracking(phy, map);
    return map;
}

static void hook_leave(struct cedar_phy *phy,
                       const struct cedar_orig_map *map)
{
    cedar_hybrid_import(phy, map);
}

/* Every hook below stands for work the portable code does itself
 * unless the build says otherwise (the CEDAR_USE_HOOK_... macros of
 * cedar_hooks.h).  They are defined either way and simply never
 * called, and never counted, in a build that does not route them
 * here. */

/* Synthesiser calibration at every frequency; fills the frequency
 * memory and sets flag bit 4. */
void cedar_hook_synth_calibrate_all(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_SYNTH_CALIBRATE_ALL);

    cedar_shim_synth_calibrate_all();
    hook_leave(phy, map);
}

/* The original has no routine for the RC measurement alone: the one
 * there measures and then sets the filters up from the codes.  The
 * portable code sets them up again after the hook, so a calibrating
 * init writes those filter registers twice, with the same values. */
void cedar_hook_rc_filter_measure(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_RC_FILTER_MEASURE);

    cedar_shim_rc_filter();
    hook_leave(phy, map);
}

/* ROM-table entry 69 on the original's TX DC table and gain pair. */
void cedar_hook_tx_dc_cal(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_TX_DC_CAL);

    cedar_shim_tx_dc_cal();
    hook_leave(phy, map);
}

void cedar_hook_tx_cap_tune(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_TX_CAP_TUNE);

    cedar_shim_tx_cap_tune();
    hook_leave(phy, map);
}

void cedar_hook_supply_temp_ref(struct cedar_phy *phy, int arg)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_SUPPLY_TEMP_REF);

    cedar_shim_supply_temp_ref(arg);
    hook_leave(phy, map);
}

void cedar_hook_tx_iq_cal(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_TX_IQ_CAL);

    cedar_shim_tx_iq_cal();
    hook_leave(phy, map);
}

/* Leaves the current channel at 14 and the chosen gain pair as the
 * current one. */
void cedar_hook_tx_power_cal(struct cedar_phy *phy, int arg)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_TX_POWER_CAL);

    cedar_shim_tx_power_cal(arg);
    hook_leave(phy, map);
}

void cedar_hook_bt_tx_dc_cal(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_BT_TX_DC_CAL);

    cedar_shim_bt_tx_dc_cal();
    hook_leave(phy, map);
}

void cedar_hook_bt_tx_iq_cal(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_BT_TX_IQ_CAL);

    cedar_shim_bt_tx_iq_cal();
    hook_leave(phy, map);
}

void cedar_hook_bt_tx_power_cal(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_BT_TX_POWER_CAL);

    cedar_shim_bt_tx_power_cal();
    hook_leave(phy, map);
}

/* The original's routine does not look at the table or its length:
 * it rebuilds what it needs from the list of RF settings.  So only
 * the mode, the list and its length go across. */
void cedar_hook_rx_dc_cal(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                          uint8_t n_total, const uint16_t *codes,
                          uint8_t n_rf)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_RX_DC_CAL);

    (void)n_total;
    (void)codes;
    cedar_shim_rx_dc_cal(bt, rf, n_rf);
    hook_leave(phy, map);
}

/* The RX IQ calibration alone, for a build that runs our RX DC
 * calibration and leaves this step inside it to the original.  The
 * original's routine reads the loopback TX IQ word and writes the
 * four RX IQ words in its saved block; the flag is the caller's.  It
 * makes no retune and returns with the loopback off and the sample
 * clocks gated off, which our calibration does not depend on. */
void cedar_hook_rx_iq_cal(struct cedar_phy *phy)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_RX_IQ_CAL);

    cedar_shim_rx_iq_cal();
    hook_leave(phy, map);
}

/* The original compares the reference copy with its own saved block,
 * which the export has just made equal to ours. */
int cedar_hook_cal_compare(struct cedar_phy *phy, const uint8_t *ref)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_CAL_COMPARE);
    int n = cedar_shim_cal_compare(ref);

    hook_leave(phy, map);
    return n;
}

/* The original reads its own saved block and DC words, reads the
 * frequency memory back from the hardware, and writes into the
 * caller's buffer. */
void cedar_hook_cal_export(struct cedar_phy *phy, uint8_t *cal_data)
{
    const struct cedar_orig_map *map =
        hook_enter(phy, CEDAR_HOOK_CAL_EXPORT);

    cedar_shim_cal_export(cal_data);
    hook_leave(phy, map);
}

