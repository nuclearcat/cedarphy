/*
 * Initialisation, baseband half.
 *
 * The RF half has brought the analogue blocks up and loaded the
 * synthesiser.  This half deals with everything that sits behind the
 * mixers: the channel filters, the transmit gain memory, the receive
 * gain tables and the digital baseband's registers, and it ends by
 * tuning the radio to a first channel.
 *
 * Each calibration along the way is guarded by a bit of the
 * calibration-done flags.  With stored calibration data all those
 * bits are set and what remains is to load the stored results into
 * the hardware, which is what this file implements; the calibrations
 * themselves are in the cedar_cal_ files and are reached through the
 * macros of cedar_hooks.h, so that a build can route any of them
 * out.
 *
 * spec/init_baseband.md sections 1 to 5, spec/init_overview.md
 * section 3.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_hooks.h"
#include "cedar_reg.h"

/* Baseband filter block: capacitor code pairs of the Bluetooth
 * channel filter.  Each pair is written as "code - 2, code", the same
 * staggering as the Wi-Fi transmit pair.  Which pair is the transmit
 * and which the receive side is not known. */
#define BBFILT_REG_BT_A_LOW   7u
#define BBFILT_REG_BT_A       8u
#define BBFILT_REG_BT_B_LOW   5u
#define BBFILT_REG_BT_B       6u
#define BBFILT_STAGGER        2u

/* Bluetooth power ladder: eight levels 3 dB apart (0.25 dB units),
 * the lowest 19 dB below the gain of the Bluetooth PA code, and 5 dB
 * of digital attenuation in reserve, as on the Wi-Fi side.  The
 * digital part is limited to 16 dB. */
#define BT_LEVELS             8u
#define BT_LEVEL_STEP         12
#define BT_LOWEST_GAIN        (-76)
#define BT_ATTEN_BIAS         160
#define BT_ATTEN_MAX          64
/* The Bluetooth entries of the TX gain memory follow the eight Wi-Fi
 * ones. */
#define BT_GAIN_MEM_OFFSET    8u
/* "Take the value from the saved block." */
#define BT_ARG_FROM_CAL       255u
/* Baseband gain codes that select the first and the last of the three
 * calibrated Bluetooth settings; anything else selects the middle. */
#define BT_BB_GAIN_ROW0       0u
#define BT_BB_GAIN_ROW2       0x30u

/* Temperature sensor clock divider (the reset value is 6). */
#define TSENS_CLK_DIV         2u

/* The frequency the RX gain tables are made at (channel 6), and how
 * many of the Wi-Fi RF gain settings stay unused. */
#define RX_GAIN_FREQ_MHZ      2437u
#define RX_GAIN_DROP          3u

/* -96 dBm in 0.25 dBm: the noise floor the receiver starts with. */
#define NOISE_FLOOR_START     (-384)

/* The channel init leaves the radio on. */
#define FIRST_CHANNEL         11u
#define FIRST_BW_CFG          0u

/*
 * Channel filter codes (step B2).
 *
 * The codes come from a measurement of the on-chip RC time constant,
 * made once and kept in the saved block.  The filter block loses its
 * registers with power, so the codes are applied at every boot: the
 * Wi-Fi filter for 20 MHz, then the two Bluetooth pairs.
 *
 * Section 2.
 */
static void rc_filter(struct cedar_phy *phy)
{
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_RC_FILTER))
        cedar_cal_run_rc_filter(phy);

    cedar_bw_analog_filter(phy, false);
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST,
                        BBFILT_REG_BT_A_LOW,
                        (uint8_t)(phy->cal.bt_filter_cap[0] - BBFILT_STAGGER));
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST,
                        BBFILT_REG_BT_A, phy->cal.bt_filter_cap[0]);
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST,
                        BBFILT_REG_BT_B_LOW,
                        (uint8_t)(phy->cal.bt_filter_cap[1] - BBFILT_STAGGER));
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST,
                        BBFILT_REG_BT_B, phy->cal.bt_filter_cap[1]);
}

/*
 * Analogue TX operating point (step B6).
 *
 * The TX power calibration chooses a PA code and a baseband gain.
 * With stored results the pair is simply taken over, so that the TX
 * gain memory is written for it rather than for the built-in default.
 *
 * Section 3.
 */
static void tx_operating_point(struct cedar_phy *phy)
{
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_TX_POWER)) {
        cedar_cal_run_tx_power(phy);
        return;
    }
    phy->cur_pa_code = phy->cal.cal_pa_code;
    phy->cur_bb_gain = phy->cal.cal_bb_gain;
}

