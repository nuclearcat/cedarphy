/*
 * Channel change: top level, per-channel settings, baseband reset.
 * spec/channel_change.md sections 1, 7 and 8.
 */
#include <string.h>
#include "cedar_phy.h"
#include "cedar_reg.h"

#define TXCAP_HOST 2u

/* spec/state.md: zero everything, then the non-zero initial values. */
void cedar_phy_reset(struct cedar_phy *phy)
{
    memset(phy, 0, sizeof(*phy));
    phy->ch14_max_power = 48;
    phy->normal_max_power = 78;
    phy->max_power = 78;
    phy->cur_pa_code = 0x5f;
    phy->cur_bb_gain = 0x120;
    phy->rx_bb_entries = 22;
    phy->rx_top_rf_gain = 0x5c;
}

/* ------------------------------------------------------------------ */
/* Section 7.4: interpolation across channels (ROM-table entry 90)     */
/* int8_t (int8_t *, uint8_t)                                          */
/* ------------------------------------------------------------------ */

int8_t cedar_rom90_chan_interp(int8_t *anchors, uint8_t channel)
{
    const int8_t *d = anchors;
    int ch = channel;
    int v;

    /* SPEC-GAP: spec/channel_change.md section 7.4 starts at channel
     * 1; channel 0 is not specified and takes the first formula here. */
    if (ch <= 6)
        v = d[0] + (d[1] - d[0]) * (ch - 1) / 5;
    else if (ch <= 11)
        v = d[1] + (d[2] - d[1]) * (ch - 6) / 5;
    else if (ch <= 13)
        v = d[2] + (d[3] - d[2]) * (ch - 11) * 5 / 22;
    else
        v = d[3];
    return (int8_t)(uint8_t)(unsigned)v;
}

/* ------------------------------------------------------------------ */
/* Section 7.3: TX capacitor registers (ROM-table entry 91)            */
/* void (uint8_t *, uint8_t)                                           */
/* ------------------------------------------------------------------ */

void cedar_rom91_set_txcap_reg(uint8_t *values, uint8_t channel)
{
    unsigned g = channel / 4u;
    const uint8_t *d;

    /* SPEC-GAP: spec/channel_change.md section 7.3 has twelve bytes,
     * groups 0..3; a channel of 16 or more would index past them and
     * is not specified.  The last group is used. */
    if (g > 3)
        g = 3;
    d = &values[3u * g];

    cedar_hal_i2c_write(CEDAR_I2C_TXCAP, TXCAP_HOST, 1,
                        (uint8_t)(d[0] | 0x60u));
    cedar_hal_i2c_write(CEDAR_I2C_TXCAP, TXCAP_HOST, 2,
                        (uint8_t)(((unsigned)d[2] << 4) | d[1]));
}

/* ------------------------------------------------------------------ */
/* Section 7.1: set noise floor (ROM-table entry 33)                   */
/* void (int16_t), plus the state                                      */
/* ------------------------------------------------------------------ */

/*
 * RX sensitivity: DELIBERATELY NOT IMPLEMENTED.
 * spec/rx_gain.md "RX sensitivity" and spec/channel_change.md 7.1 step
 * 4: unreachable in the target firmware and not specified.  This stub
 * marks where it would be called.
 */
static void rx_sensitivity_unspecified(struct cedar_phy *phy,
                                       int8_t correction)
{
    (void)phy;
    (void)correction;
}

void cedar_rom33_set_noise_floor(struct cedar_phy *phy, int16_t noise)
{
    if (noise < -392)
        noise = -392;
    else if (noise > -352)
        noise = -352;

    cedar_reg_set_field(CEDAR_REG_NOISE, 14, 5,
                        (uint32_t)(int32_t)noise & 0x3ffu);
    cedar_reg_set_field(CEDAR_REG_NOISE, 4, 4, 1);

    if (phy->cca_correction != 0)
        rx_sensitivity_unspecified(phy, phy->cca_correction);
}

