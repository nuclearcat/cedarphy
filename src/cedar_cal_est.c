/*
 * The baseband estimator and the DC search built on it.
 *
 * The receiver's DC offsets and I/Q imbalance are measured with a
 * block of the digital front end that accumulates the ADC samples: it
 * returns the sum of I, the sum of Q and the sum of the sample power
 * over a number of samples.  From these one estimate gives the mean
 * of I, the mean of Q, in ADC units as far as we can tell, and the
 * power of what remains once the means are removed, in a dB scale of
 * 3 units per factor of two whose reference level is not known.
 *
 * The receiver input is not shielded while this runs, so a frame on
 * the air inflates an estimate.  The "quietest of several" helper
 * repeats the estimate and keeps the reading with the least power.
 *
 * These are ROM-table entries 81 to 84 in the form the library
 * replaces; ROM code of the RX I/Q calibration reaches 81 and 82
 * through the table.
 *
 * The estimator's wait has no time-out: with the RX sample clock off
 * it may never finish, so callers switch the clock on first.
 *
 * spec/cal_rx.md section 2.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define EST_MODE_VALUE      1u
#define EST_TAP_VALUE       2u
#define EST_START_US        1u

/* Power readings, in the estimate's dB: at or below the first a
 * reading is quiet and taken at once; at or below the second it is
 * acceptable once three have been tried. */
#define QUIET_AT_ONCE       35
#define QUIET_ENOUGH        47
#define QUIET_TRIES         10
#define QUIET_MIN_TRIES     3

/* Parallel bus words (bus, word). */
#define PBUS_BB_GAIN        1, 2
#define BUS_DC_I            2
#define BUS_DC_Q            3
#define DC_NEUTRAL          0x100
/* A search value is kept in half steps of the correction DAC. */
#define HALF_STEP_MAX       0x3fe

static int32_t asr32(int32_t v, unsigned n)
{
    return v >= 0 ? v >> n : ~(~v >> n);
}

static int32_t abs32(int32_t v)
{
    return v < 0 ? -v : v;
}

static unsigned popcount(uint32_t v)
{
    unsigned n = 0;

    for (; v; v >>= 1)
        n += v & 1u;
    return n;
}

/*
 * Entry 81: run the estimator over n + 1 samples and wait for it.
 * The sums stay in the result registers for the caller; the block is
 * left enabled.  The first argument is not used.
 *
 * Section 2.1.
 */
void cedar_rom81_iq_est_enable(bool unused, uint16_t n)
{
    (void)unused;
    cedar_reg_set_field(CEDAR_REG_EST_MODE, CEDAR_EST_MODE_SEL,
                        EST_MODE_VALUE);
    cedar_reg_set_field(CEDAR_REG_EST_CTRL, CEDAR_EST_TAP, EST_TAP_VALUE);
    cedar_reg_set_field(CEDAR_REG_EST_CTRL, CEDAR_EST_LENGTH, n & 0x7fffu);
    cedar_reg_set_field(CEDAR_REG_EST_CTRL, CEDAR_EST_ENABLE, 1);
    cedar_hal_delay_us(EST_START_US);
    cedar_reg_set_field(CEDAR_REG_EST_CTRL, CEDAR_EST_START, 1);
    while (!(cedar_hal_reg_read(CEDAR_REG_EST_CTRL) & CEDAR_EST_DONE))
        ;
}

/* Entry 82: stop the estimator.  Section 2.2. */
void cedar_rom82_iq_est_disable(void)
{
    cedar_reg_set_field(CEDAR_REG_EST_CTRL, CEDAR_EST_START, 0);
    cedar_hal_delay_us(EST_START_US);
    cedar_reg_set_field(CEDAR_REG_EST_CTRL, CEDAR_EST_ENABLE, 0);
}

/*
 * Entry 83: one estimate.  out[0] and out[1] receive the mean of I
 * and of Q, out[2] the power without the means, 0..87.
 *
 * The logarithm gives 48 units per factor of two, so the last line
 * makes 3 units per factor of two, rounded.  It works on the value
 * shifted left by three as a 32-bit pattern; the top three bits of a
 * very large power are lost, as in the reference.
 *
 * Section 2.3.
 */
void cedar_rom83_dc_iq_est(bool unused, uint16_t n, int32_t *out)
{
    int32_t d = (int32_t)n + 1;
    int32_t t;
    uint32_t x;

    cedar_rom81_iq_est_enable(unused, n);
    out[0] = asr32((int32_t)cedar_hal_reg_read(CEDAR_REG_EST_SUM_I), 6) / d;
    out[1] = asr32((int32_t)cedar_hal_reg_read(CEDAR_REG_EST_SUM_Q), 6) / d;
    t = (int32_t)cedar_hal_reg_read(CEDAR_REG_EST_SUM_POWER) / d;
    /* 32-bit arithmetic that wraps. */
    x = 8u * (uint32_t)t - ((uint32_t)out[0] * (uint32_t)out[0]
                            + (uint32_t)out[1] * (uint32_t)out[1]);
    if ((int32_t)x < 0)
        x = 0;
    out[2] = asr32(cedar_rom93_linear_to_db((int32_t)x, 0) + 8, 4);
    cedar_rom82_iq_est_disable();
}

/*
 * The quietest of up to ten estimates: one if it reads 35 or less;
 * otherwise at least three, ending as soon as the lowest reading so
 * far is 47 or less or a new lowest is 35 or less.  out receives the
 * estimate with the lowest power, the first of equal ones.
 *
 * Section 2.4.
 */
