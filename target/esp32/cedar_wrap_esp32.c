/*
 * Entry points taken over from the original library in M1.
 * spec/hybrid_link.md "Mechanism" and "Entry points taken over in M1".
 *
 * The firmware is linked with --wrap=NAME for each of these, so calls
 * from outside the original library arrive at __wrap_NAME.
 *
 * As in the original, nothing here protects against two tasks being
 * inside these entry points at once; the spec says none is added.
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

/* Steps 1 and 2: reset, then import the original's state. */
static struct cedar_phy *state_begin(const struct cedar_orig_map *map)
{
    cedar_phy_reset(&wrap_state);
    cedar_hybrid_import(&wrap_state, map);
    return &wrap_state;
}

/* spec/channel_change.md section 1; the only wrapper whose portable
 * entry point can change state, so the only one that exports */
void __wrap_chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg)
{
    const struct cedar_orig_map *map = cedar_shim_orig_map();
    struct cedar_phy *phy = state_begin(map);

    cedar_set_channel(phy, channel, bw_cfg);
    cedar_hybrid_export(phy, map);
}

/* spec/channel_change.md section 2; needs no state */
void __wrap_disable_wifi_agc(void)
{
    cedar_agc_disable();
}

/* spec/channel_change.md section 2; needs no state */
void __wrap_enable_wifi_agc(void)
{
    cedar_agc_enable();
}

/* spec/channel_change.md section 6, off; needs no state */
void __wrap_phy_dis_hw_set_freq(void)
{
    cedar_hw_freq_switch_off();
}

/* spec/channel_change.md section 6, on; reads the "keep hardware
 * switching off" flag, so it imports the state.  It changes none, and
 * so does not export: an export writes back everything it covers and
 * could undo a change the original made in between. */
void __wrap_phy_en_hw_set_freq(void)
{
    struct cedar_phy *phy = state_begin(cedar_shim_orig_map());

    cedar_hw_freq_switch_on(phy);
}