/* ------------------------------------------------------------------ */
/* Section 7.2: RX gain compensation                                   */
/* ------------------------------------------------------------------ */

/* Channel group: 0 for 1..3, 1 for 4..8, 2 for 9..14.
 * SPEC-GAP: spec/channel_change.md section 7.2 does not give the
 * group of a current channel outside 1..14; below 1 falls in group 0
 * and above 14 in group 2 here. */
static unsigned rx_channel_group(int channel)
{
    if (channel <= 3)
        return 0;
    return channel <= 8 ? 1 : 2;
}

void cedar_rx_gain_compensate(struct cedar_phy *phy, int8_t offset)
{
    unsigned g = rx_channel_group(phy->cal.channel);
    int v = phy->board.rx_comp[g] + offset;

    cedar_reg_set_field(CEDAR_REG_RXCOMP1, 7, 0, (uint32_t)v & 0xffu);
    cedar_reg_set_field(CEDAR_REG_RXCOMP2, 31, 24, (uint32_t)v & 0xffu);
    cedar_reg_set_field(CEDAR_REG_RXCOMP3, 16, 9,
                        (uint32_t)(phy->board.bt_rx_offset[g] + v - 18)
                        & 0xffu);
}

/* ------------------------------------------------------------------ */
/* Section 7: per-channel settings                                     */
/* ------------------------------------------------------------------ */

void cedar_channel_settings(struct cedar_phy *phy, int8_t channel)
{
    bool reenabling = phy->initialised && phy->reentry;

    cedar_rom33_set_noise_floor(phy, phy->cal.rx_noise);
    if (!reenabling)
        cedar_rx_gain_rewrite_top(phy);
    cedar_rx_gain_compensate(phy, 0);
    cedar_rom91_set_txcap_reg(phy->cal.tx_cap, (uint8_t)channel);
    if (!reenabling)
        (void)cedar_tx_digital_gain(phy, channel);
}

/* ------------------------------------------------------------------ */
/* Section 8: baseband reset                                           */
/* ------------------------------------------------------------------ */

void cedar_bb_reset(void)
{
    cedar_reg_set_field(CEDAR_REG_BBRST, 0, 0, 1);
    cedar_hal_delay_us(1);
    cedar_reg_set_field(CEDAR_REG_BBRST, 0, 0, 0);
}

/* ------------------------------------------------------------------ */
/* Section 1: chip_v7_set_chan_nomac                                   */
/* ------------------------------------------------------------------ */

/* Step 5: bandwidth. */
static void update_bandwidth(struct cedar_phy *phy, int8_t bw_cfg)
{
    if (bw_cfg >= 4) {
        cedar_bw_apply(phy, phy->cal.bw_cfg);
    } else if (bw_cfg != phy->cal.bw_cfg) {
        cedar_bw_apply(phy, bw_cfg);
        phy->cal.bw_cfg = bw_cfg;
    }
}

void cedar_set_channel(struct cedar_phy *phy, uint8_t channel_arg,
                       uint8_t bw_cfg_arg)
{
    /* Both arguments arrive as 8-bit values and are treated as signed. */
    int8_t channel = (int8_t)channel_arg;
    int8_t bw_cfg = (int8_t)bw_cfg_arg;
    uint32_t level;
    uint16_t freq;

    (void)cedar_hal_reg_read_raw(CEDAR_REG_PROBE);   /* value unused */
    phy->cal.channel = channel;
    phy->skip_power_detect_once = true;

    cedar_agc_disable();
    level = cedar_hal_enter_critical();
    freq = cedar_synth_retune(phy, channel, phy->board.xtal_sel,
                              phy->freq_offset);
    update_bandwidth(phy, bw_cfg);
    (void)cedar_rom25_spur_coef_cfg(phy, channel, freq, bw_cfg);
    cedar_channel_settings(phy, channel);
    cedar_hal_exit_critical(level);

    if (phy->ch14_filter_en)
        cedar_ch14_filter(phy, channel == 14);
    cedar_bb_reset();
    cedar_agc_enable();
}
