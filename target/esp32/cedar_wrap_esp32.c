/*
 * Entry points taken over from the original PHY library.
 *
 * The firmware keeps the original library for initialisation,
 * calibration and tracking, and is linked with --wrap=NAME for each of
 * the five functions below.  A call to NAME then arrives at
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
 * runs the portable entry point; the one wrapper that can change state
 * exports it back afterwards.
 *
 * As in the original, nothing here protects against two tasks being
 * inside these entry points at once: the original relies on its
 * callers for that, and so does this.
 *
 * spec/hybrid_link.md "Mechanism" and "Entry points taken over in M1".
 * Written from the specifications in spec/.
 */
#include <stdint.h>
#include "cedar_phy.h"
#include "cedar_hybrid.h"
#include "cedar_shim.h"

void __wrap_chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg);
void __wrap_disable_wifi_agc(void);
void __wrap_enable_wifi_agc(void);
void __wrap_phy_dis_hw_set_freq(void);
void __wrap_phy_en_hw_set_freq(void);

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
 * the secondary above or below.  The only wrapper whose portable entry
 * point can change state, so the only one that exports.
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
