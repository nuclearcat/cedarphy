/*
 * Sharing state with the original library.
 *
 * While this code replaces only some entry points of the original PHY
 * library, the original still initialises and calibrates the radio and
 * runs the background tracking.  Our entry points then need what it
 * computed (filter codes, TX capacitor values, the noise floor, flags
 * and so on), and it needs to see what ours change.  Those values live
 * in the original's own variables, so their layout is an interface
 * between the two.
 *
 * The scheme is copy in, run, copy out: before an entry point runs,
 * everything is imported into our struct cedar_phy; afterwards the
 * items the entry point can change are written back.  This file knows
 * the offsets inside the original's blocks and nothing else about it;
 * where the blocks and variables are is the caller's business
 * (struct cedar_orig_map).
 *
 * All multi-byte values are little-endian and are accessed bytewise,
 * so nothing here depends on alignment or on the host's byte order.
 *
 * spec/state.md.
 * Written from the specifications in spec/.
 */
#include <string.h>
#include "cedar_hybrid.h"
#include "cedar_cal_block.h"

/* Offsets in the board parameter block (94 bytes): the original's
 * parsed copy of the init data.  Meanings are with struct cedar_board. */
#define BOARD_VERSION         0    /* u8 */
#define BOARD_XTAL_SEL        1    /* u8, already resolved to 0..2 */
#define BOARD_RX_COMP         2    /* i8[3] */
#define BOARD_RX_COMP_SECOND  5    /* i8[3] */
#define BOARD_RX_COMP_THIRD   8    /* i8[3] */
#define BOARD_BT_RX_OFFSET    11   /* i8[3] */
#define BOARD_TARGET_POWER    14   /* u8[6] */
#define BOARD_RATE_LEVEL      20   /* u8[8] */
#define BOARD_DSSS_OVERRIDE_EN 28  /* u8 */
#define BOARD_DSSS_OVERRIDE   29   /* u8[2] */
#define BOARD_LIMIT_MODE      31   /* u8 */
#define BOARD_LIMIT_20_FIRST  32   /* u8[14] */
#define BOARD_LIMIT_40_FIRST  46   /* u8[5] */
#define BOARD_PWDET_OPTION    51   /* u8 */
#define BOARD_LIMIT_40_SECOND 52   /* u8[4] */
#define BOARD_SPUR            60   /* 3 x { u16 num, u8 den, pad,
                                      u16 enable mask }, host order */
#define BOARD_SPUR_STRIDE     6
#define BOARD_FORCE_FREQ_EN   78   /* u8 */
#define BOARD_FORCE_FREQ      79   /* i8 */
#define BOARD_LIMIT_20_SECOND 80   /* u8[14] */

#define RF_DC_WORDS           34
#define BB_DC_WORDS           4

/* Little-endian accessors. */
static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (unsigned)p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) | (uint32_t)get16(p + 2) << 16;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static int8_t s8(uint8_t v)
{
    return (int8_t)v;
}

static int16_t s16(const uint8_t *p)
{
    return (int16_t)get16(p);
}

/* Board parameter block: the TX power parameters and the forced
 * frequency offset. */
static void import_board_tx(struct cedar_board *b, const uint8_t *blk)
{
    memcpy(b->target_power, blk + BOARD_TARGET_POWER,
           sizeof(b->target_power));
    memcpy(b->rate_level, blk + BOARD_RATE_LEVEL, sizeof(b->rate_level));
    b->dsss_override_en = blk[BOARD_DSSS_OVERRIDE_EN];
    memcpy(b->dsss_override, blk + BOARD_DSSS_OVERRIDE,
           sizeof(b->dsss_override));
    b->limit_mode = blk[BOARD_LIMIT_MODE];
    memcpy(b->limit_20_first, blk + BOARD_LIMIT_20_FIRST,
           sizeof(b->limit_20_first));
    memcpy(b->limit_40_first, blk + BOARD_LIMIT_40_FIRST,
           sizeof(b->limit_40_first));
    b->pwdet_option = blk[BOARD_PWDET_OPTION];
    memcpy(b->limit_40_second, blk + BOARD_LIMIT_40_SECOND,
           sizeof(b->limit_40_second));
    b->force_freq_offset_en = blk[BOARD_FORCE_FREQ_EN];
    b->force_freq_offset = s8(blk[BOARD_FORCE_FREQ]);
    memcpy(b->limit_20_second, blk + BOARD_LIMIT_20_SECOND,
           sizeof(b->limit_20_second));
}

