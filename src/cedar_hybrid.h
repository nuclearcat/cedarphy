/*
 * Hybrid builds: exchange of state with the original library.
 * spec/state.md.
 *
 * The original's blocks and variables are located by the caller (a
 * target shim that knows the link names); this file knows only the
 * offsets inside each block.  The comments give each item's address in
 * the reference ELF purely as an identifier, as spec/state.md does.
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
};

/* Copy every item of spec/state.md from the original into phy.  Board
 * parameters whose position in the original's block is not specified
 * are left as they are in phy. */
void cedar_hybrid_import(struct cedar_phy *phy,
                         const struct cedar_orig_map *map);

/* Write back every item the channel-change path can modify. */
void cedar_hybrid_export(const struct cedar_phy *phy,
                         const struct cedar_orig_map *map);

#endif /* CEDAR_HYBRID_H */
