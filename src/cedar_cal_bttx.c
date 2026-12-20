/*
 * Bluetooth TX power calibration.
 *
 * With the transmitter set up as for Bluetooth, the test tone
 * attenuation is found at which the power detector reads 11.5 dBm.
 * On the reference channel, 2442 MHz in the middle of the Bluetooth
 * band, that attenuation is the result the level ladder is built
 * from (cedar_init_bb.c): a transmitter that is stronger than nominal
 * gets less analogue gain.  If it comes out more than 1 dB from the
 * 5 dB aimed at, the PA code that brings it there is chosen and the
 * measurement is repeated once.  On three more frequencies only the
 * difference to the reference channel is kept, for Bluetooth-side
 * code that interpolates over its 79 channels.
 *
 * The frequencies are those of Wi-Fi channels 7, 1, 3 and 11, because
 * the synthesiser and the output network are set by channel here.
 *
 * The Bluetooth PA code chosen is not part of the saved block: a
 * later boot from stored data starts from the built-in code again and
 * combines it with an attenuation that was measured with another.
 * That is how the reference behaves, and so does this.
 *
 * spec/cal_bt_tx.md section 2.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* A quarter of the Wi-Fi tone step: most likely 1.25 MHz from the
 * carrier, inside the narrow Bluetooth transmit filter. */
#define BT_TONE_STEP        32
#define BT_TARGET           46      /* 11.5 dBm */
/* Tone attenuation the results are relative to; 8 dB less than for
 * Wi-Fi, whose modulated signal needs room for its peaks. */
#define BT_ATTEN_BASE       11
#define START_REFERENCE     35
#define START_OTHERS        25
/* The PA code stays while the result is within 1 dB of 5 dB. */
#define KEEP_MIN            16
#define KEEP_MAX            24
#define AIM                 20
/* Reference gain for a Bluetooth PA code that is not a table code
 * (spec/tx_power.md 9.1).  Only other code writing the variable could
 * bring one about. */
#define OFF_TABLE_GAIN      8

#define NUM_POINTS          4u
#define BT_DC_ROW           1u      /* row of the Bluetooth TX DC table
                                       for the baseband gain used */

/* Parallel bus words (bus, word). */
#define PBUS_ENABLE_2       1, 1
#define PBUS_BB_GAIN        1, 2
#define PBUS_PA             5, 1
#define ENABLE_2_BT         2u

/*
 * The Bluetooth baseband gain code for an index: 0, 0x20, 0x30, and
 * 0x20 for anything else.
 *
 * Section 2.3.
 */
uint16_t cedar_bt_bb_gain(uint16_t index)
{
    static const uint16_t gain[3] = { 0, 0x20, 0x30 };

    return index < 3 ? gain[index] : gain[1];
}

/*
 * Set the transmitter up for a measurement: calibration mode as for
 * Wi-Fi but with the Bluetooth bit of the PA word, then the Bluetooth
 * PA code, baseband gain and carrier-leak corrections over what that
 * forced for Wi-Fi.  The enable bit is set a second time; all of it is
 * bus traffic the reference makes.
 *
 * Section 2.2.
 */
static void transmit_setup(struct cedar_phy *phy, uint16_t bb_gain)
{
    uint16_t v;

    cedar_txcal_mode_on(phy, 1);
    cedar_rom46_pbus_force_test(PBUS_PA, phy->bt_pa_code);
    cedar_rom46_pbus_force_test(PBUS_BB_GAIN, bb_gain);
    v = cedar_hal_rom47_pbus_rd(PBUS_ENABLE_2);
    cedar_rom46_pbus_force_test(PBUS_ENABLE_2, (uint16_t)(v | ENABLE_2_BT));
    cedar_hal_rom55_pbus_set_dco(phy->cal.bt_tx_dc[BT_DC_ROW]);
}

static int8_t search(struct cedar_phy *phy, int8_t start)
{
    uint8_t target = BT_TARGET;
    int8_t r;

    cedar_rom97_rfcal_pwrctrl(BT_TONE_STEP, &target, 1, BT_ATTEN_BASE, &r,
                              phy->pwdet_offset, start, false);
    return r;
}

/*
 * The calibration (the third of step B10 of init).  Returns at once
 * when flag bit 15 says it has run, and sets the bit otherwise.
 *
 * It needs row 1 of the Bluetooth TX DC table, so the Bluetooth TX DC
 * calibration must have run or its results been restored.
 *
 * Afterwards the radio is tuned to channel 11 with that channel's
 * output network setting, the tone and the calibration mode are off
 * and the detector is left on.
 *
 * Section 2.1.
 */
void cedar_bt_tx_power_calibrate(struct cedar_phy *phy)
{
    /* The reference channel first. */
    static const int8_t channel[NUM_POINTS] = { 7, 1, 3, 11 };

    if (phy->cal.done_flags & CEDAR_CAL_FLAG_BT_TX_POWER)
        return;

    for (unsigned i = 0; i < NUM_POINTS; i++) {
        uint16_t g;
        int8_t r;

        (void)cedar_synth_retune(phy, channel[i], phy->board.xtal_sel, 0);
        cedar_rom91_set_txcap_reg(phy->cal.tx_cap, (uint8_t)channel[i]);

        if (i == 0) {
            for (unsigned pass = 0; ; pass++) {
                uint16_t unused_bb = 0;

                g = cedar_bt_bb_gain(1);
                transmit_setup(phy, g);
                r = search(phy, START_REFERENCE);
                if (pass == 1 || (r >= KEEP_MIN && r <= KEEP_MAX))
                    break;
                /* The gain obtained is not used: the second search
                 * finds where the new code lands. */
                (void)cedar_tx_analog_gain_select((int16_t)(AIM - r),
                                                  &phy->bt_pa_code,
                                                  &unused_bb, false,
                                                  OFF_TABLE_GAIN);
            }
            phy->cal.bt_bb_gain = g;
            phy->cal.bt_tx_atten = (uint8_t)r;
        } else {
            g = cedar_bt_bb_gain(1);
            transmit_setup(phy, g);
            r = search(phy, START_OTHERS);
            phy->cal.bt_atten_diff[i] =
                (int8_t)(uint8_t)(unsigned)(r - phy->cal.bt_tx_atten);
        }
        cedar_rom73_txcal_work_mode();
    }

    phy->cal.done_flags |= CEDAR_CAL_FLAG_BT_TX_POWER;
    phy->cal.bt_atten_diff[4] = phy->cal.bt_atten_diff[3];
}