/* Board parameter block.  The parameter version and the second and
 * third RX compensation triples have no offset in spec/state.md; no
 * specified procedure reads them, and they are left as they are. */
static void import_board(struct cedar_board *b, const uint8_t *blk)
{
    b->version = blk[BOARD_VERSION];
    b->xtal_sel = blk[BOARD_XTAL_SEL];
    for (unsigned g = 0; g < CEDAR_NUM_GROUPS; g++) {
        b->rx_comp[g] = s8(blk[BOARD_RX_COMP + g]);
        b->rx_comp_second[g] = s8(blk[BOARD_RX_COMP_SECOND + g]);
        b->rx_comp_third[g] = s8(blk[BOARD_RX_COMP_THIRD + g]);
        b->bt_rx_offset[g] = s8(blk[BOARD_BT_RX_OFFSET + g]);
    }
    import_board_tx(b, blk);
    for (unsigned k = 0; k < 3; k++) {
        const uint8_t *src = blk + BOARD_SPUR + BOARD_SPUR_STRIDE * k;

        b->spur[k].num = get16(src);
        b->spur[k].den = src[2];
        b->spur[k].en = get16(src + 4);
    }
}

/* Receive DC-offset correction tables and the two values that say
 * where the top of the RX gain table begins. */
static void import_rx_dc(struct cedar_phy *phy,
                         const struct cedar_orig_map *map)
{
    if (map->rf_dc)
        for (unsigned i = 0; i < RF_DC_WORDS; i++)
            phy->rf_dc[i] = get32(map->rf_dc + 4 * i);
    if (map->bb_dc)
        for (unsigned i = 0; i < BB_DC_WORDS; i++)
            phy->bb_dc[i] = get32(map->bb_dc + 4 * i);
    if (map->rx_bb_entries)
        phy->rx_bb_entries = *map->rx_bb_entries;
    if (map->rx_top_rf_gain)
        phy->rx_top_rf_gain = *map->rx_top_rf_gain;
}

/* Single variables: TX power state. */
static void import_tx_vars(struct cedar_phy *phy,
                           const struct cedar_orig_map *map)
{
    if (map->ch14_max_power)
        phy->ch14_max_power = s8(*map->ch14_max_power);
    if (map->normal_max_power)
        phy->normal_max_power = s8(*map->normal_max_power);
    if (map->max_power)
        phy->max_power = s8(*map->max_power);
    if (map->cur_gain) {
        phy->cur_pa_code = get16(map->cur_gain);
        phy->cur_bb_gain = get16(map->cur_gain + 2);
    }
    if (map->long_range)
        phy->long_range = *map->long_range;                /* raw byte */
    if (map->floor_level)
        phy->floor_level = *map->floor_level;
    if (map->user_backoff)
        phy->user_backoff = s16(map->user_backoff);
    if (map->limit_changed)
        phy->limit_changed = *map->limit_changed;      /* raw byte */
    if (map->tracking_disabled)
        phy->tracking_disabled = *map->tracking_disabled;  /* raw byte */
    if (map->effective_max_power)
        phy->effective_max_power = s8(*map->effective_max_power);
    if (map->gain_forced)
        phy->gain_forced = *map->gain_forced != 0;
    if (map->skip_power_detect)
        phy->skip_power_detect_once = *map->skip_power_detect; /* raw */
    if (map->vdd_offset)
        phy->vdd_offset = s8(*map->vdd_offset);
    if (map->class_level)
        memcpy(phy->class_level, map->class_level, CEDAR_NUM_CLASSES);
    if (map->slot_gain)
        memcpy(phy->slot_gain, map->slot_gain, CEDAR_NUM_SLOTS);
    if (map->class_power)
        memcpy(phy->class_power, map->class_power, CEDAR_NUM_CLASSES);
}

