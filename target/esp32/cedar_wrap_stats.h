/*
 * Call statistics of the hybrid wrappers, for diagnostics on a board.
 *
 * Read-only for the firmware: the wrappers of cedar_wrap_esp32.c count
 * how often the three bring-up entry points were entered and how often
 * each calibration of the original library was reached through its
 * hook.  A test firmware prints them to show which path a boot took
 * and which calibrations the build left to the original: one that
 * runs in the portable code never counts.  With stored calibration
 * data and mode "none" only the hooks that are always called count
 * up, those of the TX capacitor tuning, the supply reference, the TX
 * IQ and the Bluetooth TX power calibration, if routed.
 *
 * The counters are plain increments made where the wrappers already
 * run; they have no influence on behaviour.  They start at 0 and are
 * never reset.
 *
 * spec/hybrid_link.md "Entry points taken over in M3".
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_WRAP_STATS_H
#define CEDAR_WRAP_STATS_H

#include <stdint.h>

/* The hooks, in the order of src/cedar_hooks.h but for the last. */
enum cedar_hook_index {
    CEDAR_HOOK_SYNTH_CALIBRATE_ALL = 0,
    CEDAR_HOOK_RC_FILTER_MEASURE,
    CEDAR_HOOK_TX_DC_CAL,
    CEDAR_HOOK_TX_CAP_TUNE,
    CEDAR_HOOK_SUPPLY_TEMP_REF,
    CEDAR_HOOK_TX_IQ_CAL,
    CEDAR_HOOK_TX_POWER_CAL,
    CEDAR_HOOK_BT_TX_DC_CAL,
    CEDAR_HOOK_BT_TX_IQ_CAL,
    CEDAR_HOOK_BT_TX_POWER_CAL,
    CEDAR_HOOK_RX_DC_CAL,
    CEDAR_HOOK_CAL_COMPARE,
    CEDAR_HOOK_CAL_EXPORT,
    CEDAR_HOOK_RX_IQ_CAL,       /* called from inside our RX DC
                                   calibration; last here so that the
                                   numbers of the others stay */
    CEDAR_HOOK_COUNT
};

struct cedar_wrap_stats {
    uint32_t init_calls;        /* register_chipv7_phy */
    uint32_t wake_calls;        /* phy_wakeup_init */
    uint32_t close_calls;       /* phy_close_rf */
    uint32_t nested_calls;      /* any of the three entered while one of
                                   them was running; not counted above */
    uint32_t hook_calls[CEDAR_HOOK_COUNT];
    int      last_init_result;  /* what the last register_chipv7_phy
                                   returned */
    uint8_t  last_init_mode;    /* its cal_mode, low 8 bits: 0 partial,
                                   1 none, 2 full */
};

/* The counters; valid for the life of the program. */
const struct cedar_wrap_stats *cedar_wrap_stats(void);

/* A short name of hook number index for printing, "?" beyond the
 * last. */
const char *cedar_wrap_hook_name(unsigned index);

#endif /* CEDAR_WRAP_STATS_H */
