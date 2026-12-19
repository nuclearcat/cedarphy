/*
 * Hybrid builds: import and export of the original library's state.
 * spec/state.md.  All multi-byte values are little-endian and are
 * accessed bytewise, so nothing here depends on alignment.
 */
#include <string.h>
#include "cedar_hybrid.h"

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

/* "Saved calibration block" */
static void import_cal(struct cedar_cal *cal, const uint8_t *blk)
{
    cal->done_flags = get32(blk + 0);
    for (unsigned i = 0; i < 4; i++)
        cal->backoff_anchor[i] = s16(blk + 4 + 2 * i);
    for (unsigned g = 0; g < 5; g++)
        for (unsigned i = 0; i < 4; i++)
            cal->tx_dc[g][i] = get16(blk + 12 + 2 * (4 * g + i));
    for (unsigned i = 0; i < 2; i++)
        cal->tx_iq[i] = get16(blk + 52 + 2 * i);
    for (unsigned i = 0; i < 4; i++)
        cal->rx_iq[i] = get16(blk + 56 + 2 * i);
    memcpy(cal->tx_cap, blk + 64, 12);
    cal->rx_noise = s16(blk + 78);
    cal->channel = s8(blk[81]);
    cal->ht40 = blk[82];
    cal->bw_cfg = s8(blk[83]);
    memcpy(cal->filter_cap, blk + 84, 4);
    memcpy(cal->level_target, blk + 90, CEDAR_NUM_LEVELS);
    for (unsigned j = 0; j < 4; j++)
        for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
            cal->tx_atten[j][k] = s8(blk[96 + CEDAR_NUM_LEVELS * j + k]);
    cal->rx_gain_max = blk[176];
    cal->track_atten = s16(blk + 182);
    cal->track_power = s8(blk[184]);
    cal->cal_pa_code = get16(blk + 188);
    cal->cal_bb_gain = get16(blk + 190);
}

/* "Board parameter block": TX power parameters. */
static void import_board_tx(struct cedar_board *b, const uint8_t *blk)
{
    memcpy(b->target_power, blk + 14, sizeof(b->target_power));
    memcpy(b->rate_level, blk + 20, sizeof(b->rate_level));
    b->dsss_override_en = blk[28];
    memcpy(b->dsss_override, blk + 29, sizeof(b->dsss_override));
    b->limit_mode = blk[31];
    memcpy(b->limit_20_first, blk + 32, sizeof(b->limit_20_first));
    memcpy(b->limit_40_first, blk + 46, sizeof(b->limit_40_first));
    b->pwdet_option = blk[51];
    memcpy(b->limit_40_second, blk + 52, sizeof(b->limit_40_second));
    b->force_freq_offset_en = blk[78];
    b->force_freq_offset = s8(blk[79]);
    memcpy(b->limit_20_second, blk + 80, sizeof(b->limit_20_second));
}

/* "Board parameter block".  The parameter version and the second and
 * third RX compensation triples have no offset in spec/state.md; no
 * specified procedure reads them, and they are left as they are. */
static void import_board(struct cedar_board *b, const uint8_t *blk)
{
    b->xtal_sel = blk[1];
    for (unsigned g = 0; g < CEDAR_NUM_GROUPS; g++) {
        b->rx_comp[g] = s8(blk[2 + g]);
        b->bt_rx_offset[g] = s8(blk[11 + g]);
    }
    import_board_tx(b, blk);
    for (unsigned k = 0; k < 3; k++) {
        const uint8_t *src = blk + 60 + 6 * k;

        b->spur[k].num = get16(src);
        b->spur[k].den = src[2];
        b->spur[k].en = get16(src + 4);
    }
}

/* "RX DC tables" */
static void import_rx_dc(struct cedar_phy *phy,
                         const struct cedar_orig_map *map)
{
    if (map->rf_dc)
        for (unsigned i = 0; i < 34; i++)
            phy->rf_dc[i] = get32(map->rf_dc + 4 * i);
    if (map->bb_dc)
        for (unsigned i = 0; i < 4; i++)
            phy->bb_dc[i] = get32(map->bb_dc + 4 * i);
    if (map->rx_bb_entries)
        phy->rx_bb_entries = *map->rx_bb_entries;
    if (map->rx_top_rf_gain)
        phy->rx_top_rf_gain = *map->rx_top_rf_gain;
}

/* "Single variables": TX power items */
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
        phy->long_range = *map->long_range != 0;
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

/* "Single variables": channel-change control and synthesiser items */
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
        phy->keep_hw_switch_off = *map->keep_hw_switch_off != 0;
    if (map->initialised)
        phy->initialised = *map->initialised != 0;
    if (map->freq_corr_applied)
        phy->freq_corr_applied = s16(map->freq_corr_applied);
    if (map->sw_retune_active)
        phy->sw_retune_active = *map->sw_retune_active;    /* raw byte */
    if (map->hold_wifi_channel)
        phy->hold_wifi_channel = *map->hold_wifi_channel != 0;
    if (map->wifi_channels_only)
        phy->wifi_channels_only = *map->wifi_channels_only != 0;
    if (map->freq_offset)
        phy->freq_offset = s16(map->freq_offset);
    if (map->chan_data)
        memcpy(phy->chan_data, map->chan_data, CEDAR_CHAN_DATA_LEN);
    if (map->chan_src_map)
        memcpy(phy->chan_src_map, map->chan_src_map, CEDAR_SRC_MAP_LEN);
}

void cedar_hybrid_import(struct cedar_phy *phy,
                         const struct cedar_orig_map *map)
{
    if (map->cal_block)
        import_cal(&phy->cal, map->cal_block);
    if (map->board_block)
        import_board(&phy->board, map->board_block);
    import_rx_dc(phy, map);
    import_tx_vars(phy, map);
    import_chan_vars(phy, map);
}

/*
 * Copy-back (spec/state.md): only items the channel-change path can
 * write are exported.  Each is held in the state exactly as imported
 * until an entry point assigns it, so an untouched item goes back
 * byte for byte (flags included: they are kept as raw bytes and only
 * become 1 or 0 when set or cleared).
 */

/* Saved calibration block: current channel, 40 MHz flag, bandwidth
 * configuration are the fields the channel-change path writes. */
static void export_cal(const struct cedar_cal *cal, uint8_t *blk)
{
    blk[81] = (uint8_t)cal->channel;
    blk[82] = cal->ht40;
    blk[83] = (uint8_t)cal->bw_cfg;
}

/* TX power outputs of spec/tx_power.md sections 3 and 5. */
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

/* Synthesiser state written by the retune. */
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

void cedar_hybrid_export(const struct cedar_phy *phy,
                         const struct cedar_orig_map *map)
{
    if (map->cal_block)
        export_cal(&phy->cal, map->cal_block);
    export_tx_vars(phy, map);
    export_synth_vars(phy, map);
}
