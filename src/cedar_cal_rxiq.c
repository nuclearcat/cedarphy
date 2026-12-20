/*
 * RX I/Q calibration.
 *
 * The transmitter's test tone is looped back into the receiver on the
 * chip, the imbalance between the receiver's I and Q arms is measured
 * from correlations of what arrives, and the correction that leaves no
 * measurable mismatch is the result.  One word is found for each
 * number of baseband stages in use, 0 to 3; the gain memory writer
 * picks the word by stage count (cedar_init_rxgain.c).  A word packs a
 * signed gain term in [10:6] and a signed phase term in [5:0], the
 * format of the TX I/Q words.
 *
 * The measurement proper is ROM code (table entry 89): it repeats a
 * measure-and-correct sequence until two consecutive results agree,
 * four times at most.  What is done here is the set-up around it: the
 * loopback path, the transmitter's own I/Q correction as the loopback
 * TX I/Q calibration found it, so that the tone comes back clean, the
 * receiver's DC offsets nulled at each gain, and the tone level
 * brought into the estimator's range.
 *
 * It runs from the Wi-Fi form of the RX DC calibration, with the
 * receive chain forced on and the RX sample clock running.
 *
 * spec/cal_rx.md section 4.7.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define NUM_WORDS           4u

/* Parallel bus words (bus, word). */
#define PBUS_ENABLE_2       1, 1
#define PBUS_PA             5, 1
/* The second enable word for the loopback, and the same with bit 3
 * off: the bit is pulsed before each level probe, perhaps to reset a
 * detector or the loopback amplifier. */
#define ENABLE_2_LOOPBACK   0x1f9u
#define ENABLE_2_PULSE      0x1f1u
#define ENABLE_2_BT         2u
#define CHAIN_LOOPBACK      0x104u
/* Baseband gain word: 2 in the fine-step field on top of the stage
 * bits. */
#define BB_FINE_STEP_2      128u

#define DC_NEUTRAL          0x100
#define DC_SAMPLES          4000u
#define DC_SETTLE_US        10u

/* Level probe: the estimator's power sum over 1024 samples, scaled,
 * must fall inside a window of 15 dB. */
#define PROBE_SAMPLES       0x3ffu
#define PROBE_SHIFT         7
#define PROBE_TOO_STRONG    0x20000
#define PROBE_TOO_WEAK      0xfff
#define PROBE_TRIES         2u
#define ATTEN_START         24      /* tone attenuation, 0.25 dB */
#define ATTEN_STEP          24
#define ATTEN_MAX           120

/* Internal I2C: bit 7 of a receive tank register, set for the
 * measurement.  Our guess is that it detunes or shorts the receiver
 * input so that only the loopback signal reaches the mixer. */
#define RXRF_REG_TANK_A     4u
#define RXRF_INPUT_OFF      7, 7

static int32_t asr32(int32_t v, unsigned n)
{
    return v >= 0 ? v >> n : ~(~v >> n);
}

/* Sign-extend a field of an I/Q word. */
static int8_t field(unsigned v, unsigned bits)
{
    unsigned sign = 1u << (bits - 1);

    v &= (sign << 1) - 1u;
    return (int8_t)((int)(v ^ sign) - (int)sign);
}

/*
 * Bring the tone to a usable level at the estimator.  Too strong: the
 * first try takes the next weaker PA code if there is one, otherwise
 * 6 dB more tone attenuation; too weak: the first try goes back to
 * the stronger PA code, otherwise the attenuation is removed.  A
 * change made by the second try is not probed again.  Returns the
 * tone attenuation to measure with.
 */
