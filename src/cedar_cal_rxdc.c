/*
 * RX DC calibration.
 *
 * Every stage of the receive chain adds a DC offset to I and to Q, and
 * the chip has correction DACs to cancel it: one pair behind the RF
 * stages and one pair behind the baseband amplifier.  A correction is
 * a 9-bit code with 256 for "none".  The offsets depend on the gain
 * setting, so the corrections are part of every entry of the RX gain
 * memory, and this calibration finds the three sets the memory writer
 * needs (cedar_init_rxgain.c):
 *
 *   - the RF-stage pair for every RF gain setting, on channel 14;
 *   - the baseband-stage pair for 0, 1, 2 and 3 baseband stages, at
 *     the second-lowest RF gain;
 *   - the RF-stage pair of the highest RF gain in use on each of the
 *     14 channels, because there the offset follows the LO frequency.
 *
 * Bluetooth has its own table of RF gain settings and gets the first
 * set only; its entries carry neutral baseband corrections.
 *
 * All of it is a closed loop on the baseband estimator
 * (cedar_cal_est.c): force a pair, measure, step by what was measured.
 * A DC word packs a pair: the high half is the value for bus 2, which
 * corrects the arm the estimator reports first (most likely I), the
 * low half the value for bus 3.
 *
 * None of this was run on a board yet.  The steps read the gain words
 * back from the parallel bus and take tolerances and step sizes from
 * what they read, rather than from what was forced.
 *
 * spec/cal_rx.md section 3.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_hooks.h"
#include "cedar_reg.h"

/* Parallel bus words (bus, word). */
#define PBUS_CHAIN_EN       0, 1
#define PBUS_ENABLE_2       1, 1
#define PBUS_BB_GAIN        1, 2
#define BUS_DC_I            2
#define BUS_DC_Q            3
#define WORD_RF             1
#define WORD_BB             2

#define DC_NEUTRAL          0x100
#define DC_MAX              0x1ff
#define CHAIN_RX_ON         0x184u
/* The chain-enable word reads above this exactly when the RF gain
 * bits it carries are not all zero. */
#define CHAIN_LOW_RF_GAIN   0x186u
/* Baseband gain word with only the first stage on. */
#define BB_FIRST_STAGE      32u
/* Bit of the second enable word set for Bluetooth measurements; our
 * guess is that it selects the Bluetooth receive path. */
#define ENABLE_2_BT         2u

#define EST_SAMPLES         0x800u
#define SETTLE_US           10u

#define MODE_RF             0u      /* RF pair per RF gain setting */
#define MODE_BB             1u      /* baseband pair per stage count */
#define MODE_CHANNEL        2u      /* RF pair per channel */

#define ROUNDS_RF           16u
#define ROUNDS_BB           8u
/* Power readings in the estimate's dB: above the first a round does
 * not step, above the second it does not accept. */
#define POWER_STEP_MAX      44
#define POWER_ACCEPT_MAX    45
#define CLOSE_ENOUGH        9
#define LARGE_OFFSET        49
#define HIGH_GAIN_STEP_MAX  5

#define RF_DC_WIFI_FIRST    9u
#define RF_DC_CHANNEL_FIRST 20u
#define NUM_CHANNELS        14u
#define LAST_CHANNEL        14
/* Entries of the two tables the sweep reads back: the RF pair of the
 * second Wi-Fi RF gain setting and the baseband pair for one stage. */
#define RF_DC_SECOND_WIFI   10u
#define BB_DC_ONE_STAGE     1u

/* How a step ended. */
#define STEP_FAILED         0u
#define STEP_CONVERGED      1u
#define STEP_CLOSE          2u      /* never within tolerance, but both
                                       residuals small at least once in
                                       quiet conditions */

/* Internal I2C: a field of the baseband block that is zeroed for the
 * Bluetooth measurement and put back; perhaps a filter or blocker
 * setting that would disturb it. */
#define BBFILT_REG_15       15u
#define RXRF_REG_TANK_A     4u
#define RXRF_REG_TANK_B     7u

