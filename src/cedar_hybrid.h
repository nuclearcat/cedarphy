/*
 * Hybrid builds: exchange of state with the original library.
 *
 * While only some entry points are replaced, the original library
 * still owns initialisation, calibration and tracking, and the two
 * implementations share one radio.  Our entry points import the
 * original's state before they run and export what they changed
 * afterwards; cedar_hybrid.c has the details.
 *
 * The original's blocks and variables are located by the caller (a
 * target shim that knows the link names); this file knows only the
 * offsets inside each block.  The comments give each item's address in
 * the reference ELF purely as an identifier, as spec/state.md does;
 * what each item means is with the matching member of struct
 * cedar_phy.
 *
 * spec/state.md.
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_HYBRID_H
#define CEDAR_HYBRID_H

#include "cedar_phy.h"

#define CEDAR_ORIG_CAL_BLOCK_LEN    196
#define CEDAR_ORIG_BOARD_BLOCK_LEN  94

/* Where the original keeps each item.  A null pointer skips the item. */
struct cedar_orig_map {
    uint8_t *cal_block;           /* 0x3ffb0058, 196 bytes */
    uint8_t *board_block;         /* 0x3ffb01a8, 94 bytes */
    uint8_t *rf_dc;               /* 0x3ffb0120, uint32_t[34] */
    uint8_t *bb_dc;               /* 0x3ffb0218, uint32_t[4] */
    uint8_t *rx_bb_entries;       /* 0x3ffb0012 */
    uint8_t *rx_top_rf_gain;      /* 0x3ffb001d */

    uint8_t *ch14_max_power;      /* 0x3ffb0000 */
    uint8_t *normal_max_power;    /* 0x3ffb0001 */
    uint8_t *max_power;           /* 0x3ffb0002 */
    uint8_t *cur_gain;            /* 0x3ffb0008, uint16_t[2] */
    uint8_t *cca_correction;      /* 0x3ffb003e */
    uint8_t *long_range;          /* 0x3ffb0040 */
    uint8_t *ch14_filter_en;      /* 0x3ffb0041 */
    uint8_t *reentry;             /* 0x3ffb0042 */
    uint8_t *keep_hw_switch_off;  /* 0x3ffb0043 */
    uint8_t *initialised;         /* 0x3ffb0044 */
    uint8_t *floor_level;         /* 0x3ffb0045 */
    uint8_t *user_backoff;        /* 0x3ffb0046, int16_t */
    uint8_t *limit_changed;       /* 0x3ffb0048 */
    uint8_t *tracking_disabled;   /* 0x3ffb0049 */
    uint8_t *effective_max_power; /* 0x3ffb0250 */
    uint8_t *gain_forced;         /* 0x3ffb0255 */
    uint8_t *skip_power_detect;   /* 0x3ffb0257 */
    uint8_t *vdd_offset;          /* 0x3ffb025e */
    uint8_t *class_level;         /* 0x3ffb0264, 17 bytes */
    uint8_t *slot_gain;           /* 0x3ffb0278, 8 bytes */
    uint8_t *class_power;         /* 0x3ffb0280, 17 bytes */
    uint8_t *freq_corr_applied;   /* 0x3ffb02a2, int16_t */
    uint8_t *sw_retune_active;    /* 0x3ffb02a5 */
    uint8_t *hold_wifi_channel;   /* 0x3ffb02a6 */
    uint8_t *wifi_channels_only;  /* 0x3ffb02a7 */
    uint8_t *freq_offset;         /* 0x3ffb02a8, int16_t */
    uint8_t *chan_data;           /* 0x3ffb02ac, 20 bytes */
    uint8_t *chan_src_map;        /* 0x3ffb02c0, 11 bytes */

    uint8_t *init_option;         /* 0x3ffb0039, uint8_t */
    uint8_t *last_noise_meas;     /* 0x3ffb004c, int16_t */
    uint8_t *alt_noise_mapping;   /* 0x3ffb004e, uint8_t */
    uint8_t *version_str;         /* 0x3ffb0228, 40 bytes */

    uint8_t *synth_track_enabled; /* 0x3ffb0030, uint8_t */
    uint8_t *pwdet_offset;        /* 0x3ffb0252, uint16_t */
    uint8_t *pwdet_armed;         /* 0x3ffb0256, uint8_t */
    uint8_t *track_last_step;     /* 0x3ffb0258, int8_t */
    uint8_t *track_last_step_err; /* 0x3ffb025a, int16_t */
    uint8_t *track_err;           /* 0x3ffb025c, int16_t */
    uint8_t *track_passes;        /* 0x3ffb025f, uint8_t */
    uint8_t *track_meas_power;    /* 0x3ffb0260, int16_t */
    uint8_t *ref_temp_code;       /* 0x3ffb02a1, uint8_t */

    uint8_t *bt_pa_code;          /* 0x3ffb0004, uint16_t */
    uint8_t *bias_value;          /* 0x3ffb002f, uint8_t */
    uint8_t *bt_gain_forced;      /* 0x3ffb0038, uint8_t */
    uint8_t *bt_atten_offset;     /* 0x3ffb029e, int8_t */
    uint8_t *temp_code_at_init;   /* 0x3ffb02a0, uint8_t */

    uint8_t *tx_corner_40;        /* 0x3ffb002c, uint8_t */
    uint8_t *tx_corner_20;        /* 0x3ffb002d, uint8_t */
    uint8_t *tone_atten_start;    /* 0x3ffb002e, uint8_t */

    uint8_t *bt_power_track_en;   /* 0x3ffb02a4, uint8_t */
};

/* Copy every item of spec/state.md from the original into phy. */
void cedar_hybrid_import(struct cedar_phy *phy,
                         const struct cedar_orig_map *map);

/* Write back every item the channel-change path can modify, which
 * includes what setting the TX power ceiling writes.  Items imported
 * and not modified since go back with the value they had. */
void cedar_hybrid_export(const struct cedar_phy *phy,
                         const struct cedar_orig_map *map);

/* Write back the items only the run-time entry points of
 * spec/runtime.md modify, on the same terms. */
void cedar_hybrid_export_runtime(const struct cedar_phy *phy,
                                 const struct cedar_orig_map *map);

/* Write back the items the background tracking of spec/tx_tracking.md
 * modifies, on the same terms. */
void cedar_hybrid_export_tracking(const struct cedar_phy *phy,
                                  const struct cedar_orig_map *map);

/* Write back everything initialisation, wake and close write
 * (spec/init_entry.md section 8): the whole saved block, the board
 * parameters, the RX DC words, the channel data source map and the
 * single variables.  The saved block goes back whole: bytes that have
 * no field in struct cedar_cal as they were last loaded.  Of the board
 * block the fields struct cedar_board has are written. */
void cedar_hybrid_export_init(const struct cedar_phy *phy,
                              const struct cedar_orig_map *map);

#endif /* CEDAR_HYBRID_H */