/*
 * Bluetooth power levels: PA code and digital attenuation per level.
 *
 * For each level the analogue gain is chosen as for Wi-Fi, at least
 * what the level asks for, and the excess goes into the digital
 * attenuation on top of its 5 dB reserve.
 *
 * Section 4.3.
 */
CEDAR_RAM_ALWAYS
static void bt_level_table(struct cedar_phy *phy)
{
    int t = phy->cal.bt_tx_atten + phy->bt_atten_offset;
    uint8_t a = (uint8_t)t;

    for (unsigned k = 0; k < BT_LEVELS; k++) {
        int16_t want = (int16_t)(BT_LOWEST_GAIN - t
                                 + BT_LEVEL_STEP * (int)k);
        /* The selection works on copies: neither the Bluetooth PA
         * code nor the stored baseband gain changes. */
        uint16_t pa = phy->bt_pa_code;
        uint16_t bb = phy->cal.bt_bb_gain;
        /* A Bluetooth PA code outside the table counts as gain 0
         * here (spec/tx_power.md section 9.1, path D), a deliberate
         * choice: what the reference library uses on this path is a
         * left-over.  The Bluetooth power calibration, which is the
         * other user of the selection for Bluetooth, takes 8, as the
         * reference always has there (spec/cal_bt_tx.md 2.4).  The
         * code is a table code unless something outside this code
         * writes the variable. */
        int16_t got = cedar_tx_analog_gain_select(want, &pa, &bb, false, 0);
        int8_t d;

        phy->cal.bt_pa_level[k] = (uint8_t)pa;
        d = (int8_t)(uint8_t)(a + (uint8_t)got
                              - (BT_ATTEN_BIAS + BT_LEVEL_STEP * (int)k));
        if (d < 0)
            d = 0;
        else if (d > BT_ATTEN_MAX)
            d = BT_ATTEN_MAX;
        phy->cal.bt_atten_level[k] = (uint8_t)d;
    }
}

/*
 * Bluetooth entries of the TX gain memory.
 *
 * The packing is that of a Wi-Fi TX entry, with the Bluetooth DC and
 * I/Q results in place of the Wi-Fi ones; the eight entries differ
 * only in the PA code.  The base address is read back from the
 * register rather than taken as known.
 *
 * pa_arg, bb_arg: 255 takes the value from the saved block.
 *
 * Section 4.4.
 */
CEDAR_RAM_ALWAYS
static void bt_gain_mem_write(struct cedar_phy *phy, uint8_t pa_arg,
                              uint8_t bb_arg)
{
    uint8_t base = (uint8_t)cedar_reg_get_field(CEDAR_REG_TX_GAIN_BASE,
                                                CEDAR_TX_GAIN_BASE_ADDR);
    uint32_t g = phy->cal.bt_bb_gain;
    uint32_t lo, hi, e, word_a, word_b;
    const uint16_t *w;
    unsigned row;

    if (bb_arg == BT_ARG_FROM_CAL) {
        lo = g & 0x3fu;
        hi = (g >> 6) & 0xffu;
    } else {
        lo = bb_arg & 0x3fu;
        hi = (uint32_t)bb_arg >> 6;
    }

    if (g == BT_BB_GAIN_ROW0)
        row = 0;
    else if (g == BT_BB_GAIN_ROW2)
        row = 2;
    else
        row = 1;
    e = phy->cal.bt_tx_iq[row];
    w = phy->cal.bt_tx_dc[row];

    word_a = (uint32_t)w[0] << 12 | (uint32_t)w[1] << 3
             | (uint32_t)w[2] >> 6 | e << 21;
    word_b = (uint32_t)w[3] << 17 | (uint32_t)w[2] << 26 | hi | lo << 3;

    for (unsigned k = 0; k < BT_LEVELS; k++) {
        uint32_t p = pa_arg == BT_ARG_FROM_CAL ? phy->cal.bt_pa_level[k]
                                               : pa_arg;

        cedar_rom13_write_gain_mem(word_a, word_b | p << 10,
                                   (uint8_t)(base + BT_GAIN_MEM_OFFSET + k));
    }
}

/*
 * Digital attenuation per Bluetooth level: one signed byte each,
 * always 0 or negative.
 *
 * Section 4.5.
 */