static const uint16_t stage_code[4] = { 0, 1, 5, 13 };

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

static int16_t limit_code(int16_t v)
{
    if (v > DC_MAX)
        v = DC_MAX;
    return (int16_t)(v < 0 ? 0 : v);
}

static uint32_t pack(const int16_t *c)
{
    return (uint32_t)(uint16_t)c[0] << 16 | (uint16_t)c[1];
}

/*
 * Tune to a channel for a measurement: the synthesiser only, no
 * bandwidth, gain or power work.
 *
 * Section 3.1.
 */
void cedar_rx_dc_retune(struct cedar_phy *phy, int8_t channel)
{
    (void)cedar_synth_retune(phy, channel, phy->board.xtal_sel, 0);
    phy->cal.channel = channel;
}

/* How far to move a correction for a residual.  Below the tolerance
 * the proportional step is dropped; the step is then the sign of the
 * residual, or, while the first reading of the round is itself far
 * off, that reading. */
static int16_t step_size(int32_t resid, int32_t first, int32_t mul,
                         unsigned sh, int32_t thr)
{
    int16_t d = 0;

    if (abs32(resid) >= thr)
        d = (int16_t)(uint16_t)(uint32_t)
            asr32((int32_t)((uint32_t)mul * (uint32_t)resid), sh);
    if (d == 0) {
        if (abs32(first) > LARGE_OFFSET)
            d = (int16_t)(uint16_t)(uint32_t)asr32(first, sh);
        else
            d = (int16_t)((resid > 0) - (resid < 0));
    }
    return d;
}

static int16_t limit_step(int16_t d)
{
    if (d > HIGH_GAIN_STEP_MAX)
        return HIGH_GAIN_STEP_MAX;
    return (int16_t)(d < -HIGH_GAIN_STEP_MAX ? -HIGH_GAIN_STEP_MAX : d);
}

/*
 * One calibration step: close the loop on one correction pair at the
 * gain that is on the bus.
 *
 * mode 1 works on the baseband pair: the residual is the offset
 * itself, with the RF correction fixed.  One DAC step moves it by more
 * the more stages are on, hence the smaller step and the wider
 * tolerance with the stage count read back from the bus.
 *
 * Any other mode works on the RF pair.  There the residual is the
 * difference between two readings, with the first baseband stage off
 * and on: an offset that enters before that stage changes with its
 * gain, one behind it does not, so the difference isolates the RF
 * offset and the loop nulls it without knowing the baseband offsets.
 * At RF gains above the two lowest a round moves at most 5 DAC steps.
 * A reading taken while a signal is on the air (power above 44) is
 * not stepped on.
 *
 * c: the pair, starting point and result.  The result is the pair
 * that was measured last, limited to 0..511; the correction computed
 * in the last round is discarded.  Returns STEP_CONVERGED, STEP_CLOSE
 * or STEP_FAILED.
 *
 * An RF step leaves the baseband gain word at "first stage on".
 *
 * Section 3.2.
 */
