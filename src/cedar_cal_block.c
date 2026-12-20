/*
 * Packing and unpacking of the saved calibration block.
 *
 * All multi-byte values are little-endian and are accessed bytewise,
 * so nothing here depends on alignment or on the host's byte order.
 *
 * spec/state.md, spec/cal_data.md section 1.1.
 * Written from the specifications in spec/.
 */
#include <string.h>
#include "cedar_cal_block.h"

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

static int16_t s16(const uint8_t *p)
{
    return (int16_t)get16(p);
}

/* The saved calibration block: results of the init-time calibrations
 * and the radio's current channel and width. */
void cedar_cal_block_load(struct cedar_cal *cal, const uint8_t *blk)
{
    cal->done_flags = get32(blk + CAL_DONE_FLAGS);
    for (unsigned i = 0; i < 4; i++)
        cal->backoff_anchor[i] = s16(blk + CAL_BACKOFF_ANCHOR + 2 * i);
    for (unsigned g = 0; g < 5; g++)
        for (unsigned i = 0; i < 4; i++)
            cal->tx_dc[g][i] = get16(blk + CAL_TX_DC + 2 * (4 * g + i));
    for (unsigned i = 0; i < 2; i++)
        cal->tx_iq[i] = get16(blk + CAL_TX_IQ + 2 * i);
    for (unsigned i = 0; i < 4; i++)
        cal->rx_iq[i] = get16(blk + CAL_RX_IQ + 2 * i);
    memcpy(cal->tx_cap, blk + CAL_TX_CAP, 12);
    cal->loopback_iq = get16(blk + CAL_LOOPBACK_IQ);
    cal->rx_noise = s16(blk + CAL_RX_NOISE);
    cal->rc_raw = blk[CAL_RC_RAW];
    cal->channel = (int8_t)blk[CAL_CHANNEL];
    cal->ht40 = blk[CAL_HT40];
    cal->bw_cfg = (int8_t)blk[CAL_BW_CFG];
    memcpy(cal->filter_cap, blk + CAL_FILTER_CAP, 4);
    memcpy(cal->bt_filter_cap, blk + CAL_BT_FILTER_CAP, 2);
    memcpy(cal->level_target, blk + CAL_LEVEL_TARGET, CEDAR_NUM_LEVELS);
    for (unsigned j = 0; j < 4; j++)
        for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
            cal->tx_atten[j][k] =
                (int8_t)blk[CAL_TX_ATTEN + CEDAR_NUM_LEVELS * j + k];
    memcpy(cal->bt_pa_level, blk + CAL_BT_PA_LEVEL, 8);
    memcpy(cal->bt_atten_level, blk + CAL_BT_ATTEN_LEVEL, 8);
    cal->bt_tx_atten = blk[CAL_BT_TX_ATTEN];
    for (unsigned i = 0; i < 5; i++)
        cal->bt_atten_diff[i] = (int8_t)blk[CAL_BT_ATTEN_DIFF + i];
    cal->bt_bb_gain = get16(blk + CAL_BT_BB_GAIN);
    for (unsigned i = 0; i < 3; i++)
        cal->bt_tx_iq[i] = get16(blk + CAL_BT_TX_IQ + 2 * i);
    for (unsigned r = 0; r < 3; r++)
        for (unsigned i = 0; i < 4; i++)
            cal->bt_tx_dc[r][i] =
                get16(blk + CAL_BT_TX_DC + 2 * (4 * r + i));
    cal->rx_gain_max = blk[CAL_RX_GAIN_MAX];
    cal->rx_gain_max_bt = blk[CAL_RX_GAIN_MAX_BT];
    cal->noise_est = s16(blk + CAL_NOISE_EST);
    cal->track_acc = s16(blk + CAL_TRACK_ACC);
    cal->track_atten = s16(blk + CAL_TRACK_ATTEN);
    cal->track_power = (int8_t)blk[CAL_TRACK_POWER];
    cal->track_power2 = (int8_t)blk[CAL_TRACK_POWER2];
    cal->cal_pa_code = get16(blk + CAL_ANALOG_GAIN);
    cal->cal_bb_gain = get16(blk + CAL_ANALOG_GAIN + 2);
    cal->cal_temp_code = blk[CAL_TEMP_CODE];
    cal->supply_corr = (int8_t)blk[CAL_SUPPLY_CORR];
    cal->supply_reading = get16(blk + CAL_SUPPLY_READING);
}