static uint8_t probe_level(const uint8_t *pa_codes, unsigned i, int16_t tone,
                           bool print)
{
    uint8_t pa = pa_codes[i];
    int att = ATTEN_START;

    for (unsigned k = 0; k < PROBE_TRIES; k++) {
        int32_t pw;

        cedar_rom46_pbus_force_test(PBUS_ENABLE_2, ENABLE_2_PULSE);
        cedar_rom46_pbus_force_test(PBUS_ENABLE_2, ENABLE_2_LOOPBACK);
        cedar_hal_rom17_start_tx_tone_step(true, tone, (uint8_t)att, false,
                                           0, 0);
        cedar_rom81_iq_est_enable(true, PROBE_SAMPLES);
        pw = asr32((int32_t)cedar_hal_reg_read(CEDAR_REG_EST_SUM_POWER),
                   PROBE_SHIFT);
        if (print) {
            int32_t si = (int32_t)cedar_hal_reg_read(CEDAR_REG_EST_SUM_I);
            int32_t sq = (int32_t)cedar_hal_reg_read(CEDAR_REG_EST_SUM_Q);

            cedar_hal_printf("%d %d %d\n", (int)si, (int)sq, (int)pw);
        }
        cedar_rom82_iq_est_disable();
        cedar_hal_rom19_stop_tx_tone(1);

        if (pw > PROBE_TOO_STRONG) {
            if (k == 0 && pa != 0) {
                pa = pa_codes[i + 1];
            } else {
                att += ATTEN_STEP;
                if (att > ATTEN_MAX)
                    att = ATTEN_MAX;
            }
        } else if (pw > PROBE_TOO_WEAK) {
            break;
        } else {
            if (k == 0 && i != 0)
                pa = pa_codes[i - 1];
            else
                att = 0;
        }
        cedar_rom46_pbus_force_test(PBUS_PA, pa);
    }
    return (uint8_t)att;
}

/*
 * The calibration: four words into out, for 0, 1, 2 and 3 baseband
 * stages.
 *
 * bt: also set the Bluetooth bit of the second enable word (init
 * passes false).  tone: frequency step of the test tone (128).
 * print: diagnostics.
 *
 * The DC search of each pass starts its RF-stage pair where the pass
 * before ended.  With more baseband gain a weaker PA code drives the
 * loopback.
 *
 * Afterwards: loopback off, which also gates both sample clocks off;
 * both I/Q corrections taken from the gain memory again; the
 * correction fields hold the last measurement.
 *
 * Section 4.7.
 */
void cedar_rx_iq_calibrate(struct cedar_phy *phy, bool bt, int16_t tone,
                           uint16_t *out, bool print)
{
    /* PA codes from stronger to weaker, and the stage bits of the
     * baseband gain word for 0 to 3 stages.  The fifth PA code is
     * only ever a "next weaker" one. */
    static const uint8_t pa_codes[5] = { 0x0d, 0x0c, 0x04, 0x00, 0x00 };
    static const uint16_t stage_bits[NUM_WORDS] = { 0x00, 0x20, 0x28, 0x2c };
    int16_t c[4] = { DC_NEUTRAL, DC_NEUTRAL, 0, 0 };
    uint16_t t;

    cedar_hal_rom10_loopback_mode_en(true);
    cedar_hal_i2c_write_mask(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST,
                             RXRF_REG_TANK_A, RXRF_INPUT_OFF, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_RXIQ_ENABLE, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_RXIQ_FROM_GAIN_MEM, 0);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_FROM_GAIN_MEM, 0);

    t = phy->cal.loopback_iq;
    (void)cedar_hal_rom74_txiq_set_reg(field(t >> 6, 5), true);
    (void)cedar_hal_rom74_txiq_set_reg(field(t, 6), false);

    for (unsigned i = 0; i < NUM_WORDS; i++) {
        uint8_t att;

        cedar_hal_rom8_set_loopback_gain(pa_codes[i], CHAIN_LOOPBACK,
                                         (uint16_t)(stage_bits[i]
                                                    + BB_FINE_STEP_2));
        if (bt) {
            uint16_t r = cedar_hal_rom47_pbus_rd(PBUS_ENABLE_2);

            cedar_rom46_pbus_force_test(PBUS_ENABLE_2,
                                        (uint16_t)(r | ENABLE_2_BT));
        }
        cedar_rom84_pbus_rx_dco_cal(DC_SAMPLES, c, DC_SETTLE_US, false,
                                    false);
        att = probe_level(pa_codes, i, tone, print);
        if (print)
            cedar_hal_printf("%d %d\n", (int)i, (int)att);
        out[i] = cedar_hal_rom89_get_rfcal_rxiq_data(tone, att, print);
    }

    cedar_hal_rom10_loopback_mode_en(false);
    cedar_hal_i2c_write_mask(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST,
                             RXRF_REG_TANK_A, RXRF_INPUT_OFF, 0);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_RXIQ_FROM_GAIN_MEM, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_FROM_GAIN_MEM, 1);
}