uint8_t cedar_rx_dc_step(uint8_t mode, uint16_t n, int16_t *c)
{
    bool bb = mode == MODE_BB;
    unsigned rounds = bb ? ROUNDS_BB : ROUNDS_RF;
    int16_t a = c[0], b = c[1];
    int32_t e0[3] = { 0, 0, 0 };
    uint16_t w = cedar_hal_rom47_pbus_rd(PBUS_BB_GAIN);
    uint16_t g = cedar_hal_rom47_pbus_rd(PBUS_CHAIN_EN);
    unsigned nb = popcount(w & 0x3fu);
    int32_t thr = bb && nb >= 3 ? (int32_t)nb - 1 : 1;
    uint8_t word = bb ? WORD_BB : WORD_RF;
    uint8_t good = 0;
    uint8_t flag = STEP_FAILED;

    for (unsigned round = 1; ; round++) {
        int32_t i, q, p, mul;
        unsigned sh;
        int16_t da, db;

        c[0] = a;
        c[1] = b;
        cedar_rom46_pbus_force_test(BUS_DC_I, word, (uint16_t)a);
        cedar_rom46_pbus_force_test(BUS_DC_Q, word, (uint16_t)b);

        if (bb) {
            int32_t e[3];

            cedar_hal_delay_us(SETTLE_US);
            cedar_est_quietest(n, e);
            i = e[0];
            q = e[1];
            p = e[2];
            mul = 2;
            sh = nb >= 2 ? nb - 1 : 0;
        } else {
            int32_t e1[3];

            cedar_rom46_pbus_force_test(PBUS_BB_GAIN, 0);
            cedar_hal_delay_us(SETTLE_US);
            cedar_est_quietest(n, e0);
            cedar_rom46_pbus_force_test(PBUS_BB_GAIN, BB_FIRST_STAGE);
            cedar_hal_delay_us(SETTLE_US);
            cedar_est_quietest(n, e1);
            i = e1[0] - e0[0];
            q = e1[1] - e0[1];
            p = e1[2] > e0[2] ? e1[2] : e0[2];
            mul = 1;
            sh = 0;
        }

        da = step_size(i, e0[0], mul, sh, thr);
        db = step_size(q, e0[1], mul, sh, thr);

        if (!bb) {
            if (p > POWER_STEP_MAX)
                da = db = 0;
            else if (abs32(i) <= CLOSE_ENOUGH && abs32(q) <= CLOSE_ENOUGH)
                good++;
            if (g > CHAIN_LOW_RF_GAIN) {
                da = limit_step(da);
                db = limit_step(db);
            }
        }

        if (abs32(i) <= thr && abs32(q) <= thr && p <= POWER_ACCEPT_MAX) {
            flag = STEP_CONVERGED;
            break;
        }
        if (abs32(i) > thr)
            a = (int16_t)(uint16_t)(uint32_t)(a - da);
        if (abs32(q) > thr)
            b = (int16_t)(uint16_t)(uint32_t)(b - db);
        a = limit_code(a);
        b = limit_code(b);
        if (round == rounds) {
            if (good != 0)
                flag = STEP_CLOSE;
            break;
        }
    }

    c[0] = limit_code(c[0]);
    c[1] = limit_code(c[1]);
    cedar_rom46_pbus_force_test(BUS_DC_I, word, (uint16_t)c[0]);
    cedar_rom46_pbus_force_test(BUS_DC_Q, word, (uint16_t)c[1]);
    return flag;
}

/*
 * Order the per-channel results: a channel whose step did not
 * converge takes the word of the nearest channel that did, on the
 * assumption that the offset changes slowly with frequency.  If no
 * channel converged, the failed ones take the word of the nearest
 * "close" channel instead.  Of two at the same distance the lower
 * channel wins.
 *
 * Section 3.4.
 */
void cedar_rx_dc_order(uint32_t *chdc, const uint8_t *flag)
{
    uint8_t want = STEP_CLOSE;

    for (unsigned i = 0; i < NUM_CHANNELS; i++)
        if (flag[i] == STEP_CONVERGED)
            want = STEP_CONVERGED;

    for (unsigned i = 0; i < NUM_CHANNELS; i++) {
        unsigned src = i;
        unsigned best = NUM_CHANNELS;

        if (flag[i] == STEP_CONVERGED)
            continue;
        for (unsigned j = 0; j < NUM_CHANNELS; j++) {
            unsigned dist = j > i ? j - i : i - j;

            if (flag[j] == want && dist < best) {
                best = dist;
                src = j;
            }
        }
        chdc[i] = (chdc[src] & 0xffff0000u) | (chdc[src] & 0x1ffu);
    }
}

/* The Bluetooth receiver works with its tank capacitor codes lowered;
 * the measurement is made that way.  The codes are not put back
 * here. */
static void bt_tank_codes(void)
{
    uint8_t v = cedar_synth_bt_rx_cap_byte(RXRF_REG_TANK_A);

    cedar_hal_i2c_write(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST,
                        RXRF_REG_TANK_A, v);
    v = cedar_synth_bt_rx_cap_byte(RXRF_REG_TANK_B);
    cedar_hal_i2c_write(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST,
                        RXRF_REG_TANK_B, v);
}

