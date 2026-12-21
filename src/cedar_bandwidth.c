/*
 * Channel width (20 or 40 MHz) and the channel-14 transmit filter.
 *
 * Changing the channel width touches four things:
 *  - the baseband's clocking: a 40 MHz channel runs the converters and
 *    the FFT at twice the sample rate;
 *  - the analogue channel filters, active RC low-pass filters after the
 *    mixers whose corner is set by a switched-capacitor bank;
 *  - a few transmit timing constants that are counted in sample-clock
 *    ticks and so change with the clock;
 *  - telling the receiver which half of a 40 MHz channel is the primary.
 *
 * The capacitor codes come from an RC calibration done at init, which
 * measures how far this chip's resistors and capacitors are from
 * nominal.  It yields four codes F[0..3]: transmit and receive filter
 * for 20 MHz, transmit and receive filter for 40 MHz.  The corners
 * they are computed for appear to be 9.5 MHz and 19.5 MHz, just under
 * half the channel width.  More capacitance means a lower corner.
 *
 * The same analogue transmit filter is narrowed for channel 14, which
 * exists only in Japan, allows 802.11b only and has a tighter spectral
 * mask than channels 1..13; a lower power ceiling goes with it.
 *
 * Field meanings, and the picture of the analogue filters given here,
 * are inferred from use; see cedar_reg.h for how sure each one is.
 *
 * spec/bandwidth.md and spec/channel_change.md section 9.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* ------------------------------------------------------------------ */
/* Bandwidth configurations                                            */
/* ------------------------------------------------------------------ */

/* The configuration number a MAC passes with the channel.  For the two
 * real 40 MHz forms the channel passed is the centre of the 40 MHz
 * channel: primary plus or minus 2 channel numbers (10 MHz). */
#define BW_CFG_20           0   /* 20 MHz */
#define BW_CFG_20_IN_40     1   /* 40 MHz clocking, 20 MHz signal centred
                                   on the carrier, 20 MHz filters; what it
                                   is for is unknown (a MAC never asks for
                                   it) */
#define BW_CFG_40_ABOVE     2   /* 40 MHz, secondary above (HT40+) */
#define BW_CFG_40_BELOW     3   /* 40 MHz, secondary below (HT40-) */

/* ------------------------------------------------------------------ */
/* Baseband filter block (internal I2C block 0x67)                     */
/* ------------------------------------------------------------------ */

#define FILT_REG_RX_CAP_A   1   /* receive filter capacitor codes; */
#define FILT_REG_RX_CAP_B   2   /* two registers, probably two stages */
#define FILT_REG_TX_CAP_A   3   /* transmit filter capacitor codes, */
#define FILT_REG_TX_CAP_B   4   /* [6:0] */
#define FILT_REG_RANGE      9   /* coarse bandwidth switch */
#define FILT_REG_FIXED      10  /* always 16; purpose unknown */

/* Bit 7 accompanies every receive code; our best guess is "use the
 * written code" rather than a built-in default. */
#define FILT_RX_CAP_VALID   0x80u
/* The two range values differ only in bit 6, which appears to select
 * the narrow (20 MHz) range.  The other bits are fixed; purpose
 * unknown. */
#define FILT_RANGE_20MHZ    0x71u
#define FILT_RANGE_40MHZ    0x31u
#define FILT_FIXED_VALUE    16u
#define FILT_TX_CAP_FIELD_MSB 6
#define FILT_TX_CAP_FIELD_LSB 0

/* Offsets applied to the calibrated codes.  The transmit filter's two
 * registers are staggered by 2 at 20 MHz and by 1 at 40 MHz.  The
 * receive filter gets a little more capacitance than nominal at
 * 20 MHz (a slightly narrower filter) and a little less, staggered,
 * at 40 MHz.  The reasons are not established; adjacent-channel
 * rejection and passband flatness are our best guesses. */
#define TX20_CAP_STAGGER    2u   /* first TX register = F[0] - 2 */
#define TX40_CAP_STAGGER    1u   /* first TX register = F[2] - 1 */
#define RX20_CAP_EXTRA      10u  /* both RX registers = F[1] + 10 */
#define RX40_CAP_A_LESS     9u   /* first RX register = F[3] - 9 */
#define RX40_CAP_B_LESS     4u   /* second RX register = F[3] - 4 */

/* Channel 14: fixed, uncalibrated transmit filter codes.  A calibrated
 * 20 MHz code is expected to be somewhere around 64, so 78 is roughly
 * a fifth more capacitance and a correspondingly narrower filter
 * (unverified). */
#define CH14_TX_CAP_A       76u
#define CH14_TX_CAP_B       78u

/* ------------------------------------------------------------------ */
/* Transmit timing                                                     */
/* ------------------------------------------------------------------ */

/* Three delays that appear to line up analogue events (PA enable,
 * TX/RX switch) with the digital transmit chain, in ticks of the
 * sample clock.  Which event each one times, and why the third gets
 * smaller at 40 MHz, has not been established. */
