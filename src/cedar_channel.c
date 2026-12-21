/*
 * Channel change, top level.
 *
 * What a channel change consists of on this radio, in order, and why:
 *
 *  1. Note the channel and tell the TX power loop to skip one
 *     measurement: the power detector reading in flight belongs to the
 *     old channel.
 *  2. Stop the AGC, so that the receiver does not react to the garbage
 *     it sees while the synthesiser moves (cedar_agc.c).
 *  3. Enter a critical section.  The sequencer, the frequency memory
 *     port and the I2C masters are shared with interrupt-level code,
 *     and "select an address, then read or strobe" is not atomic.
 *  4. Retune the synthesiser (cedar_synth.c).
 *  5. Change the channel width if asked to (cedar_bandwidth.c).
 *  6. Re-aim the spur notches and give the receiver the new carrier
 *     frequency (cedar_spur.c).
 *  7. Switch everything that was calibrated per channel to this
 *     channel's values: noise floor, the DC corrections at the top of
 *     the RX gain table, the RX gain offset, the TX output network's
 *     tuning capacitors and the digital TX gains (this file,
 *     cedar_gainmem.c, cedar_txpower.c).
 *  8. Leave the critical section.
 *  9. Select or deselect the channel-14 transmit filter.
 * 10. Reset the baseband, to clear state left from the old channel.
 * 11. Start the AGC again.
 *
 * Nothing is calibrated here.  Every value comes from calibration done
 * at init, which is why a channel change is quick.
 *
 * The order of the steps is exact.  The reasons given for them are our
 * reading of the sequence and are not documented anywhere.
 *
 * spec/channel_change.md sections 1, 7 and 8.
 * Written from the specifications in spec/.
 */
#include <string.h>
#include "cedar_phy.h"
#include "cedar_reg.h"

/* ------------------------------------------------------------------ */
/* Units and defaults                                                  */
/* ------------------------------------------------------------------ */

/* TX powers are in units of 0.25 dBm throughout. */
#define DEFAULT_CH14_MAX_POWER    48   /* 12 dBm */
#define DEFAULT_MAX_POWER         78   /* 19.5 dBm: the highest default
                                          target, i.e. no extra ceiling */
/* The analogue TX gain calibration is done at: the reference point
 * (gain 0) of the PA gain table. */
#define DEFAULT_PA_CODE           0x5f
#define DEFAULT_BB_GAIN           0x120
/* Top of the RX gain table: 22 + 2 entries at the highest RF gain
 * setting, 0x5c. */
#define DEFAULT_RX_BB_ENTRIES     22
#define DEFAULT_RX_TOP_RF_GAIN    0x5c
/* Register 0 of the bias block, unless the synthesiser probe at init
 * selects the other setting. */
#define DEFAULT_BIAS_VALUE        38
/* 15 dB below the tone generator's full scale. */
#define DEFAULT_TONE_ATTEN_START  60
/* Transmit filter corners, 9.5 and 19.5 MHz. */
#define DEFAULT_TX_CORNER_20      95
#define DEFAULT_TX_CORNER_40      195
/* PA code the Bluetooth power levels are derived from. */
#define DEFAULT_BT_PA_CODE        0x7a

/* Noise floor limits, in 0.25 dBm. */
#define NOISE_FLOOR_MIN           (-392)     /* -98 dBm */
#define NOISE_FLOOR_MAX           (-352)     /* -88 dBm */
#define NOISE_FLOOR_FIELD_MASK    0x3ffu     /* 10 bits, two's complement */

/* The Bluetooth RX offset is the Wi-Fi one plus the board's Bluetooth
 * term minus this constant (4.5 dB if the unit is 0.25 dB, which is
 * unverified).  Where the 18 comes from is not known. */
#define BT_RX_OFFSET_BIAS         18

/* TX output network (internal I2C block 0x6b). */
#define TXRF_REG_CAP_A            1   /* [3:0] first capacitor code */
#define TXRF_REG_CAP_BC           2   /* [3:0] second, [6:4] third */
#define TXRF_CAP_A_FIXED_BITS     0x60u  /* bits 6:5 of register 1 must
                                            stay set; what they configure
                                            is unknown */
#define TXCAP_CHANNELS_PER_GROUP  4u
#define TXCAP_GROUPS              4u
#define TXCAP_CODES_PER_GROUP     3u