static void force_bb_pair(uint32_t word)
{
    cedar_rom46_pbus_force_test(BUS_DC_I, WORD_BB, (uint16_t)(word >> 16));
    cedar_rom46_pbus_force_test(BUS_DC_Q, WORD_BB,
                                (uint16_t)(word & 0x1ffu));
}

/*
 * The sweep: the modes first .. end - 1 in turn, each a series of
 * steps over RF gain settings (mode 0), baseband stage counts (1) or
 * channels (2).  Within a mode every step starts from the result of
 * the step before it.  The Bluetooth run uses mode 0 only and fills
 * rf_dc[0..]; the Wi-Fi run uses all three and fills rf_dc[9..],
 * bb_dc[] and the per-channel words rf_dc[20..33].
 *
 * The tables are read when used: mode 1 forces the RF pair mode 0 has
 * just stored for the second RF gain setting, mode 2 the baseband
 * pair mode 1 has just stored for one stage.
 *
 * Mode 1 always measures at rf[1], whatever n_rf is.  With n_rf of 12
 * the twelfth word of mode 0 lands on channel 1's word, which mode 2
 * then overwrites.
 *
 * The reference has a further branch for modes 3 and up that nothing
 * reaches; it is not implemented, and such a mode does nothing here.
 *
 * Section 3.3.
 */
void cedar_rx_dc_sweep(struct cedar_phy *phy, bool bt, uint8_t first,
                       uint8_t end, const uint8_t *rf, uint8_t n_rf)
{
    uint32_t *chdc = phy->rf_dc + RF_DC_CHANNEL_FIRST;
    uint8_t flag[NUM_CHANNELS] = { 0 };
    int16_t c[2];

    cedar_rom16_set_rxclk_en(true);
    cedar_rom15_set_txclk_en(true);
    cedar_rx_dc_retune(phy, LAST_CHANNEL);

    for (unsigned m = first; m < end; m++) {
        unsigned items, chans = 1;
        unsigned ri = bt ? 0 : RF_DC_WIFI_FIRST;
        unsigned bi = 0, ci = 0;

        if (m == MODE_RF) {
            cedar_rom46_pbus_force_test(BUS_DC_I, WORD_BB, DC_NEUTRAL);
            cedar_rom46_pbus_force_test(BUS_DC_Q, WORD_BB, DC_NEUTRAL);
            items = n_rf;
            c[0] = c[1] = DC_NEUTRAL;
        } else if (m == MODE_BB) {
            uint32_t w = phy->rf_dc[RF_DC_SECOND_WIFI];

            cedar_rom46_pbus_force_test(BUS_DC_I, WORD_RF,
                                        (uint16_t)(w >> 16));
            cedar_rom46_pbus_force_test(BUS_DC_Q, WORD_RF, (uint16_t)w);
            items = 4;
            c[0] = c[1] = DC_NEUTRAL;
        } else if (m == MODE_CHANNEL) {
            uint32_t w = phy->rf_dc[RF_DC_SECOND_WIFI];

            force_bb_pair(phy->bb_dc[BB_DC_ONE_STAGE]);
            items = 1;
            chans = NUM_CHANNELS;
            c[0] = (int16_t)(uint16_t)(w >> 16);
            c[1] = (int16_t)(uint16_t)w;
        } else {
            continue;
        }

        for (unsigned ch = 1; ch <= chans; ch++) {
            if (m == MODE_CHANNEL)
                cedar_rx_dc_retune(phy, (int8_t)ch);
            if (bt)
                bt_tank_codes();
            for (unsigned j = 0; j < items; j++) {
                cedar_rom46_pbus_force_test(PBUS_CHAIN_EN, CHAIN_RX_ON);
                if (m == MODE_RF) {
                    cedar_hal_rom50_pbus_set_rxgain((uint32_t)rf[j] << 8);
                    (void)cedar_rx_dc_step(MODE_RF, EST_SAMPLES, c);
                    phy->rf_dc[ri++] = pack(c);
                } else if (m == MODE_BB) {
                    cedar_hal_rom50_pbus_set_rxgain(
                        (uint32_t)rf[1] << 8 | (uint32_t)stage_code[j] << 3);
                    (void)cedar_rx_dc_step(MODE_BB, EST_SAMPLES, c);
                    phy->bb_dc[bi++] = pack(c);
                } else {
                    cedar_hal_rom50_pbus_set_rxgain(
                        (uint32_t)rf[n_rf - 1] << 8);
                    force_bb_pair(phy->bb_dc[BB_DC_ONE_STAGE]);
                    flag[ci] = cedar_rx_dc_step(MODE_CHANNEL, EST_SAMPLES,
                                                c);
                    chdc[ci] = pack(c);
                    ci++;
                }
            }
        }
    }

    if (!bt)
        cedar_rx_dc_order(chdc, flag);
    else
        cedar_rx_dc_retune(phy, LAST_CHANNEL);
    cedar_rom16_set_rxclk_en(false);
    cedar_rom15_set_txclk_en(false);
}