#define TX_DELAY_A_20MHZ    100u
#define TX_DELAY_A_40MHZ    135u
#define TX_DELAY_B_20MHZ    100u
#define TX_DELAY_B_40MHZ    240u
#define TX_TIMING_20MHZ     30u
#define TX_TIMING_40MHZ     20u

/* Bluetooth inter-frame timing.  The two values differ by 40, which is
 * exactly the front-end TX delay the public phy_get_fetx_delay()
 * reports when that delay is not bypassed, so the field appears to
 * compensate for it. */
#define BT_IFS_FETX_BYPASSED 1020u
#define BT_IFS_FETX_ACTIVE   980u

/* I2C values are 8 bits wide; arithmetic on the codes wraps. */
CEDAR_RAM_WAKE
static void filt_write(uint8_t reg, unsigned value)
{
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, reg,
                        (uint8_t)value);
}

/*
 * Switch the baseband clocking between 20 MHz (0) and 40 MHz
 * (non-zero) operation.  The field sits in the system (DPORT) block
 * next to the baseband reset, presumably because it controls clocks
 * rather than signal processing.
 *
 * spec/bandwidth.md section 2.  ROM-table entry 28
 * (rom_bb_bss_cbw40_dig), void (int).
 */
CEDAR_RAM_WAKE
void cedar_rom28_bss_cbw40_dig(int on)
{
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_CLOCK_MODE,
                        on ? CEDAR_BB_CLOCK_40MHZ : CEDAR_BB_CLOCK_20MHZ);
}

/*
 * "20-in-40" select: a 20 MHz signal centred on the carrier while the
 * baseband is clocked for 40 MHz, as opposed to sitting in the upper
 * or lower half.  One bit on the MAC/transmit side, one in the
 * receiver.
 *
 * spec/bandwidth.md section 5.  ROM-table entry 29 (rom_cbw2040_cfg),
 * void (bool).
 */
CEDAR_RAM_WAKE
void cedar_rom29_cbw2040_cfg(bool on)
{
    cedar_reg_set_field(CEDAR_REG_MAC_BW, CEDAR_MAC_BW_TX_HT20_CENTRED,
                        on ? 1 : 0);
    cedar_reg_set_field(CEDAR_REG_BB_TOP, CEDAR_BB_TOP_RX_HT20_CENTRED,
                        on ? 1 : 0);
}

/*
 * Set the analogue channel filters for a 20 or 40 MHz channel from the
 * calibrated capacitor codes.
 *
 * The order of the six writes (transmit codes first, the range switch
 * last) is that of the reference; no reason for it is known.
 *
 * spec/bandwidth.md section 3.
 */
CEDAR_RAM_WAKE
void cedar_bw_analog_filter(struct cedar_phy *phy, bool ht40)
{
    /* F[0], F[1]: transmit and receive code for 20 MHz;
     * F[2], F[3]: the same for 40 MHz. */
    const uint8_t *f = phy->cal.filter_cap;

    if (!ht40) {
        filt_write(FILT_REG_TX_CAP_A, (unsigned)f[0] - TX20_CAP_STAGGER);
        filt_write(FILT_REG_TX_CAP_B, f[0]);
        filt_write(FILT_REG_FIXED, FILT_FIXED_VALUE);
        filt_write(FILT_REG_RX_CAP_A,
                   ((unsigned)f[1] + RX20_CAP_EXTRA) | FILT_RX_CAP_VALID);
        filt_write(FILT_REG_RX_CAP_B,
                   ((unsigned)f[1] + RX20_CAP_EXTRA) | FILT_RX_CAP_VALID);
        filt_write(FILT_REG_RANGE, FILT_RANGE_20MHZ);
    } else {
        filt_write(FILT_REG_TX_CAP_A, (unsigned)f[2] - TX40_CAP_STAGGER);
        filt_write(FILT_REG_TX_CAP_B, f[2]);
        filt_write(FILT_REG_FIXED, FILT_FIXED_VALUE);
        filt_write(FILT_REG_RX_CAP_A,
                   ((unsigned)f[3] - RX40_CAP_A_LESS) | FILT_RX_CAP_VALID);
        filt_write(FILT_REG_RX_CAP_B,
                   ((unsigned)f[3] - RX40_CAP_B_LESS) | FILT_RX_CAP_VALID);
        filt_write(FILT_REG_RANGE, FILT_RANGE_40MHZ);
    }
}

/*
 * Rewrite the transmit timing constants for the new sample rate, then
 * re-derive the Bluetooth inter-frame timing from the "front-end TX
 * delay bypassed" status.  Why the Bluetooth value is refreshed here is
 * not known; possibly the registers just written share hardware with
 * it.
 *
 * spec/bandwidth.md section 4.
 */