/* The baseband reset is held for 1 us: 80 cycles of the 80 MHz
 * baseband clock, ample for a synchronous reset. */
#define BB_RESET_HOLD_US          1

/* Bandwidth arguments from this value up mean "keep what is set". */
#define BW_CFG_KEEP               4

/*
 * Start from the power-on state: everything zero except the few
 * values the reference library carries as non-zero initial data.
 *
 * spec/state.md.
 */
void cedar_phy_reset(struct cedar_phy *phy)
{
    memset(phy, 0, sizeof(*phy));
    phy->ch14_max_power = DEFAULT_CH14_MAX_POWER;
    phy->normal_max_power = DEFAULT_MAX_POWER;
    phy->max_power = DEFAULT_MAX_POWER;
    phy->cur_pa_code = DEFAULT_PA_CODE;
    phy->cur_bb_gain = DEFAULT_BB_GAIN;
    phy->rx_bb_entries = DEFAULT_RX_BB_ENTRIES;
    phy->rx_top_rf_gain = DEFAULT_RX_TOP_RF_GAIN;
    phy->synth_track_enabled = 1;
    phy->bias_value = DEFAULT_BIAS_VALUE;
    phy->tone_atten_start = DEFAULT_TONE_ATTEN_START;
    phy->tx_corner_20 = DEFAULT_TX_CORNER_20;
    phy->tx_corner_40 = DEFAULT_TX_CORNER_40;
    phy->bt_pa_code = DEFAULT_BT_PA_CODE;
}

/* ------------------------------------------------------------------ */
/* Section 7.4: interpolation across channels (ROM-table entry 90)     */
/* ------------------------------------------------------------------ */

/*
 * Interpolate a calibration value to a channel.
 *
 * TX calibration appears to be run on four channels only: 1, 6, 11
 * and 14 (2412, 2437, 2462 and 2484 MHz).  anchors[0..3] hold a value
 * for each, and everything between is interpolated linearly in
 * frequency.  Channels 1..11 are 5 MHz apart with five channels
 * between anchors, hence the "/ 5".  Channel 14 is 22 MHz above
 * channel 11 while channels 12 and 13 are 5 and 10 MHz above it, hence
 * the weight 5 * (channel - 11) / 22.
 *
 * Integer division truncating toward zero; the result is cut to 8
 * bits.  The unit is whatever the anchors are in.
 *
 * ROM-table entry 90 (rom_set_chan_cal_interp),
 * int8_t (int8_t *, uint8_t).
 */