/* Single variables: channel-change interlocks and synthesiser state. */
static void import_chan_vars(struct cedar_phy *phy,
                             const struct cedar_orig_map *map)
{
    if (map->cca_correction)
        phy->cca_correction = s8(*map->cca_correction);
    if (map->ch14_filter_en)
        phy->ch14_filter_en = *map->ch14_filter_en != 0;
    if (map->reentry)
        phy->reentry = *map->reentry != 0;
    if (map->keep_hw_switch_off)
        phy->keep_hw_switch_off = *map->keep_hw_switch_off; /* raw */
    if (map->initialised)
        phy->initialised = *map->initialised != 0;
    if (map->freq_corr_applied)
        phy->freq_corr_applied = s16(map->freq_corr_applied);
    if (map->sw_retune_active)
        phy->sw_retune_active = *map->sw_retune_active;    /* raw byte */
    if (map->hold_wifi_channel)
        phy->hold_wifi_channel = *map->hold_wifi_channel;  /* raw byte */
    if (map->wifi_channels_only)
        phy->wifi_channels_only = *map->wifi_channels_only != 0;
    if (map->freq_offset)
        phy->freq_offset = s16(map->freq_offset);
    if (map->chan_data)
        memcpy(phy->chan_data, map->chan_data, CEDAR_CHAN_DATA_LEN);
    if (map->chan_src_map)
        memcpy(phy->chan_src_map, map->chan_src_map, CEDAR_SRC_MAP_LEN);
}

/* Single variables used by the run-time entry points
 * (spec/runtime.md, "State"). */
static void import_runtime_vars(struct cedar_phy *phy,
                                const struct cedar_orig_map *map)
{
    if (map->init_option)
        phy->init_option = *map->init_option;               /* raw byte */
    if (map->last_noise_meas)
        phy->last_noise_meas = s16(map->last_noise_meas);
    if (map->alt_noise_mapping)
        phy->alt_noise_mapping = *map->alt_noise_mapping;
    if (map->version_str)
        memcpy(phy->version_str, map->version_str, CEDAR_VERSION_STR_LEN);
}

/* Single variables of the background tracking (spec/tx_tracking.md,
 * "State"). */
static void import_tracking_vars(struct cedar_phy *phy,
                                 const struct cedar_orig_map *map)
{
    if (map->synth_track_enabled)
        phy->synth_track_enabled = *map->synth_track_enabled;
    if (map->pwdet_offset)
        phy->pwdet_offset = get16(map->pwdet_offset);
    if (map->pwdet_armed)
        phy->pwdet_armed = *map->pwdet_armed;               /* raw byte */
    if (map->track_last_step)
        phy->track_last_step = s8(*map->track_last_step);
    if (map->track_last_step_err)
        phy->track_last_step_err = s16(map->track_last_step_err);
    if (map->track_err)
        phy->track_err = s16(map->track_err);
    if (map->track_passes)
        phy->track_passes = *map->track_passes;
    if (map->track_meas_power)
        phy->track_meas_power = s16(map->track_meas_power);
    if (map->ref_temp_code)
        phy->ref_temp_code = *map->ref_temp_code;
}

/* Single variables of spec/init_baseband.md section 9 and
 * spec/init_entry.md section 8. */
static void import_init_vars(struct cedar_phy *phy,
                             const struct cedar_orig_map *map)
{
    if (map->bt_pa_code)
        phy->bt_pa_code = get16(map->bt_pa_code);
    if (map->bias_value)
        phy->bias_value = *map->bias_value;
    if (map->bt_gain_forced)
        phy->bt_gain_forced = *map->bt_gain_forced;
    if (map->bt_atten_offset)
        phy->bt_atten_offset = s8(*map->bt_atten_offset);
    if (map->temp_code_at_init)
        phy->temp_code_at_init = *map->temp_code_at_init;
    /* Read by the RC filter measurement; never written by this code,
     * so never exported. */
    if (map->tx_corner_40)
        phy->tx_corner_40 = *map->tx_corner_40;
    if (map->tx_corner_20)
        phy->tx_corner_20 = *map->tx_corner_20;
    if (map->tone_atten_start)
        phy->tone_atten_start = *map->tone_atten_start;
    /* Written only by cedar_phy_bt_power_track(), which no wrapped
     * entry point reaches yet; whoever wraps it has to write the byte
     * back.  No export group carries it, so that an unrelated entry
     * point cannot undo a change the Bluetooth side made meanwhile. */
    if (map->bt_power_track_en)
        phy->bt_power_track_en = *map->bt_power_track_en;   /* raw byte */
}

/* Copy every item of spec/state.md, spec/runtime.md and
 * spec/tx_tracking.md from the original into phy.  An item whose pointer in the map is null is
 * left as it is. */