void cedar_cal_block_store(const struct cedar_cal *cal, uint8_t *blk)
{
    blk[CAL_DONE_FLAGS] = (uint8_t)cal->done_flags;
    blk[CAL_DONE_FLAGS + 1] = (uint8_t)(cal->done_flags >> 8);
    blk[CAL_DONE_FLAGS + 2] = (uint8_t)(cal->done_flags >> 16);
    blk[CAL_DONE_FLAGS + 3] = (uint8_t)(cal->done_flags >> 24);
    for (unsigned i = 0; i < 4; i++)
        put16(blk + CAL_BACKOFF_ANCHOR + 2 * i,
              (uint16_t)cal->backoff_anchor[i]);
    for (unsigned g = 0; g < 5; g++)
        for (unsigned i = 0; i < 4; i++)
            put16(blk + CAL_TX_DC + 2 * (4 * g + i), cal->tx_dc[g][i]);
    for (unsigned i = 0; i < 2; i++)
        put16(blk + CAL_TX_IQ + 2 * i, cal->tx_iq[i]);
    for (unsigned i = 0; i < 4; i++)
        put16(blk + CAL_RX_IQ + 2 * i, cal->rx_iq[i]);
    memcpy(blk + CAL_TX_CAP, cal->tx_cap, 12);
    put16(blk + CAL_LOOPBACK_IQ, cal->loopback_iq);
    put16(blk + CAL_RX_NOISE, (uint16_t)cal->rx_noise);
    blk[CAL_RC_RAW] = cal->rc_raw;
    blk[CAL_CHANNEL] = (uint8_t)cal->channel;
    blk[CAL_HT40] = cal->ht40;
    blk[CAL_BW_CFG] = (uint8_t)cal->bw_cfg;
    memcpy(blk + CAL_FILTER_CAP, cal->filter_cap, 4);
    memcpy(blk + CAL_BT_FILTER_CAP, cal->bt_filter_cap, 2);
    memcpy(blk + CAL_LEVEL_TARGET, cal->level_target, CEDAR_NUM_LEVELS);
    for (unsigned j = 0; j < 4; j++)
        for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
            blk[CAL_TX_ATTEN + CEDAR_NUM_LEVELS * j + k] =
                (uint8_t)cal->tx_atten[j][k];
    memcpy(blk + CAL_BT_PA_LEVEL, cal->bt_pa_level, 8);
    memcpy(blk + CAL_BT_ATTEN_LEVEL, cal->bt_atten_level, 8);
    blk[CAL_BT_TX_ATTEN] = cal->bt_tx_atten;
    for (unsigned i = 0; i < 5; i++)
        blk[CAL_BT_ATTEN_DIFF + i] = (uint8_t)cal->bt_atten_diff[i];
    put16(blk + CAL_BT_BB_GAIN, cal->bt_bb_gain);
    for (unsigned i = 0; i < 3; i++)
        put16(blk + CAL_BT_TX_IQ + 2 * i, cal->bt_tx_iq[i]);
    for (unsigned r = 0; r < 3; r++)
        for (unsigned i = 0; i < 4; i++)
            put16(blk + CAL_BT_TX_DC + 2 * (4 * r + i),
                  cal->bt_tx_dc[r][i]);
    blk[CAL_RX_GAIN_MAX] = cal->rx_gain_max;
    blk[CAL_RX_GAIN_MAX_BT] = cal->rx_gain_max_bt;
    put16(blk + CAL_NOISE_EST, (uint16_t)cal->noise_est);
    put16(blk + CAL_TRACK_ACC, (uint16_t)cal->track_acc);
    put16(blk + CAL_TRACK_ATTEN, (uint16_t)cal->track_atten);
    blk[CAL_TRACK_POWER] = (uint8_t)cal->track_power;
    blk[CAL_TRACK_POWER2] = (uint8_t)cal->track_power2;
    put16(blk + CAL_ANALOG_GAIN, cal->cal_pa_code);
    put16(blk + CAL_ANALOG_GAIN + 2, cal->cal_bb_gain);
    blk[CAL_TEMP_CODE] = cal->cal_temp_code;
    blk[CAL_SUPPLY_CORR] = (uint8_t)cal->supply_corr;
    put16(blk + CAL_SUPPLY_READING, cal->supply_reading);
}