CEDAR_RAM_ALWAYS
int8_t cedar_rom90_chan_interp(int8_t *anchors, uint8_t channel)
{
    const int8_t *d = anchors;
    int ch = channel;
    int v;

    /* Channel 0 is outside spec/state.md "Value ranges"; it simply
     * takes the first formula. */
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
/* ------------------------------------------------------------------ */

/*
 * Tune the transmitter's output network for a channel.
 *
 * values: twelve capacitor codes, three for each of four channel
 * groups (channels 1..3, 4..7, 8..11, 12..14).  They appear to be
 * found at init by maximising the detected power of a test tone; the
 * network is broad, so one setting per 20 MHz or so is enough.
 *
 * ROM-table entry 91 (rom_set_txcap_reg), void (uint8_t *, uint8_t).
 */
CEDAR_RAM_ALWAYS
void cedar_rom91_set_txcap_reg(uint8_t *values, uint8_t channel)
{
    unsigned g = channel / TXCAP_CHANNELS_PER_GROUP;
    const uint8_t *d;

    /* Channels above 14 are outside spec/state.md "Value ranges";
     * the clamp is only for memory safety. */
    if (g > TXCAP_GROUPS - 1u)
        g = TXCAP_GROUPS - 1u;
    d = &values[TXCAP_CODES_PER_GROUP * g];

    cedar_hal_i2c_write(CEDAR_I2C_TXRF, CEDAR_I2C_TXRF_HOST,
                        TXRF_REG_CAP_A,
                        (uint8_t)(d[0] | TXRF_CAP_A_FIXED_BITS));
    cedar_hal_i2c_write(CEDAR_I2C_TXRF, CEDAR_I2C_TXRF_HOST,
                        TXRF_REG_CAP_BC,
                        (uint8_t)(((unsigned)d[2] << 4) | d[1]));
}

/* ------------------------------------------------------------------ */
/* Section 7.1: set noise floor (ROM-table entry 33)                   */
/* ------------------------------------------------------------------ */

/*
 * Tell the receiver what noise floor to assume.
 *
 * noise: in 0.25 dBm.  The noise floor is the reference from which
 * the receiver appears to derive its detection and clear-channel
 * levels and to report RSSI.  It is clamped to -98..-88 dBm: thermal
 * noise in 20 MHz is -101 dBm, so a healthy receiver reads in the
 * mid -90s, and the upper limit keeps a measurement spoilt by another
 * station's transmission from desensitising the receiver by more than
 * 10 dB.
 *
 * ROM-table entry 33 (rom_set_noise_floor), void (int16_t), plus the
 * state.
 */
CEDAR_RAM_ALWAYS
void cedar_rom33_set_noise_floor(struct cedar_phy *phy, int16_t noise)
{
    if (noise < NOISE_FLOOR_MIN)
        noise = NOISE_FLOOR_MIN;
    else if (noise > NOISE_FLOOR_MAX)
        noise = NOISE_FLOOR_MAX;

    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, CEDAR_NOISE_FLOOR_VALUE,
                        (uint32_t)(int32_t)noise & NOISE_FLOOR_FIELD_MASK);
    /* A second, separate update, as in the reference. */
    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, CEDAR_NOISE_FLOOR_USE_SW, 1);

    /* The sensitivity thresholds are distances above the noise floor,
     * so a requested sensitivity has to be applied again whenever the
     * floor moves. */
    if (phy->cca_correction != 0)
        cedar_set_rx_sense(phy, phy->cca_correction);
}

/* ------------------------------------------------------------------ */
/* Section 7.2: RX gain compensation                                   */
/* ------------------------------------------------------------------ */

/* The board gives one receive correction per third of the band:
 * group 0 for channels 1..3, 1 for 4..8, 2 for 9..14.  Channels
 * outside 1..14 are outside spec/state.md "Value ranges". */
CEDAR_RAM_WAKE
static unsigned rx_channel_group(int channel)
{
    if (channel <= 3)
        return 0;
    return channel <= 8 ? 1 : 2;
}

/*
 * Load the receive gain (RSSI) offset for the current channel.
 *
 * The front end's gain varies a little over the band; the board's
 * init data corrects for it per channel group.  The same correction
 * goes to what appear to be three receivers: OFDM, 802.11b and, with
 * an extra board term, Bluetooth.  The unit is most likely 0.25 dB,
 * unverified.
 *
 * offset: added to the board value.  It appears to let a mode that
 * deliberately gives up front-end gain tell the baseband how much; a
 * channel change always passes 0.
 *
 * spec/channel_change.md section 7.2.
 */
CEDAR_RAM_WAKE
void cedar_rx_gain_compensate(struct cedar_phy *phy, int8_t offset)
{
    unsigned g = rx_channel_group(phy->cal.channel);
    int v = phy->board.rx_comp[g] + offset;

    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_OFDM,
                        CEDAR_RX_OFFSET_OFDM_VALUE, (uint32_t)v & 0xffu);
    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_11B,
                        CEDAR_RX_OFFSET_11B_VALUE, (uint32_t)v & 0xffu);
    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_BT, CEDAR_RX_OFFSET_BT_VALUE,
                        (uint32_t)(phy->board.bt_rx_offset[g] + v
                                   - BT_RX_OFFSET_BIAS)
                        & 0xffu);
}

/* ------------------------------------------------------------------ */
/* Section 7: per-channel settings                                     */
/* ------------------------------------------------------------------ */

/*
 * Move every per-channel calibrated quantity to its value for the new
 * channel.
 *
 * When the PHY is being re-enabled after modem sleep ("initialised"
 * and "re-entry" both set) the gain memory and the digital gain
 * registers have kept their contents and the PHY wakes on the channel
 * it slept on, so those two rewrites are skipped.
 */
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

/*
 * Pulse the baseband reset.  Register contents evidently survive it
 * (the settings just written are still in force afterwards); it most
 * likely clears only state machines and filter history from the old
 * channel.
 */