CEDAR_RAM_ALWAYS
static void bt_atten_write(struct cedar_phy *phy, const uint8_t *atten)
{
    uint32_t word[2] = { 0, 0 };

    for (unsigned k = 0; k < BT_LEVELS; k++)
        word[k / 4] |= (uint32_t)(uint8_t)(0u - atten[k]) << (8 * (k % 4));

    if (phy->bt_gain_forced == 0) {
        cedar_hal_reg_write(CEDAR_REG_BT_DGAIN_0_3, word[0]);
        cedar_hal_reg_write(CEDAR_REG_BT_DGAIN_4_7, word[1]);
    }
}

/*
 * Bluetooth transmitter (step B10): its three calibrations, then the
 * gain memory entries and attenuations for its power levels.  The
 * transmitter and receiver are parked while the gain memory changes.
 *
 * Sections 4.1 and 4.2.
 */
static void bt_tx_init(struct cedar_phy *phy)
{
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_BT_TX_DC))
        cedar_cal_run_bt_tx_dc(phy);
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_BT_TX_IQ))
        cedar_cal_run_bt_tx_iq(phy);
    cedar_cal_run_bt_tx_power(phy);

    if (phy->bt_gain_forced != 0)
        return;

    bt_level_table(phy);
    cedar_txrx_park();
    bt_gain_mem_write(phy, BT_ARG_FROM_CAL, BT_ARG_FROM_CAL);
    bt_atten_write(phy, phy->cal.bt_atten_level);
    cedar_txrx_unpark();
}

/*
 * Temperature sensor set-up (step B11): clock divider, software
 * control of the power-up, and a rising edge on power-up to start the
 * sensor.  The readings taken later rely on the first two.
 *
 * Section 5.
 */
void cedar_temp_sensor_setup(void)
{
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_CLK_DIV, TSENS_CLK_DIV);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_POWER_UP_FORCE, 1);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_POWER_UP, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_POWER_UP, 1);
}

/*
 * phy_bt_power_track: switch Bluetooth TX power tracking on or off.
 * The byte is stored as it comes; its readers are the Bluetooth
 * controller's periodic tracking entry and a gain forcing routine,
 * neither of which is part of this code.  The tracking reads the
 * temperature sensor, hence the set-up, made whatever the argument.
 *
 * spec/cal_bt_tx.md section 3.3.
 */
void cedar_phy_bt_power_track(struct cedar_phy *phy, uint8_t enable)
{
    phy->bt_power_track_en = enable;
    cedar_temp_sensor_setup();
}

/*
 * The baseband half of init, steps B1 to B16.
 *
 * Section 1.
 */
void cedar_init_bb_half(struct cedar_phy *phy)
{
    /* B1: default contents of the gain memory. */
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_PBUS_MEM)) {
        cedar_rom12_set_pbus_mem();
        phy->cal.done_flags |= CEDAR_CAL_FLAG_PBUS_MEM;
    }

    /* B2. */
    rc_filter(phy);

    /* B3: TX carrier-leak calibration. */
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_TX_DC)) {
        cedar_cal_run_tx_dc(phy);
        phy->cal.done_flags |= CEDAR_CAL_FLAG_TX_DC;
    }

    /* B4 to B7.  Each of these tests its own flag first and does
     * nothing when its result is already there. */
    cedar_cal_run_tx_cap(phy);
    cedar_cal_run_supply_ref(phy);
    tx_operating_point(phy);
    cedar_cal_run_tx_iq(phy);

    /* B8 to B10: transmit gain memory, for Wi-Fi and Bluetooth.  The
     * condition is true throughout a first init; it appears to be
     * there for a path on which this half runs again later. */
    if (!phy->reentry || !phy->initialised) {
        cedar_tx_gain_mem_write(phy, phy->cur_pa_code, phy->cur_bb_gain);
        /* The fixed form: slot 7 for every 802.11b rate.  The first
         * channel change replaces it with the rate-dependent form for
         * the other rates; the 802.11b registers keep this value. */
        cedar_tx_slot_select_fixed();
        bt_tx_init(phy);
    }

    /* B11 to B14. */
    cedar_temp_sensor_setup();
    cedar_rx_gain_init(phy, RX_GAIN_FREQ_MHZ, RX_GAIN_DROP);
    cedar_pbus_default_words();
    /* The reset at the start of init forced transmitter and receiver
     * off; from here on they are released. */
    cedar_txrx_force(false);
    cedar_init_registers(phy);

    /* B15, B16: start value of the noise floor, then a first channel,
     * so that every per-channel register has been written once. */
    phy->cal.rx_noise = NOISE_FLOOR_START;
    phy->cal.noise_est = NOISE_FLOOR_START;
    cedar_set_channel_protected(phy, FIRST_CHANNEL, FIRST_BW_CFG);
}