void cedar_est_quietest(uint16_t n, int32_t *out)
{
    int32_t best = 100;

    for (unsigned k = 0; k < QUIET_TRIES; k++) {
        int32_t e[3];

        cedar_rom83_dc_iq_est(true, n, e);
        if (k == 0 || e[2] < best) {
            out[0] = e[0];
            out[1] = e[1];
            out[2] = e[2];
            if (e[2] <= QUIET_AT_ONCE)
                return;
            best = e[2];
        }
        if (k + 1 >= QUIET_MIN_TRIES && best <= QUIET_ENOUGH)
            return;
    }
}

static int16_t limit_half_steps(int32_t v)
{
    if (v > HALF_STEP_MAX)
        v = HALF_STEP_MAX;
    return (int16_t)(v < 0 ? 0 : v);
}

/*
 * Entry 84: null the receiver's DC offset at the gain that is on the
 * bus, in two stages.  Stage 0 sets the RF-stage correction with the
 * baseband correction neutral, in at most twelve rounds; stage 1 then
 * sets the baseband-stage correction in at most four.
 *
 * c[0], c[1]: the RF-stage pair, starting point and result.
 * c[2], c[3]: the baseband-stage pair, result only.
 *
 * The step from a reading to DAC steps is normalised by the gain: the
 * number of baseband stages switched on and the fine gain step are
 * taken from the baseband gain word read back from the bus.  The table
 * falls by about 1 dB per fine step, the inverse of the fine gain;
 * each stage adds one to the shift, 6 dB.  The tolerances are in the
 * unit of the means: 5, or 15 from three stages up, for stage 0; 2, or
 * 5 from four stages up, for stage 1.
 *
 * A value corrected in the last round of a stage is neither forced
 * nor stored: the bus and c[] keep what was measured last.  The power
 * figure of the estimates is not used.
 *
 * The prints are diagnostics; init asks for none.
 *
 * Section 2.5.
 */
void cedar_rom84_pbus_rx_dco_cal(uint16_t n, int16_t *c, uint16_t delay_us,
                                 bool print, bool print2)
{
    /* The reference has six entries and reads the two zero bytes
     * behind them for fine steps 6 and 7. */
    static const uint8_t inv_fine_gain[8] = {
        0x50, 0x47, 0x3f, 0x38, 0x32, 0x2c, 0, 0
    };
    uint16_t w = cedar_hal_rom47_pbus_rd(PBUS_BB_GAIN);
    unsigned nb = popcount(w & 0x3fu);
    unsigned f = (w >> 6) & 7u;
    int32_t thr = nb >= 3 ? 15 : 5;
    int32_t thr2 = nb >= 4 ? 5 : 2;
    unsigned sh1 = nb + 8;
    unsigned sh2 = nb < 3 ? 6 : nb + 4;

    cedar_rom46_pbus_force_test(BUS_DC_I, 2, DC_NEUTRAL);
    cedar_rom46_pbus_force_test(BUS_DC_Q, 2, DC_NEUTRAL);

    for (unsigned s = 0; s < 2; s++) {
        int16_t x, y;
        unsigned rounds;

        if (s == 0) {
            x = (int16_t)(uint16_t)((uint32_t)c[0] << 1);
            y = (int16_t)(uint16_t)((uint32_t)c[1] << 1);
            rounds = 12;
        } else {
            x = y = 2 * DC_NEUTRAL;
            rounds = 4;
        }
        for (unsigned round = 1; ; round++) {
            int32_t e[3];
            int16_t v;

            v = (int16_t)asr32(x + 1, 1);
            c[2 * s] = v;
            cedar_rom46_pbus_force_test(BUS_DC_I, (uint8_t)(s + 1),
                                        (uint16_t)v);
            v = (int16_t)asr32(y + 1, 1);
            c[2 * s + 1] = v;
            cedar_rom46_pbus_force_test(BUS_DC_Q, (uint8_t)(s + 1),
                                        (uint16_t)v);
            cedar_hal_delay_us(delay_us);
            cedar_rom83_dc_iq_est(true, n, e);
            if (print2) {
                cedar_hal_printf("%d %d ", (int)c[2 * s], (int)c[2 * s + 1]);
                cedar_hal_printf("%d %d\n", (int)e[0], (int)e[1]);
            }
            if (abs32(e[0]) <= thr && abs32(e[1]) <= thr)
                break;
            if (s == 0) {
                uint32_t k = 6u * inv_fine_gain[f];

                if (abs32(e[0]) > thr)
                    x = (int16_t)(uint16_t)(uint32_t)
                        (x - asr32((int32_t)(k * (uint32_t)e[0]), sh1));
                if (abs32(e[1]) > thr)
                    y = (int16_t)(uint16_t)(uint32_t)
                        (y - asr32((int32_t)(k * (uint32_t)e[1]), sh1));
            } else {
                if (abs32(e[0]) > thr)
                    x = (int16_t)(uint16_t)(uint32_t)
                        (x - asr32((int32_t)(280u * (uint32_t)e[0]), sh2));
                if (abs32(e[1]) > thr)
                    y = (int16_t)(uint16_t)(uint32_t)
                        (y - asr32((int32_t)(280u * (uint32_t)e[1]), sh2));
            }
            x = limit_half_steps(x);
            y = limit_half_steps(y);
            if (round == rounds)
                break;
        }
        if (print)
            cedar_hal_printf("%d %d\n", (int)c[2 * s], (int)c[2 * s + 1]);
        if (print2)
            cedar_hal_printf("\n");
        thr = thr2;
    }
    if (print)
        cedar_hal_printf("\n");
}