void cedar_hybrid_import(struct cedar_phy *phy,
                         const struct cedar_orig_map *map)
{
    if (map->cal_block) {
        /* The image is kept too: fields this code has no use for go
         * back unchanged when the whole block is written. */
        memcpy(phy->cal_image, map->cal_block, CEDAR_SAVED_BLOCK_LEN);
        cedar_cal_block_load(&phy->cal, map->cal_block);
    }
    if (map->board_block)
        import_board(&phy->board, map->board_block);
    import_rx_dc(phy, map);
    import_tx_vars(phy, map);
    import_chan_vars(phy, map);
    import_runtime_vars(phy, map);
    import_tracking_vars(phy, map);
    import_init_vars(phy, map);
}

/*
 * Copy-back.  Only items some entry point can write are exported,
 * in groups: what the channel-change path writes
 * (cedar_hybrid_export), what only the run-time entry points write
 * (cedar_hybrid_export_runtime), what the background tracking
 * writes (cedar_hybrid_export_tracking), and, at the end of this
 * file, what initialisation writes (cedar_hybrid_export_init).  The tracking has its own
 * group because it runs often and from the MAC's TX path, and its
 * loop state (the correction, the filter, the pass counter) is also
 * reset by the original's init and calibration code: no other entry
 * point should write that state back, and the tracking should write
 * back nothing else.  The groups are separate because the
 * second holds flags that the original's Bluetooth-side entry points
 * set, possibly from an interrupt; a channel change that wrote them
 * back could undo such a change for no benefit.  Each is held in the state exactly as imported until an
 * entry point assigns it, so an untouched item goes back byte for byte
 * (flags included: they are kept as raw bytes and only become 1 or 0
 * when set or cleared).  That matters because the original might use a
 * "boolean" byte as a counter or bit set somewhere not yet understood;
 * no such case is known.
 *
 * An export rewrites everything it covers.  If the original changed
 * one of these items between our import and export (from an
 * interrupt, say) that change is lost; callers export only after an
 * entry point that really changes state.
 */

/* Saved calibration block: current channel, 40 MHz flag, bandwidth
 * configuration are the fields the channel-change path writes. */
static void export_cal(const struct cedar_cal *cal, uint8_t *blk)
{
    blk[CAL_CHANNEL] = (uint8_t)cal->channel;
    blk[CAL_HT40] = cal->ht40;
    blk[CAL_BW_CFG] = (uint8_t)cal->bw_cfg;
}

/* What setting the power ceiling and recomputing the TX gains leave
 * behind (spec/tx_power.md sections 3 and 5); the original's tracking
 * loop reads these between channel changes. */
static void export_tx_vars(const struct cedar_phy *phy,
                           const struct cedar_orig_map *map)
{
    if (map->max_power)
        *map->max_power = (uint8_t)phy->max_power;
    if (map->cur_gain) {
        put16(map->cur_gain, phy->cur_pa_code);
        put16(map->cur_gain + 2, phy->cur_bb_gain);
    }
    if (map->floor_level)
        *map->floor_level = phy->floor_level;
    if (map->limit_changed)
        *map->limit_changed = phy->limit_changed;
    if (map->tracking_disabled)
        *map->tracking_disabled = phy->tracking_disabled;
    if (map->effective_max_power)
        *map->effective_max_power = (uint8_t)phy->effective_max_power;
    if (map->skip_power_detect)
        *map->skip_power_detect = phy->skip_power_detect_once;
    if (map->class_level)
        memcpy(map->class_level, phy->class_level, CEDAR_NUM_CLASSES);
    if (map->slot_gain)
        memcpy(map->slot_gain, phy->slot_gain, CEDAR_NUM_SLOTS);
    if (map->class_power)
        memcpy(map->class_power, phy->class_power, CEDAR_NUM_CLASSES);
}

/* Synthesiser state written by the retune: the correction folded into
 * the frequency memory, the retune-in-progress interlock and the
 * channel data image. */
static void export_synth_vars(const struct cedar_phy *phy,
                              const struct cedar_orig_map *map)
{
    if (map->freq_corr_applied)
        put16(map->freq_corr_applied, (uint16_t)phy->freq_corr_applied);
    if (map->sw_retune_active)
        *map->sw_retune_active = phy->sw_retune_active;
    if (map->chan_data)
        memcpy(map->chan_data, phy->chan_data, CEDAR_CHAN_DATA_LEN);
}