CEDAR_RAM_WAKE
void cedar_bw_tx_delay(bool ht40)
{
    uint32_t fetx;

    cedar_reg_set_field(CEDAR_REG_TX_DELAY_A, CEDAR_TX_DELAY_A_TICKS,
                        ht40 ? TX_DELAY_A_40MHZ : TX_DELAY_A_20MHZ);
    cedar_reg_set_field(CEDAR_REG_TX_DELAY_B, CEDAR_TX_DELAY_B_TICKS,
                        ht40 ? TX_DELAY_B_40MHZ : TX_DELAY_B_20MHZ);
    cedar_reg_set_field(CEDAR_REG_BB_TOP, CEDAR_BB_TOP_TX_TIMING,
                        ht40 ? TX_TIMING_40MHZ : TX_TIMING_20MHZ);

    fetx = cedar_hal_reg_read(CEDAR_REG_FETX_STATUS);
    cedar_reg_set_field(CEDAR_REG_BT_IFS, CEDAR_BT_IFS_TIMING,
                        (fetx & CEDAR_FETX_DELAY_BYPASSED)
                        ? BT_IFS_FETX_BYPASSED : BT_IFS_FETX_ACTIVE);
}

/*
 * Apply a bandwidth configuration, 0..3 (see BW_CFG_ above).
 *
 * The "40 MHz mode" flag is remembered because other procedures (the
 * channel-14 filter here, sleep and wake elsewhere) need to know which
 * filter codes are in force.  Note that it is also set for
 * configuration 1, which keeps the 20 MHz filters.
 *
 * spec/bandwidth.md section 1.
 */
CEDAR_RAM_WAKE
void cedar_bw_apply(struct cedar_phy *phy, int8_t cfg)
{
    if (cfg == BW_CFG_20) {
        phy->cal.ht40 = 0;
        cedar_rom28_bss_cbw40_dig(0);
        cedar_bw_analog_filter(phy, false);
        cedar_bw_tx_delay(false);
        cedar_reg_set_field(CEDAR_REG_RX_HALVES, CEDAR_RX_HALVES_ENABLE,
                            CEDAR_RX_HALVES_20MHZ);
        return;
    }

    phy->cal.ht40 = 1;
    cedar_rom28_bss_cbw40_dig(1);
    if (cfg == BW_CFG_20_IN_40) {
        cedar_rom29_cbw2040_cfg(true);
        cedar_bw_analog_filter(phy, false);
    } else {
        cedar_rom29_cbw2040_cfg(false);
        cedar_bw_analog_filter(phy, true);
    }
    /* With the secondary below, the primary is the upper half.  The
     * receiver presumably needs this to find the legacy preamble. */
    cedar_reg_set_field(CEDAR_REG_NRX_PRIMARY, CEDAR_NRX_PRIMARY_UPPER,
                        cfg == BW_CFG_40_BELOW ? 1 : 0);
    cedar_bw_tx_delay(true);
    cedar_reg_set_field(CEDAR_REG_RX_HALVES, CEDAR_RX_HALVES_ENABLE,
                        CEDAR_RX_HALVES_40MHZ);
}

/* Replace the 7-bit capacitor code of a transmit filter register and
 * keep its top bit (a read-modify-write on the I2C bus). */
static void filt_write_tx_cap(uint8_t reg, unsigned value)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, reg,
                             FILT_TX_CAP_FIELD_MSB, FILT_TX_CAP_FIELD_LSB,
                             (uint8_t)value);
}

/*
 * Select the channel-14 transmit shaping (on) or the normal one (off):
 * the digital pulse-shaping filter, the analogue transmit filter and
 * the power ceiling.  The lower ceiling on channel 14 (12 dBm by
 * default against 19.5 dBm) most likely keeps the PA linear enough for
 * the tighter mask.
 *
 * Setting the ceiling recomputes and rewrites all TX gains, so this is
 * by far the longest step of a channel change when it runs.
 *
 * spec/channel_change.md section 9.
 */
void cedar_ch14_filter(struct cedar_phy *phy, bool on)
{
    const uint8_t *f = phy->cal.filter_cap;

    if (on) {
        cedar_reg_set_field(CEDAR_REG_TX_FILTER, CEDAR_TX_FILTER_SELECT,
                            CEDAR_TX_FILTER_CH14);
        filt_write_tx_cap(FILT_REG_TX_CAP_A, CH14_TX_CAP_A);
        filt_write_tx_cap(FILT_REG_TX_CAP_B, CH14_TX_CAP_B);
        cedar_set_max_tx_power(phy, phy->ch14_max_power);
        return;
    }

    cedar_reg_set_field(CEDAR_REG_TX_FILTER, CEDAR_TX_FILTER_SELECT,
                        CEDAR_TX_FILTER_NORMAL);
    /* Deliberate oddity, reproduced from the reference: the codes are
     * chosen by the "40 MHz mode" flag, which is also set for
     * configuration 1.  After configuration 1 this therefore writes
     * the 40 MHz transmit codes although the 20 MHz filter range is in
     * use.  It looks like a latent defect that does not show because
     * configuration 1 is not used in practice. */
    if (!phy->cal.ht40) {
        filt_write_tx_cap(FILT_REG_TX_CAP_A, (unsigned)f[0] - TX20_CAP_STAGGER);
        filt_write_tx_cap(FILT_REG_TX_CAP_B, f[0]);
    } else {
        filt_write_tx_cap(FILT_REG_TX_CAP_A, (unsigned)f[2] - TX40_CAP_STAGGER);
        filt_write_tx_cap(FILT_REG_TX_CAP_B, f[2]);
    }
    cedar_set_max_tx_power(phy, phy->normal_max_power);
}