/* Force the bit of the second enable word that the Bluetooth
 * measurements want, on top of what the bus holds. */
static void bt_enable_bit(void)
{
    uint16_t r = cedar_hal_rom47_pbus_rd(PBUS_ENABLE_2);

    cedar_rom46_pbus_force_test(PBUS_ENABLE_2, (uint16_t)(r | ENABLE_2_BT));
}

/*
 * RX DC calibration of one radio (step B12 of init, while flag bit 8
 * for Bluetooth or bit 17 for Wi-Fi is clear; the caller sets the
 * bit).
 *
 * The receive chain is forced on through the parallel bus with the RX
 * sample clock running, the I/Q correction is switched off so that the
 * estimator sees the raw offsets, and the sweep runs.  The Wi-Fi form
 * first runs the RX I/Q calibration if flag bit 10 says it has not
 * run, and sets that bit: the I/Q step is inside what bit 17 guards.
 *
 * rf: the RF gain settings of the radio's gain table, n_rf of them
 * (1..12; the baseband part needs at least 2).
 *
 * Afterwards: tuned to channel 14, sample clocks off, bus back in
 * memory-driven mode.  The Bluetooth form sets the receive chain up
 * twice around the I/Q switch, as the reference does.
 *
 * Section 3.5.
 */
void cedar_rx_dc_calibrate(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                           uint8_t n_rf)
{
    uint8_t saved = 0;

    if (bt) {
        saved = cedar_hal_i2c_read_mask(CEDAR_I2C_BBFILT,
                                        CEDAR_I2C_BBFILT_HOST,
                                        BBFILT_REG_15, 2, 0);
        cedar_hal_i2c_write_mask(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST,
                                 BBFILT_REG_15, 2, 0, 0);
    }
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_RX_CLK_FIRST, 1);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_RX_CLK_SECOND, 1);
    cedar_rom48_pbus_debugmode();
    cedar_hal_rom52_pbus_xpd_rx_on(0);

    if (bt) {
        bt_enable_bit();
    } else if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_RX_IQ)) {
        cedar_cal_run_rx_iq(phy);
        phy->cal.done_flags |= CEDAR_CAL_FLAG_RX_IQ;
    }

    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_RXIQ_ENABLE, 0);
    cedar_hal_rom52_pbus_xpd_rx_on(0);
    if (bt) {
        bt_enable_bit();
        cedar_rx_dc_sweep(phy, true, MODE_RF, MODE_RF + 1, rf, n_rf);
    } else {
        cedar_rx_dc_sweep(phy, false, MODE_RF, MODE_CHANNEL + 1, rf, n_rf);
    }

    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_RX_CLK_SECOND, 0);
    cedar_hal_rom52_pbus_xpd_rx_on(0);
    cedar_hal_rom49_pbus_workmode();
    if (bt)
        cedar_hal_i2c_write_mask(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST,
                                 BBFILT_REG_15, 2, 0, saved);
}