/* What only the run-time entry points write (spec/runtime.md): the
 * noise floor and its smoothed estimate, the sensitivity request, the
 * long-range flag, the two interlocks of the Wi-Fi channel hold, the
 * init option, the last noise reading and the version string.  The
 * alternate noise mapping flag is only ever read, so it is not
 * written back.  The TX power ceiling is covered by
 * cedar_hybrid_export(). */
void cedar_hybrid_export_runtime(const struct cedar_phy *phy,
                                 const struct cedar_orig_map *map)
{
    if (map->cal_block) {
        put16(map->cal_block + CAL_RX_NOISE, (uint16_t)phy->cal.rx_noise);
        put16(map->cal_block + CAL_NOISE_EST,
              (uint16_t)phy->cal.noise_est);
    }
    if (map->cca_correction)
        *map->cca_correction = (uint8_t)phy->cca_correction;
    if (map->long_range)
        *map->long_range = phy->long_range;
    if (map->keep_hw_switch_off)
        *map->keep_hw_switch_off = phy->keep_hw_switch_off;
    if (map->hold_wifi_channel)
        *map->hold_wifi_channel = phy->hold_wifi_channel;
    if (map->init_option)
        *map->init_option = phy->init_option;
    if (map->last_noise_meas)
        put16(map->last_noise_meas, (uint16_t)phy->last_noise_meas);
    if (map->version_str)
        memcpy(map->version_str, phy->version_str, CEDAR_VERSION_STR_LEN);
}

/* What the background tracking writes (spec/tx_tracking.md): in the
 * saved calibration block the filter's accumulator, the correction
 * and its second total; the loop's single variables; and the
 * skip-one-sample flag, which it clears (the channel change sets it,
 * so that flag is in both groups).  The enable flag, the detector
 * offset and the reference temperature are only read. */
void cedar_hybrid_export_tracking(const struct cedar_phy *phy,
                                  const struct cedar_orig_map *map)
{
    if (map->cal_block) {
        put16(map->cal_block + CAL_TRACK_ACC,
              (uint16_t)phy->cal.track_acc);
        map->cal_block[CAL_TRACK_POWER] = (uint8_t)phy->cal.track_power;
        map->cal_block[CAL_TRACK_POWER2] = (uint8_t)phy->cal.track_power2;
    }
    if (map->skip_power_detect)
        *map->skip_power_detect = phy->skip_power_detect_once;
    if (map->pwdet_armed)
        *map->pwdet_armed = phy->pwdet_armed;
    if (map->track_last_step)
        *map->track_last_step = (uint8_t)phy->track_last_step;
    if (map->track_last_step_err)
        put16(map->track_last_step_err,
              (uint16_t)phy->track_last_step_err);
    if (map->track_err)
        put16(map->track_err, (uint16_t)phy->track_err);
    if (map->track_passes)
        *map->track_passes = phy->track_passes;
    if (map->track_meas_power)
        put16(map->track_meas_power, (uint16_t)phy->track_meas_power);
}