void cedar_bb_reset(void)
{
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_RESET, 1);
    cedar_hal_delay_us(BB_RESET_HOLD_US);
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_RESET, 0);
}

/* ------------------------------------------------------------------ */
/* Section 1: chip_v7_set_chan_nomac                                   */
/* ------------------------------------------------------------------ */

/*
 * Bandwidth step of the channel set.  A new configuration is applied
 * and remembered; the same one again costs nothing.  The "keep" values
 * re-apply the current configuration without changing it: a way for
 * internal callers to retune without touching the bandwidth.
 */
static void update_bandwidth(struct cedar_phy *phy, int8_t bw_cfg)
{
    if (bw_cfg >= BW_CFG_KEEP) {
        cedar_bw_apply(phy, phy->cal.bw_cfg);
    } else if (bw_cfg != phy->cal.bw_cfg) {
        cedar_bw_apply(phy, bw_cfg);
        phy->cal.bw_cfg = bw_cfg;
    }
}

/*
 * Change channel (exported as chip_v7_set_chan_nomac; "nomac" most
 * likely because stopping and restarting the MAC is left to the
 * caller).
 *
 * channel: 1..14; for a 40 MHz channel the centre channel, primary
 * plus or minus 2.  bw_cfg: 0 = 20 MHz, 2 = 40 MHz with the secondary
 * above, 3 = 40 MHz with the secondary below, 1 = 40 MHz clocking with
 * a 20 MHz signal (purpose unknown), 4 and up = keep.
 */
void cedar_set_channel(struct cedar_phy *phy, uint8_t channel_arg,
                       uint8_t bw_cfg_arg)
{
    /* Both arguments arrive as 8-bit values and are treated as signed. */
    int8_t channel = (int8_t)channel_arg;
    int8_t bw_cfg = (int8_t)bw_cfg_arg;
    uint32_t level;
    uint16_t freq;

    /* A read of what is most likely the MAC's microsecond counter,
     * whose value is thrown away: a time stamp left over from timing
     * code in the reference.  It has no effect on the hardware but it
     * is a bus access, so it is kept.  A plain load, not the protected
     * read. */
    (void)cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER);
    phy->cal.channel = channel;
    phy->skip_power_detect_once = 1;

    cedar_agc_disable();
    level = cedar_hal_enter_critical();
    freq = cedar_synth_retune(phy, channel, phy->board.xtal_sel,
                              phy->freq_offset);
    update_bandwidth(phy, bw_cfg);
    /* The spur code gets the argument as passed, "keep" values
     * included; see cedar_rom25_spur_coef_cfg(). */
    (void)cedar_rom25_spur_coef_cfg(phy, channel, freq, bw_cfg);
    cedar_channel_settings(phy, channel);
    cedar_hal_exit_critical(level);

    /* Outside the critical section: this ends in a full recomputation
     * of the TX gains, which is long. */
    if (phy->ch14_filter_en)
        cedar_ch14_filter(phy, channel == 14);
    cedar_bb_reset();
    cedar_agc_enable();
}

/*
 * phy_change_channel_nomac: the channel change as the stock Wi-Fi
 * library asks for it, by frequency.  The frequency is turned into a
 * channel number by the rule of the ROM's rom_mhz2ieee for the 2.4 GHz
 * band, and the rest is cedar_set_channel().  "nomac" most likely
 * says that stopping and restarting the MAC is the caller's business.
 * The two flags are not used; they look like leftovers of a variant
 * that does handle the MAC.  Always returns 0.
 *
 * Nothing is checked: a frequency that is not one of the fourteen
 * channels' gives whatever channel number the rule makes of it.
 *
 * spec/standalone.md 1.4.2.
 */
int cedar_phy_change_channel_nomac(struct cedar_phy *phy, uint16_t freq_mhz,
                                   bool home, bool reset, int8_t bw_cfg)
{
    int ch;

    (void)home;
    (void)reset;
    if (freq_mhz == 2484)
        ch = 14;
    else if (freq_mhz < 2484)
        ch = ((int)freq_mhz - 2407) / 5;
    else
        ch = ((int)freq_mhz - 2512) / 20 + 15;
    cedar_set_channel(phy, (uint8_t)ch, (uint8_t)bw_cfg);
    return 0;
}