/* Write back every item the channel-change path can modify. */
void cedar_hybrid_export(const struct cedar_phy *phy,
                         const struct cedar_orig_map *map)
{
    if (map->cal_block)
        export_cal(&phy->cal, map->cal_block);
    export_tx_vars(phy, map);
    export_synth_vars(phy, map);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

/* The board parameter block, as parsing the init data fills it. */
static void export_board(const struct cedar_board *b, uint8_t *blk)
{
    blk[BOARD_VERSION] = b->version;
    blk[BOARD_XTAL_SEL] = b->xtal_sel;
    for (unsigned g = 0; g < CEDAR_NUM_GROUPS; g++) {
        blk[BOARD_RX_COMP + g] = (uint8_t)b->rx_comp[g];
        blk[BOARD_RX_COMP_SECOND + g] = (uint8_t)b->rx_comp_second[g];
        blk[BOARD_RX_COMP_THIRD + g] = (uint8_t)b->rx_comp_third[g];
        blk[BOARD_BT_RX_OFFSET + g] = (uint8_t)b->bt_rx_offset[g];
    }
    memcpy(blk + BOARD_TARGET_POWER, b->target_power,
           sizeof(b->target_power));
    memcpy(blk + BOARD_RATE_LEVEL, b->rate_level, sizeof(b->rate_level));
    blk[BOARD_DSSS_OVERRIDE_EN] = b->dsss_override_en;
    memcpy(blk + BOARD_DSSS_OVERRIDE, b->dsss_override,
           sizeof(b->dsss_override));
    blk[BOARD_LIMIT_MODE] = b->limit_mode;
    memcpy(blk + BOARD_LIMIT_20_FIRST, b->limit_20_first,
           sizeof(b->limit_20_first));
    memcpy(blk + BOARD_LIMIT_40_FIRST, b->limit_40_first,
           sizeof(b->limit_40_first));
    blk[BOARD_PWDET_OPTION] = b->pwdet_option;
    memcpy(blk + BOARD_LIMIT_40_SECOND, b->limit_40_second,
           sizeof(b->limit_40_second));
    for (unsigned k = 0; k < 3; k++) {
        uint8_t *dst = blk + BOARD_SPUR + BOARD_SPUR_STRIDE * k;

        put16(dst, b->spur[k].num);
        dst[2] = b->spur[k].den;
        put16(dst + 4, b->spur[k].en);
    }
    blk[BOARD_FORCE_FREQ_EN] = b->force_freq_offset_en;
    blk[BOARD_FORCE_FREQ] = (uint8_t)b->force_freq_offset;
    memcpy(blk + BOARD_LIMIT_20_SECOND, b->limit_20_second,
           sizeof(b->limit_20_second));
}

/* What initialisation, wake and close write.  Init fills almost
 * everything, so this group is wide: both blocks, the RX DC words,
 * and the single variables the three entry points assign.  It
 * includes the channel-change group, because init ends with channel
 * changes. */
void cedar_hybrid_export_init(const struct cedar_phy *phy,
                              const struct cedar_orig_map *map)
{
    if (map->cal_block) {
        /* All 196 bytes: first the image as it was loaded, for the
         * bytes that have no field here, then the fields over it. */
        memcpy(map->cal_block, phy->cal_image, CEDAR_SAVED_BLOCK_LEN);
        cedar_cal_block_store(&phy->cal, map->cal_block);
    }
    if (map->board_block)
        export_board(&phy->board, map->board_block);
    if (map->rf_dc)
        for (unsigned i = 0; i < 34; i++)
            put32(map->rf_dc + 4 * i, phy->rf_dc[i]);
    if (map->bb_dc)
        for (unsigned i = 0; i < 4; i++)
            put32(map->bb_dc + 4 * i, phy->bb_dc[i]);
    if (map->rx_bb_entries)
        *map->rx_bb_entries = phy->rx_bb_entries;
    if (map->rx_top_rf_gain)
        *map->rx_top_rf_gain = phy->rx_top_rf_gain;

    export_tx_vars(phy, map);
    export_synth_vars(phy, map);

    if (map->reentry)
        *map->reentry = phy->reentry;
    if (map->initialised)
        *map->initialised = phy->initialised;
    if (map->keep_hw_switch_off)
        *map->keep_hw_switch_off = phy->keep_hw_switch_off;
    if (map->freq_offset)
        put16(map->freq_offset, (uint16_t)phy->freq_offset);
    if (map->pwdet_offset)
        put16(map->pwdet_offset, phy->pwdet_offset);
    if (map->ref_temp_code)
        *map->ref_temp_code = phy->ref_temp_code;
    if (map->temp_code_at_init)
        *map->temp_code_at_init = phy->temp_code_at_init;
    if (map->bias_value)
        *map->bias_value = phy->bias_value;
    /* The Bluetooth TX power calibration may choose another code, and
     * the original's Bluetooth tracking builds its level ladder from
     * this variable. */
    if (map->bt_pa_code)
        put16(map->bt_pa_code, phy->bt_pa_code);
    /* Shared by the TX capacitor tuning and the TX power calibration:
     * it has to cross whenever only one of the two runs here. */
    if (map->tone_atten_start)
        *map->tone_atten_start = phy->tone_atten_start;
    /* Which register each step of the channel sequence takes its data
     * from; set when the sequencer is programmed. */
    if (map->chan_src_map)
        memcpy(map->chan_src_map, phy->chan_src_map, CEDAR_SRC_MAP_LEN);
}

