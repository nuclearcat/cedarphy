/*
 * Host tests of the receiver calibrations and of the Bluetooth TX
 * power calibration: the baseband estimator primitives, the RX DC
 * calibration from one step up to the driver in both forms, the RX
 * I/Q calibration, and the three functions outside the init path.
 * spec/cal_rx.md, spec/cal_bt_tx.md.
 *
 * The radio is the model of radio_model.h.  Built a second time with
 * CEDAR_USE_HOOK_RX_IQ: our RX DC calibration with the RX I/Q step
 * behind its hook.
 */
#include <stdio.h>
#include <string.h>

#include "cedar_phy.h"
#include "cedar_hal.h"
#include "cedar_hooks.h"
#include "cedar_hybrid.h"
#include "cedar_cal_block.h"
#include "fake_hal.h"
#include "radio_model.h"

static int failures;
static int checks;

#define CHECK_EQ(got, want) do { \
    long long g_ = (long long)(got), w_ = (long long)(want); \
    checks++; \
    if (g_ != w_) { \
        failures++; \
        printf("FAIL %s:%d: %s = %lld (0x%llx), want %lld (0x%llx)\n", \
               __func__, __LINE__, #got, g_, (unsigned long long)g_, \
               w_, (unsigned long long)w_); \
    } \
} while (0)

#define CHECK_NEAR(got, want, tol) do { \
    long long g_ = (long long)(got), w_ = (long long)(want); \
    checks++; \
    if (g_ < w_ - (tol) || g_ > w_ + (tol)) { \
        failures++; \
        printf("FAIL %s:%d: %s = %lld, want %lld +-%d\n", \
               __func__, __LINE__, #got, g_, w_, (int)(tol)); \
    } \
} while (0)

#define REG_ESTM    0x3ff46060u
#define REG_EST     0x3ff4607cu
#define REG_ESTI    0x3ff460dcu
#define REG_ESTQ    0x3ff460e0u
#define REG_ESTP    0x3ff460e4u
#define REG_IQC     0x3ff450dcu
#define REG_TRX     0x3ff460a0u
#define REG_PF      0x3ff46094u
#define REG_TSENS   0x3ff4884cu

static struct cedar_phy phy;

static const uint8_t wifi_rf[12] = {
    0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x48, 0x50, 0x54, 0x58, 0x5c
};
static const uint8_t bt_rf[9] = {
    0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x50, 0x54
};

static void setup(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
    radio_model_install();
    radio_model_typical(16 * 30);
    phy.pwdet_offset = 288;
}

/* What the code does with the log cleared: for sequence checks. */
static void clear_log(void)
{
    uint32_t keep[8];
    static const uint32_t addr[8] = {
        REG_ESTM, REG_EST, REG_IQC, REG_TRX, REG_PF, 0x3ff460b8u,
        0x3ff460bcu, 0x3ff450a8u
    };
    uint8_t i2c67[16], i2c64[8], i2c6b[4];

    for (unsigned i = 0; i < 8; i++)
        keep[i] = fake_reg(addr[i]);
    for (unsigned i = 0; i < 16; i++)
        i2c67[i] = fake_i2c(0x67, (uint8_t)i);
    for (unsigned i = 0; i < 8; i++)
        i2c64[i] = fake_i2c(0x64, (uint8_t)i);
    for (unsigned i = 0; i < 4; i++)
        i2c6b[i] = fake_i2c(0x6b, (uint8_t)i);
    fake_reset();
    for (unsigned i = 0; i < 8; i++)
        fake_set_reg(addr[i], keep[i]);
    for (unsigned i = 0; i < 16; i++)
        fake_set_i2c(0x67, (uint8_t)i, i2c67[i]);
    for (unsigned i = 0; i < 8; i++)
        fake_set_i2c(0x64, (uint8_t)i, i2c64[i]);
    for (unsigned i = 0; i < 4; i++)
        fake_set_i2c(0x6b, (uint8_t)i, i2c6b[i]);
    fake_set_read_hook(radio_model_read);
    fake_set_write_hook(radio_model_write);
}

static size_t count_rom(uint32_t id)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_ROM && fake_at(i)->a[0] == id;
    return n;
}

static size_t count_hook(uint32_t id)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_HOOK && fake_at(i)->a[0] == id;
    return n;
}

static size_t count_on(enum fake_op op, uint32_t addr)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == op && fake_at(i)->a[0] == addr;
    return n;
}

/* Register accesses and delays, as the specs count them. */
static size_t accesses(void)
{
    return fake_count_op(OP_READ) + fake_count_op(OP_READ_RAW)
           + fake_count_op(OP_WRITE);
}

/* ------------------------------------------------------------------ */
/* Estimator primitives (cal_rx 2.1 to 2.4)                            */
/* ------------------------------------------------------------------ */

static void test_est_enable(void)
{
    static const struct { enum fake_op op; uint32_t a0, a1; } want[] = {
        { OP_READ, REG_ESTM, 0 }, { OP_WRITE, REG_ESTM, 0x04000000 },
        { OP_READ, REG_EST, 0 },  { OP_WRITE, REG_EST, 0x00100000 },
        { OP_READ, REG_EST, 0 },  { OP_WRITE, REG_EST, 0x00102000 },
        { OP_READ, REG_EST, 0 },  { OP_WRITE, REG_EST, 0x00102001 },
        { OP_DELAY, 1, 0 },
        { OP_READ, REG_EST, 0 },  { OP_WRITE, REG_EST, 0x00102003 },
        { OP_READ, REG_EST, 0 },
    };

    setup();
    cedar_rom81_iq_est_enable(false, 0x800);
    /* eleven accesses and one delay */
    CHECK_EQ(fake_count(), 12);
    CHECK_EQ(accesses(), 11);
    for (size_t i = 0; i < fake_count() && i < 12; i++) {
        CHECK_EQ(fake_at(i)->op, want[i].op);
        CHECK_EQ(fake_at(i)->a[0], want[i].a0);
        if (want[i].op == OP_WRITE)
            CHECK_EQ(fake_at(i)->a[1], want[i].a1);
    }

    /* other bits of both registers stay; the length is 15 bits */
    setup();
    fake_set_reg(REG_ESTM, 0xf3ffffffu);
    fake_set_reg(REG_EST, 0x7fe60000u);
    cedar_rom81_iq_est_enable(true, 0xffff);
    CHECK_EQ(fake_reg(REG_ESTM), 0xf7ffffffu);
    CHECK_EQ(fake_reg(REG_EST), 0x7ff7ffffu);

    /* a done bit that comes late is waited for, without delays */
    setup();
    det.est_busy = 5;
    cedar_rom81_iq_est_enable(true, 1);
    CHECK_EQ(fake_count(), 17);
    CHECK_EQ(fake_count_op(OP_DELAY), 1);

    /* disable: start off, 1 us, enable off */
    clear_log();
    cedar_rom82_iq_est_disable();
    CHECK_EQ(fake_count(), 5);
    CHECK_EQ(fake_at(1)->a[1] & 0x7fffffffu, 0x00100005u);
    CHECK_EQ(fake_at(2)->op, OP_DELAY);
    CHECK_EQ(fake_at(2)->a[0], 1);
    CHECK_EQ(fake_at(4)->a[1] & 0x7fffffffu, 0x00100004u);
}

/* Fixed sums instead of the model: only the done bit is supplied. */
static uint32_t sums[3];

static uint32_t fixed_sums(uint32_t addr, uint32_t value)
{
    if (addr == REG_EST)
        return value | 1u << 31;
    if (addr == REG_ESTI)
        return sums[0];
    if (addr == REG_ESTQ)
        return sums[1];
    if (addr == REG_ESTP)
        return sums[2];
    return value;
}

static void test_estimate(void)
{
    int32_t e[3];
    size_t first_sum = 0;

    /* eighteen accesses and two delays; the sums are read once each,
     * I, Q, power, before the estimator is switched off */
    setup();
    cedar_rom83_dc_iq_est(true, 0x800, e);
    CHECK_EQ(accesses(), 18);
    CHECK_EQ(fake_count_op(OP_DELAY), 2);
    CHECK_EQ(fake_count(), 20);
    for (size_t i = 0; i < fake_count(); i++)
        if (fake_at(i)->op == OP_READ && fake_at(i)->a[0] == REG_ESTI)
            first_sum = i;
    CHECK_EQ(first_sum, 12);
    CHECK_EQ(fake_at(13)->a[0], REG_ESTQ);
    CHECK_EQ(fake_at(14)->a[0], REG_ESTP);
    CHECK_EQ(fake_reg(REG_EST) & 3u, 0);

    /* the arithmetic: six fractional bits dropped by an arithmetic
     * shift, then a division by n + 1 that rounds toward zero */
    fake_reset();
    fake_set_read_hook(fixed_sums);
    sums[0] = (uint32_t)(-645 * 64 + 5);        /* >> 6: -645 */
    sums[1] = 77 * 64 + 63;                     /* 77 */
    sums[2] = 10 * 520;                         /* t = 520 */
    cedar_rom83_dc_iq_est(true, 9, e);
    CHECK_EQ(e[0], -64);
    CHECK_EQ(e[1], 7);
    /* 8 * 520 - (64 * 64 + 49) = 15 */
    CHECK_EQ(e[2], (cedar_rom93_linear_to_db(15, 0) + 8) >> 4);

    /* less power than the means account for counts as none */
    sums[2] = 10 * 100;
    cedar_rom83_dc_iq_est(true, 9, e);
    CHECK_EQ(e[2], (cedar_rom93_linear_to_db(0, 0) + 8) >> 4);

    /* n of 0xffff divides by 65536 */
    sums[0] = (uint32_t)(3 * 65536 * 64);
    sums[1] = (uint32_t)(-(2 * 65536 - 1) * 64);
    sums[2] = 0;
    cedar_rom83_dc_iq_est(true, 0xffff, e);
    CHECK_EQ(e[0], 3);
    CHECK_EQ(e[1], -1);
    /* the power figure stays within 0..87 */
    sums[0] = sums[1] = 0;
    sums[2] = 0x7fffffff;
    cedar_rom83_dc_iq_est(true, 0, e);
    CHECK_EQ(e[2] >= 0 && e[2] <= 87, 1);
}

static void test_quietest(void)
{
    int32_t e[3], quiet;

    /* quiet at once: one estimate */
    setup();
    cedar_est_quietest(0x800, e);
    CHECK_EQ(det.est_runs, 1);
    CHECK_EQ(e[2] <= 35, 1);
    quiet = e[2];

    /* a burst on the first: the second is quiet and ends it */
    setup();
    det.rx_burst = 1;
    cedar_est_quietest(0x800, e);
    CHECK_EQ(det.est_runs, 2);
    CHECK_EQ(e[2], quiet);

    /* never quiet: ten estimates, the lowest reading kept */
    setup();
    det.rx_burst = 100;
    cedar_est_quietest(0x800, e);
    CHECK_EQ(det.est_runs, 10);
    CHECK_EQ(e[2] > 47, 1);

    /* acceptable but not quiet: three */
    setup();
    det.rx_noise = 8192;
    cedar_rom83_dc_iq_est(true, 0x800, e);
    CHECK_EQ(e[2] > 35 && e[2] <= 47, 1);
    det.est_runs = 0;
    cedar_est_quietest(0x800, e);
    CHECK_EQ(det.est_runs, 3);

    /* two bursts, then acceptable: ends with the third */
    setup();
    det.rx_noise = 8192;
    det.rx_burst = 2;
    cedar_est_quietest(0x800, e);
    CHECK_EQ(det.est_runs, 3);
    CHECK_EQ(e[2] <= 47, 1);
}

/* ------------------------------------------------------------------ */
/* Entry 84 (cal_rx 2.5)                                               */
/* ------------------------------------------------------------------ */

static void test_dco_cal(void)
{
    static const uint16_t stage_bits[4] = { 0x00, 0x20, 0x28, 0x2c };
    int16_t c[4] = { 0x100, 0x100, 0, 0 };

    setup();
    for (unsigned i = 0; i < 4; i++) {
        int tol = i >= 3 ? 15 : 5;

        cedar_rom46_pbus_force_test(1, 2, (uint16_t)(stage_bits[i] + 128));
        cedar_rom84_pbus_rx_dco_cal(4000, c, 10, false, false);
        /* what is on the bus is what is reported, and it nulls both
         * arms to within the tolerance of the last stage */
        CHECK_EQ(det.pbus[2][1], (uint16_t)c[0]);
        CHECK_EQ(det.pbus[3][1], (uint16_t)c[1]);
        CHECK_EQ(det.pbus[2][2], (uint16_t)c[2]);
        CHECK_EQ(det.pbus[3][2], (uint16_t)c[3]);
        CHECK_NEAR(rm_est_mean4(0) / 4, 0, i >= 4 ? 5 : tol);
        CHECK_NEAR(rm_est_mean4(1) / 4, 0, tol);
        CHECK_NEAR(c[0], radio_rx_rf_hidden(0), 16);
        CHECK_NEAR(c[1], radio_rx_rf_hidden(1), 16);
    }
    CHECK_EQ(fake_count_op(OP_PRINTF), 0);

    /* nothing to correct: one round per stage.  Two neutral forces,
     * then per stage two forces, the delay and one estimate */
    setup();
    det.rx_rf_hidden[0] = det.rx_rf_hidden[1] = 0x100;
    det.rx_bb_hidden[0] = det.rx_bb_hidden[1] = 0x100;
    c[0] = c[1] = 0x100;
    clear_log();
    cedar_rom84_pbus_rx_dco_cal(4000, c, 10, false, false);
    CHECK_EQ(det.est_runs, 2);
    CHECK_EQ(accesses(), 1 + 2 * 5 + 2 * (2 * 5 + 18));
    CHECK_EQ(fake_count_op(OP_DELAY), 2 * (1 + 2));
    CHECK_EQ(c[2], 0x100);
    CHECK_EQ(c[3], 0x100);

    /* fine steps 6 and 7 have no table entry: the RF stage is not
     * corrected, and its twelve rounds run out */
    setup();
    cedar_rom46_pbus_force_test(1, 2, 6 << 6);
    c[0] = c[1] = 0x100;
    det.rx_bb_hidden[0] = det.rx_bb_hidden[1] = 0x100;
    cedar_rom84_pbus_rx_dco_cal(100, c, 3, false, false);
    CHECK_EQ(c[0], 0x100);
    CHECK_EQ(c[1], 0x100);
    CHECK_EQ(det.est_runs >= 12 + 1, 1);

    /* a starting value far out is limited, in half steps, to 0..0x3fe */
    setup();
    det.rx_rf_hidden[0] = 0x1ff + 60;           /* out of reach */
    det.rx_rf_hidden[1] = -60;
    c[0] = 0x1f0;
    c[1] = 0x008;
    cedar_rom84_pbus_rx_dco_cal(100, c, 3, false, false);
    CHECK_EQ(c[0], 0x1ff);
    CHECK_EQ(c[1], 0);

    /* prints: per round two, per stage two, one at the end */
    setup();
    det.rx_rf_hidden[0] = det.rx_rf_hidden[1] = 0x100;
    det.rx_bb_hidden[0] = det.rx_bb_hidden[1] = 0x100;
    c[0] = c[1] = 0x100;
    cedar_rom84_pbus_rx_dco_cal(100, c, 3, true, true);
    CHECK_EQ(fake_count_op(OP_PRINTF), 2 * 2 + 2 * 2 + 1);
    setup();
    c[0] = c[1] = 0x100;
    det.rx_rf_hidden[0] = det.rx_rf_hidden[1] = 0x100;
    det.rx_bb_hidden[0] = det.rx_bb_hidden[1] = 0x100;
    cedar_rom84_pbus_rx_dco_cal(100, c, 3, true, false);
    CHECK_EQ(fake_count_op(OP_PRINTF), 3);
}

/* ------------------------------------------------------------------ */
/* One step (cal_rx 3.2)                                               */
/* ------------------------------------------------------------------ */

static void rx_gain(uint8_t rf, unsigned stage_code)
{
    cedar_rom46_pbus_force_test(0, 1, 0x184);
    cedar_hal_rom50_pbus_set_rxgain((uint32_t)rf << 8 | stage_code << 3);
}

static void test_step_rf(void)
{
    int16_t c[2] = { 0x100, 0x100 };
    size_t n;

    /* lowest RF gain: the loop steps by the reading itself and is
     * there in the second round */
    setup();
    rx_gain(0x00, 0);
    CHECK_EQ(det.pbus[0][1], 0x184);
    clear_log();
    CHECK_EQ(cedar_rx_dc_step(0, 0x800, c), 1);
    CHECK_EQ(c[0], 0x0f0);
    CHECK_EQ(c[1], 0x10c);
    CHECK_EQ(det.est_runs, 4);
    /* two read-backs, two rounds of 62, the final two forces */
    CHECK_EQ(accesses() + fake_count_op(OP_DELAY), 2 + 2 * 62 + 10);
    /* the read-backs come first: baseband gain word, then enables */
    CHECK_EQ(fake_at(0)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(0)->a[0], 0x600060acu);
    CHECK_EQ(fake_at(1)->a[0], 0x600060a8u);
    /* the baseband gain word is left at "first stage on" */
    CHECK_EQ(det.pbus[1][2], 32);
    CHECK_EQ(det.pbus[2][1], 0x0f0);
    CHECK_EQ(det.pbus[3][1], 0x10c);

    /* a round: pair, gain 0, 10 us, estimate, gain 32, 10 us, estimate */
    setup();
    det.rx_rf_hidden[0] = det.rx_rf_hidden[1] = 0x100;
    rx_gain(0x00, 0);
    c[0] = c[1] = 0x100;
    clear_log();
    CHECK_EQ(cedar_rx_dc_step(0, 0x800, c), 1);
    n = 2;
    CHECK_EQ(fake_at(n + 1)->a[1] & 0x1fffeu, (0x100u << 6 | 2u << 2 | 1u << 15 | 2u));
    CHECK_EQ(fake_at(n + 6)->a[1] & 0x1fffeu, (0x100u << 6 | 3u << 2 | 1u << 15 | 2u));
    CHECK_EQ(fake_at(n + 11)->a[1] & 0x1fffeu, (0u << 6 | 1u << 2 | 2u << 15 | 2u));
    CHECK_EQ(fake_at(n + 15)->op, OP_DELAY);
    CHECK_EQ(fake_at(n + 15)->a[0], 10);
    CHECK_EQ(fake_at(n + 36 + 1)->a[1] & 0x1fffeu,
             (32u << 6 | 1u << 2 | 2u << 15 | 2u));
    CHECK_EQ(fake_at(n + 36 + 5)->op, OP_DELAY);
    CHECK_EQ(fake_count(), 2 + 62 + 10);

    /* higher RF gain: at most 5 DAC steps a round */
    setup();
    rx_gain(0x50, 0);
    CHECK_EQ(det.pbus[0][1] > 0x186, 1);
    det.flat_rx = 1;
    det.rx_rf_hidden[0] = 0x100 - 22;
    det.rx_rf_hidden[1] = 0x100 + 3;
    c[0] = c[1] = 0x100;
    CHECK_EQ(cedar_rx_dc_step(0, 0x800, c), 1);
    CHECK_EQ(c[0], 0x100 - 22);
    CHECK_EQ(c[1], 0x100 + 3);
    /* 5, 5, 5, 5, then 2: found in the sixth round */
    CHECK_EQ(det.est_runs, 12);

    /* a signal on the air: the rounds affected do not step, and none
     * of them can accept */
    setup();
    rx_gain(0x00, 0);
    det.rx_burst = 1000;
    c[0] = c[1] = 0x100;
    CHECK_EQ(cedar_rx_dc_step(0, 0x800, c), 0);
    CHECK_EQ(c[0], 0x100);
    CHECK_EQ(c[1], 0x100);
    CHECK_EQ(det.est_runs, 16 * 2 * 10);

    /* out of reach but close: "close" */
    setup();
    rx_gain(0x00, 0);
    det.rx_rf_hidden[0] = -6;
    det.rx_rf_hidden[1] = 0x1ff + 7;
    c[0] = 3;
    c[1] = 0x1fc;
    CHECK_EQ(cedar_rx_dc_step(0, 0x800, c), 2);
    CHECK_EQ(c[0], 0);
    CHECK_EQ(c[1], 0x1ff);
    CHECK_EQ(det.est_runs, 32);

    /* out of reach and far: failed */
    setup();
    rx_gain(0x00, 0);
    det.rx_rf_hidden[0] = -40;
    c[0] = 0x100;
    c[1] = 0x100;
    CHECK_EQ(cedar_rx_dc_step(0, 0x800, c), 0);
    CHECK_EQ(c[0], 0);

    /* a starting pair out of range comes back limited */
    setup();
    det.rx_burst = 1000;
    rx_gain(0x00, 0);
    c[0] = 0x250;
    c[1] = -3;
    (void)cedar_rx_dc_step(0, 0x800, c);
    CHECK_EQ(c[0], 0x1ff);
    CHECK_EQ(c[1], 0);

    /* any mode but 1 is the RF form */
    setup();
    rx_gain(0x00, 0);
    c[0] = c[1] = 0x100;
    CHECK_EQ(cedar_rx_dc_step(2, 0x800, c), 1);
    CHECK_EQ(c[0], 0x0f0);
    CHECK_EQ(det.pbus[1][2], 32);
}

static void test_step_bb(void)
{
    static const unsigned code[4] = { 0, 1, 5, 13 };

    for (unsigned j = 0; j < 4; j++) {
        int16_t c[2] = { 0x100, 0x100 };
        int thr = j >= 3 ? 2 : 1;

        setup();
        /* the RF pair right for this gain */
        rx_gain(0x04, code[j]);
        cedar_rom46_pbus_force_test(2, 1, (uint16_t)radio_rx_rf_hidden(0));
        cedar_rom46_pbus_force_test(3, 1, (uint16_t)radio_rx_rf_hidden(1));
        CHECK_EQ(radio_rx_stages(), (int)j);
        clear_log();
        CHECK_EQ(cedar_rx_dc_step(1, 0x800, c), 1);
        CHECK_NEAR(rm_est_mean4(0) / 4, 0, thr);
        CHECK_NEAR(rm_est_mean4(1) / 4, 0, thr);
        CHECK_NEAR(c[0], 0x104, 3);
        CHECK_NEAR(c[1], 0x0f9, 3);
        CHECK_EQ(det.pbus[2][2], (uint16_t)c[0]);
        CHECK_EQ(det.pbus[3][2], (uint16_t)c[1]);
        /* the gain word is not touched in this form */
        CHECK_EQ(det.pbus[1][2], (j >= 1 ? 32u : 0u) | (j >= 2 ? 8u : 0u)
                                 | (j >= 3 ? 4u : 0u));
        /* one estimate a round, and the 10 us before it */
        CHECK_EQ(fake_count_op(OP_DELAY), 3 * det.est_runs);
    }

    /* eight rounds at most; a burst does not stop the stepping here,
     * only the acceptance */
    {
        int16_t c[2] = { 0x100, 0x100 };

        setup();
        rx_gain(0x04, 0);
        cedar_rom46_pbus_force_test(2, 1, (uint16_t)radio_rx_rf_hidden(0));
        cedar_rom46_pbus_force_test(3, 1, (uint16_t)radio_rx_rf_hidden(1));
        det.rx_burst = 1000;
        CHECK_EQ(cedar_rx_dc_step(1, 0x800, c), 0);
        CHECK_EQ(det.est_runs, 8 * 10);
        CHECK_NEAR(c[0], 0x104, 3);
        CHECK_NEAR(c[1], 0x0f9, 3);
    }
}

/* ------------------------------------------------------------------ */
/* Ordering (cal_rx 3.4)                                               */
/* ------------------------------------------------------------------ */

static void test_order(void)
{
    uint32_t w[14];
    uint8_t f[14];

    /* converged channels keep theirs; the others take the nearest
     * converged one, the lower of two at the same distance */
    for (unsigned i = 0; i < 14; i++)
        w[i] = 0x01000100u + i * 0x00010001u;
    memset(f, 0, sizeof(f));
    f[2] = 1;
    f[6] = 1;
    f[7] = 2;
    f[13] = 2;
    cedar_rx_dc_order(w, f);
    CHECK_EQ(w[0], 0x01020102u);
    CHECK_EQ(w[1], 0x01020102u);
    CHECK_EQ(w[2], 0x01020102u);
    CHECK_EQ(w[3], 0x01020102u);
    CHECK_EQ(w[4], 0x01020102u);    /* 2 and 6 equally near */
    CHECK_EQ(w[5], 0x01060106u);
    CHECK_EQ(w[6], 0x01060106u);
    CHECK_EQ(w[7], 0x01060106u);    /* "close" counts for nothing */
    CHECK_EQ(w[13], 0x01060106u);

    /* none converged: the failed ones take the nearest close one, and
     * a close one keeps its own, low half cut to 9 bits */
    for (unsigned i = 0; i < 14; i++)
        w[i] = 0x0100fe00u + i * 0x00010001u;
    memset(f, 0, sizeof(f));
    f[3] = 2;
    f[10] = 2;
    f[5] = 7;                       /* neither 1 nor 2 */
    cedar_rx_dc_order(w, f);
    CHECK_EQ(w[0], 0x01030003u);
    CHECK_EQ(w[3], 0x01030003u);
    CHECK_EQ(w[5], 0x01030003u);
    CHECK_EQ(w[6], 0x01030003u);    /* 3 and 10: 3 is nearer */
    CHECK_EQ(w[7], 0x010a000au);    /* 10 is nearer */
    CHECK_EQ(w[10], 0x010a000au);
    CHECK_EQ(w[13], 0x010a000au);

    /* nothing converged or close: every word stays, cut to its fields */
    for (unsigned i = 0; i < 14; i++)
        w[i] = 0x01ff8e00u + i;
    memset(f, 0, sizeof(f));
    cedar_rx_dc_order(w, f);
    for (unsigned i = 0; i < 14; i++)
        CHECK_EQ(w[i], 0x01ff0000u + i);

    /* all converged: untouched, also the bits outside the fields */
    for (unsigned i = 0; i < 14; i++)
        w[i] = 0xffffffffu - i;
    memset(f, 1, sizeof(f));
    cedar_rx_dc_order(w, f);
    for (unsigned i = 0; i < 14; i++)
        CHECK_EQ(w[i], 0xffffffffu - i);
}

/* ------------------------------------------------------------------ */
/* Sweep and driver (cal_rx 3.3, 3.5)                                  */
/* ------------------------------------------------------------------ */

/* The RF gain bits entry 50 puts into the chain-enable word. */
static int rf_bits(uint8_t rf)
{
    return rf >> 3 & 15;
}

static void test_driver_bt(void)
{
    size_t retunes = 0, first_force = 0;

    setup();
    fake_set_i2c(0x67, 15, 0xea);
    fake_set_i2c(0x64, 4, 0x4a);
    fake_set_i2c(0x64, 7, 0x43);
    fake_set_reg(REG_IQC, 0x18001800u);
    phy.rf_dc[9] = 0x12345678u;
    phy.bb_dc[1] = 0x00aa00bbu;
    cedar_rx_dc_calibrate(&phy, true, bt_rf, 9);

    /* nine words, each nulling its RF gain setting on the Bluetooth
     * path; nothing else written */
    for (unsigned i = 0; i < 9; i++) {
        CHECK_NEAR((int)(phy.rf_dc[i] >> 16), 0x0f0 + rf_bits(bt_rf[i]) + 3, 1);
        CHECK_NEAR((int)(phy.rf_dc[i] & 0xffff), 0x10c - rf_bits(bt_rf[i]) + 3,
                   1);
    }
    CHECK_EQ(phy.rf_dc[9], 0x12345678u);
    CHECK_EQ(phy.rf_dc[20], 0);
    CHECK_EQ(phy.bb_dc[1], 0x00aa00bbu);
    /* the driver leaves the flags to its caller */
    CHECK_EQ(phy.cal.done_flags, 0);
    CHECK_EQ(phy.cal.channel, 14);
    CHECK_EQ(count_rom(89), 0);

    /* channel 14 before and after */
    for (size_t i = 0; i < fake_count(); i++)
        if (fake_at(i)->op == OP_ROM61) {
            CHECK_EQ(fake_at(i)->a[0], 14);
            retunes++;
        }
    CHECK_EQ(retunes, 2);
    /* the tank codes lowered by 5, once (one channel) */
    CHECK_EQ(fake_i2c(0x64, 4), 0x45);
    CHECK_EQ(fake_i2c(0x64, 7), 0x41);
    CHECK_EQ(fake_count_op(OP_I2C_READ), 2);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 2);
    /* the filter field zeroed for the measurement and put back */
    CHECK_EQ(fake_at(0)->op, OP_I2C_READ_MASK);
    CHECK_EQ(fake_at(1)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_at(1)->a[5], 0);
    CHECK_EQ(fake_at(fake_count() - 1)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_i2c(0x67, 15), 0xea);
    /* the two clock bits set one at a time, before anything is forced */
    CHECK_EQ(fake_at(3)->a[1], 1u << 14);
    CHECK_EQ(fake_at(5)->a[1], 3u << 14);
    for (size_t i = 0; i < fake_count() && !first_force; i++)
        if (fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_PF
            && (fake_at(i)->a[1] & 2u))
            first_force = i;
    CHECK_EQ(first_force > 5, 1);
    /* afterwards: clocks off, RX I/Q correction off, the other bits
     * of that register as they were, bus memory-driven, the receive
     * chain words as entry 52 leaves them */
    CHECK_EQ(fake_reg(REG_TRX) >> 14 & 15u, 0);
    CHECK_EQ(fake_reg(REG_IQC), 0x10001800u);
    CHECK_EQ(fake_reg(REG_PF) & 1u, 0);
    CHECK_EQ(det.pbus[1][1], 0x189);
    CHECK_EQ(det.pbus[0][1], 0x184);
    CHECK_EQ(det.pbus[1][2], 0);
}

static void check_wifi_tables(uint8_t n_rf)
{
    for (unsigned i = 0; i < n_rf && i < 11; i++) {
        CHECK_NEAR((int)(phy.rf_dc[9 + i] >> 16),
                   0x0f0 + rf_bits(wifi_rf[i]), 1);
        CHECK_NEAR((int)(phy.rf_dc[9 + i] & 0xffff),
                   0x10c - rf_bits(wifi_rf[i]), 1);
    }
    for (unsigned i = 0; i < 4; i++) {
        CHECK_NEAR((int)(phy.bb_dc[i] >> 16), 0x104, 3);
        CHECK_NEAR((int)(phy.bb_dc[i] & 0xffff), 0x0f9, 3);
    }
    for (unsigned i = 0; i < 14; i++) {
        CHECK_NEAR((int)(phy.rf_dc[20 + i] >> 16),
                   0x0f0 + rf_bits(wifi_rf[n_rf - 1]), 1);
        CHECK_NEAR((int)(phy.rf_dc[20 + i] & 0xffff),
                   0x10c - rf_bits(wifi_rf[n_rf - 1]), 1);
    }
}

#ifndef CEDAR_USE_HOOK_RX_IQ
static void check_rx_iq_words(void)
{
    for (unsigned i = 0; i < 4; i++) {
        CHECK_EQ(rm_sext(phy.cal.rx_iq[i] >> 6, 5), 5 + (int)i);
        CHECK_EQ(rm_sext(phy.cal.rx_iq[i], 6), -7 - (int)i);
        CHECK_EQ(phy.cal.rx_iq[i] >> 11, 0);
    }
}
#endif

static void test_driver_wifi(void)
{
    size_t retunes = 0, iq_at = 0, iqc_off = 0, last52 = 0;
    int8_t want_ch[15];

    setup();
    fake_set_reg(REG_IQC, 0x08000800u);
    phy.cal.loopback_iq = (uint16_t)((-3 & 0x1f) << 6 | (5 & 0x3f));
    phy.rf_dc[0] = 0x11112222u;
    cedar_rx_dc_calibrate(&phy, false, wifi_rf, 9);

    check_wifi_tables(9);
    CHECK_EQ(phy.rf_dc[0], 0x11112222u);
    CHECK_EQ(phy.rf_dc[18], 0);
    CHECK_EQ(phy.rf_dc[19], 0);
    /* flag bit 10 is the only one the driver sets */
    CHECK_EQ(phy.cal.done_flags, CEDAR_CAL_FLAG_RX_IQ);
    CHECK_EQ(phy.cal.channel, 14);
    /* no Bluetooth-only work */
    CHECK_EQ(fake_count_op(OP_I2C_READ), 0);
    CHECK_EQ(fake_count_op(OP_I2C_READ_MASK), 0);

    /* channel 14 for the first two sets, then 1 to 14 */
    want_ch[0] = 14;
    for (int i = 1; i <= 14; i++)
        want_ch[i] = (int8_t)i;
    for (size_t i = 0; i < fake_count(); i++)
        if (fake_at(i)->op == OP_ROM61) {
            if (retunes < 15)
                CHECK_EQ(fake_at(i)->a[0], (uint32_t)want_ch[retunes]);
            retunes++;
        }
    CHECK_EQ(retunes, 15);

    /* the RX I/Q step sits between the first set-up of the receive
     * chain and the write that switches the correction off */
    for (size_t i = 0; i < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

#ifdef CEDAR_USE_HOOK_RX_IQ
        if (!iq_at && c->op == OP_HOOK && c->a[0] == 10)
            iq_at = i;
#else
        if (!iq_at && c->op == OP_I2C_WRITE_MASK && c->a[0] == 0x67)
            iq_at = i;
#endif
        if (c->op == OP_WRITE && c->a[0] == REG_IQC
            && !(c->a[1] & 1u << 27) && !iqc_off && iq_at)
            iqc_off = i;
        if (c->op == OP_WRITE && c->a[0] == REG_PF && (c->a[1] & 2u)
            && !iq_at)
            last52 = i;
    }
    /* the two clock bits (4), entry 48 (5), entry 52 (25) come first */
    CHECK_EQ(iq_at, 34);
    CHECK_EQ(last52 < iq_at, 1);
    CHECK_EQ(iqc_off > iq_at, 1);
#ifdef CEDAR_USE_HOOK_RX_IQ
    CHECK_EQ(count_hook(10), 1);
    CHECK_EQ(fake_count_op(OP_HOOK), 1);
    CHECK_EQ(count_rom(89), 0);
    CHECK_EQ(iqc_off, iq_at + 2);
    CHECK_EQ(fake_reg(REG_IQC), 0x00000800u);
#else
    CHECK_EQ(count_hook(10), 0);
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
    CHECK_EQ(count_rom(89), 4);
    check_rx_iq_words();
    /* both corrections from the gain memory again, the RX one off for
     * now; the TX fields hold the loopback word */
    CHECK_EQ(fake_reg(REG_IQC) >> 27 & 3u, 2);
    CHECK_EQ(fake_reg(REG_IQC) >> 11 & 3u, 3);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC), 5), -3);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC) >> 5, 6), 5);
    CHECK_EQ(fake_i2c(0x67, 0) & 0x40, 0);
    CHECK_EQ(fake_i2c(0x64, 4) & 0x80, 0);
#endif
    CHECK_EQ(fake_reg(REG_TRX) >> 14 & 15u, 0);
    CHECK_EQ(fake_reg(REG_PF) & 1u, 0);

    /* with the flag set the I/Q step is left out */
    setup();
    phy.cal.done_flags = CEDAR_CAL_FLAG_RX_IQ | CEDAR_CAL_FLAG_RX_DC;
    phy.cal.rx_iq[2] = 0x123;
    cedar_rx_dc_calibrate(&phy, false, wifi_rf, 9);
    CHECK_EQ(count_rom(89), 0);
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
    CHECK_EQ(phy.cal.rx_iq[2], 0x123);
    CHECK_EQ(phy.cal.done_flags, CEDAR_CAL_FLAG_RX_IQ | CEDAR_CAL_FLAG_RX_DC);
    check_wifi_tables(9);

    /* twelve RF gain settings: the twelfth word of the first set
     * lands on channel 1's, which the third set then replaces */
    setup();
    phy.cal.done_flags = CEDAR_CAL_FLAG_RX_IQ;
    cedar_rx_dc_calibrate(&phy, false, wifi_rf, 12);
    check_wifi_tables(12);
}

/* A channel whose step fails takes its neighbour's word.  On channel
 * 4 the offset is 30 steps away and a signal comes on the air after
 * three rounds: the step ends short, 15 steps off, and failed. */
static unsigned ch4_estimates;
static int rf_base;

static uint32_t noisy_channel(uint32_t addr, uint32_t value)
{
    if (phy.cal.channel == 4) {
        det.rx_rf_hidden[0] = rf_base + 30;
        if (addr == REG_ESTP && ++ch4_estimates > 6)
            det.rx_burst = 1;
    } else {
        det.rx_rf_hidden[0] = rf_base;
    }
    return radio_model_read(addr, value);
}

static void test_sweep_order(void)
{
    unsigned plain;

    setup();
    phy.cal.done_flags = CEDAR_CAL_FLAG_RX_IQ;
    cedar_rx_dc_calibrate(&phy, false, wifi_rf, 9);
    plain = det.est_runs;

    setup();
    phy.cal.done_flags = CEDAR_CAL_FLAG_RX_IQ;
    rf_base = det.rx_rf_hidden[0];
    ch4_estimates = 0;
    fake_set_read_hook(noisy_channel);
    cedar_rx_dc_calibrate(&phy, false, wifi_rf, 9);
    /* the step did run differently: three rounds that moved, thirteen
     * under the signal, and channel 5 had to come back */
    CHECK_EQ(ch4_estimates, 6 + 13 * 2 * 10);
    CHECK_EQ(det.est_runs > plain + 13 * 2 * 10, 1);
    /* and still every channel has the converged word: the fourth as
     * a copy of the third */
    for (unsigned i = 0; i < 14; i++)
        CHECK_EQ(phy.rf_dc[20 + i], phy.rf_dc[20]);
    check_wifi_tables(9);
}

/* ------------------------------------------------------------------ */
/* RX I/Q calibration (cal_rx 4.7)                                     */
/* ------------------------------------------------------------------ */

/* The attenuation each of the four measurements was made with, and
 * the PA code on the bus then. */
static void measurements(uint8_t *att)
{
    unsigned n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        if (fake_at(i)->op == OP_ROM && fake_at(i)->a[0] == 89 && n < 4)
            att[n++] = (uint8_t)fake_at(i)->a[2];
    CHECK_EQ(n, 4);
}

static void rx_iq_start(void)
{
    setup();
    /* as the driver has it */
    cedar_rom48_pbus_debugmode();
    cedar_hal_rom52_pbus_xpd_rx_on(0);
}

static void test_rx_iq(void)
{
    uint16_t out[4];
    uint8_t att[4];

    rx_iq_start();
    fake_set_reg(REG_IQC, 0x10001000u);
    phy.cal.loopback_iq = (uint16_t)((7 & 0x1f) << 6 | (-9 & 0x3f));
    clear_log();
    cedar_rx_iq_calibrate(&phy, false, 128, out, false);
    for (unsigned i = 0; i < 4; i++) {
        CHECK_EQ(rm_sext(out[i] >> 6, 5), 5 + (int)i);
        CHECK_EQ(rm_sext(out[i], 6), -7 - (int)i);
    }
    /* the level was right at once: 24 throughout */
    measurements(att);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(att[i], 24);
    /* loopback on first, with its tank bit; three register updates */
    CHECK_EQ(fake_at(0)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_at(0)->a[0], 0x67);
    CHECK_EQ(fake_at(5)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_at(5)->a[0], 0x64);
    CHECK_EQ(fake_at(5)->a[2], 4);
    CHECK_EQ(fake_at(5)->a[3], 7);
    CHECK_EQ(fake_at(7)->a[1], 0x18001000u);
    CHECK_EQ(fake_at(9)->a[1], 0x08001000u);
    CHECK_EQ(fake_at(11)->a[1], 0x08000000u);
    /* then the transmitter's correction from the loopback word */
    CHECK_EQ(fake_at(13)->a[1], 0x08000007u);
    CHECK_EQ(fake_at(15)->a[1], 0x08000007u | (uint32_t)(-9 & 0x3f) << 5);
    /* afterwards */
    CHECK_EQ(fake_reg(REG_IQC) >> 27 & 3u, 3);
    CHECK_EQ(fake_reg(REG_IQC) >> 12 & 1u, 1);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC) >> 16, 5), 8);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC) >> 21, 6), -10);
    CHECK_EQ(fake_i2c(0x67, 0) & 0x40, 0);
    CHECK_EQ(fake_i2c(0x64, 4) & 0x80, 0);
    CHECK_EQ(fake_reg(REG_TRX) >> 14 & 15u, 0);
    CHECK_EQ(fake_reg(0x3ff460b8u) >> 18 & 1u, 0);
    /* the words of the last pass: weakest PA code, three stages */
    CHECK_EQ(det.pbus[5][1], 0x00);
    CHECK_EQ(det.pbus[1][2], 0x2c + 128);
    CHECK_EQ(det.pbus[0][1], 0x104);
    CHECK_EQ(det.pbus[1][1], 0x1f9);
    CHECK_EQ(det.pbus[4][1], 127);
    CHECK_EQ(fake_count_op(OP_PRINTF), 0);
    /* every measurement agreed at its second pass: 2 passes of two
     * estimator runs for each word, one run per probe, and the DC
     * searches */
    CHECK_EQ(count_on(OP_WRITE, 0x600060b8u), 4 * 2 * (1 + 2));

    /* far too strong: the next weaker PA code first, then 6 dB of
     * attenuation; with the weakest code 6 dB twice */
    rx_iq_start();
    det.lb_power = 20000 * 4096;
    cedar_rx_iq_calibrate(&phy, false, 128, out, false);
    measurements(att);
    CHECK_EQ(att[0], 48);
    CHECK_EQ(att[1], 48);
    CHECK_EQ(att[2], 48);
    CHECK_EQ(att[3], 72);

    /* a little too strong: the weaker code is enough, 24 stays */
    rx_iq_start();
    det.lb_power = 20000 * 64;
    cedar_rx_iq_calibrate(&phy, false, 128, out, false);
    measurements(att);
    CHECK_EQ(att[0], 24);
    CHECK_EQ(att[3], 48);

    /* too weak: no attenuation with the strongest code; otherwise the
     * stronger code first */
    rx_iq_start();
    det.lb_power = 8000;
    cedar_rx_iq_calibrate(&phy, false, 128, out, false);
    measurements(att);
    CHECK_EQ(att[0], 0);
    CHECK_EQ(att[1], 24);
    rx_iq_start();
    det.lb_power = 2;
    cedar_rx_iq_calibrate(&phy, false, 128, out, false);
    measurements(att);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(att[i], 0);

    /* Bluetooth form: the path bit on top of the loopback word */
    rx_iq_start();
    cedar_rx_iq_calibrate(&phy, true, 128, out, false);
    CHECK_EQ(count_on(OP_WRITE, REG_PF) > 0, 1);
    CHECK_EQ(rm_sext(out[0] >> 6, 5), 5);

    /* prints: per probe one, per word one, and the ROM's */
    rx_iq_start();
    cedar_rx_iq_calibrate(&phy, false, 128, out, true);
    CHECK_EQ(fake_count_op(OP_PRINTF) >= 8, 1);
    CHECK_EQ(count_on(OP_READ, REG_ESTI) >= 4, 1);
}

/* ------------------------------------------------------------------ */
/* Bluetooth TX power calibration (cal_bt_tx 2)                        */
/* ------------------------------------------------------------------ */

static void bt_setup(void)
{
    setup();
    for (unsigned g = 0; g < 4; g++) {
        phy.cal.tx_cap[3 * g] = 9;
        phy.cal.tx_cap[3 * g + 1] = 5;
        phy.cal.tx_cap[3 * g + 2] = 2;
    }
    for (unsigned i = 0; i < 4; i++)
        phy.cal.bt_tx_dc[1][i] = (uint16_t)(0x101 + i);
    phy.cal.bt_atten_diff[0] = 77;
    /* a level that puts the first search inside its window */
    det.top16 -= 16 * 8;
}

/* How often a value was forced on a bus word. */
static size_t forced(unsigned bus, unsigned word, unsigned value)
{
    uint32_t want = value << 6 | bus << 2 | word << 15 | 2u;
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_PF
             && (fake_at(i)->a[1] & 0x1fffeu) == want;
    return n;
}

/* The first search of the calibration, made by hand. */
static int8_t first_search(void)
{
    uint8_t target = 46;
    int8_t r;
    uint16_t v;

    (void)cedar_synth_retune(&phy, 7, phy.board.xtal_sel, 0);
    cedar_rom91_set_txcap_reg(phy.cal.tx_cap, 7);
    cedar_txcal_mode_on(&phy, 1);
    cedar_rom46_pbus_force_test(5, 1, phy.bt_pa_code);
    cedar_rom46_pbus_force_test(1, 2, 0x20);
    v = cedar_hal_rom47_pbus_rd(1, 1);
    cedar_rom46_pbus_force_test(1, 1, (uint16_t)(v | 2u));
    cedar_hal_rom55_pbus_set_dco(phy.cal.bt_tx_dc[1]);
    cedar_rom97_rfcal_pwrctrl(32, &target, 1, 11, &r, phy.pwdet_offset, 35,
                              false);
    cedar_rom73_txcal_work_mode();
    return r;
}

static void test_bt_gain_index(void)
{
    CHECK_EQ(cedar_bt_bb_gain(0), 0);
    CHECK_EQ(cedar_bt_bb_gain(1), 0x20);
    CHECK_EQ(cedar_bt_bb_gain(2), 0x30);
    CHECK_EQ(cedar_bt_bb_gain(3), 0x20);
    CHECK_EQ(cedar_bt_bb_gain(7), 0x20);
    CHECK_EQ(cedar_bt_bb_gain(0xffff), 0x20);
}

static void test_bt_power(void)
{
    static const uint32_t want_ch[4] = { 7, 1, 3, 11 };
    size_t retunes = 0;
    int8_t r1, r;
    uint16_t pa, bb;

    /* flag set: nothing at all */
    bt_setup();
    phy.cal.done_flags = CEDAR_CAL_FLAG_BT_TX_POWER;
    cedar_bt_tx_power_calibrate(&phy);
    CHECK_EQ(fake_count(), 0);
    CHECK_EQ(phy.cal.bt_tx_atten, 0);

    /* the first search lands in the window: the PA code stays */
    bt_setup();
    r1 = first_search();
    CHECK_EQ(r1 >= 16 && r1 <= 24, 1);
    bt_setup();
    /* the output network of channels 1 to 3 two steps off: 1 dB less */
    phy.cal.tx_cap[0] = 11;
    cedar_bt_tx_power_calibrate(&phy);
    CHECK_EQ(phy.cal.done_flags, CEDAR_CAL_FLAG_BT_TX_POWER);
    CHECK_EQ(phy.bt_pa_code, 0x7a);
    CHECK_EQ((int8_t)phy.cal.bt_tx_atten, r1);
    CHECK_EQ(phy.cal.bt_bb_gain, 0x20);
    CHECK_EQ(phy.cal.bt_atten_diff[0], 77);     /* never written */
    CHECK_NEAR(phy.cal.bt_atten_diff[1], -4, 1);
    CHECK_EQ(phy.cal.bt_atten_diff[2], phy.cal.bt_atten_diff[1]);
    CHECK_EQ(phy.cal.bt_atten_diff[3], 0);
    CHECK_EQ(phy.cal.bt_atten_diff[4], 0);
    /* the Wi-Fi starting attenuation is not this calibration's */
    CHECK_EQ(phy.tone_atten_start, 60);
    for (size_t i = 0; i < fake_count(); i++)
        if (fake_at(i)->op == OP_ROM61) {
            if (retunes < 4)
                CHECK_EQ(fake_at(i)->a[0], want_ch[retunes]);
            retunes++;
        }
    CHECK_EQ(retunes, 4);
    /* the current channel is not this calibration's either */
    CHECK_EQ(phy.cal.channel, 0);
    /* afterwards: tone off, bus memory-driven, sample clock off */
    CHECK_EQ(fake_reg(0x3ff460b8u) >> 18 & 1u, 0);
    CHECK_EQ(fake_reg(REG_PF) & 1u, 0);
    CHECK_EQ(fake_reg(REG_TRX) >> 16 & 3u, 0);
    /* what was forced: Bluetooth PA code, gain 0x20, the Bluetooth
     * DC row, and the path bit on the second enable word */
    CHECK_EQ(forced(5, 1, 0x7a), 4);
    CHECK_EQ(forced(1, 2, 0x20), 4);
    CHECK_EQ(forced(2, 1, 0x101), 4);
    CHECK_EQ(forced(3, 1, 0x102), 4);
    CHECK_EQ(forced(2, 2, 0x103), 4);
    CHECK_EQ(forced(3, 2, 0x104), 4);
    /* twice per set-up: inside calibration mode and again after */
    CHECK_EQ(forced(1, 1, 124 | 2), 8);
    /* the difference of the last channel is copied on */
    bt_setup();
    phy.cal.tx_cap[6] = 12;                     /* channel 11's group */
    cedar_bt_tx_power_calibrate(&phy);
    CHECK_EQ(phy.cal.bt_atten_diff[1], 0);
    CHECK_NEAR(phy.cal.bt_atten_diff[3], -6, 1);
    CHECK_EQ(phy.cal.bt_atten_diff[4], phy.cal.bt_atten_diff[3]);

    /* a weaker transmitter: below the window.  The code that makes up
     * the difference is chosen and the measurement repeated once */
    bt_setup();
    det.top16 -= 16 * 4;
    r1 = first_search();
    CHECK_EQ(r1 < 16, 1);
    pa = 0x7a;
    bb = 0;
    (void)cedar_tx_analog_gain_select((int16_t)(20 - r1), &pa, &bb, false, 8);
    CHECK_EQ(pa != 0x7a, 1);
    bt_setup();
    det.top16 -= 16 * 4;
    cedar_bt_tx_power_calibrate(&phy);
    CHECK_EQ(phy.bt_pa_code, pa);
    /* the model's power does not follow the PA code: the second
     * search ends where the first did, and that is what is kept */
    CHECK_EQ((int8_t)phy.cal.bt_tx_atten, r1);
    /* two set-ups on the reference channel, the first with the old
     * code, and one on each other channel */
    CHECK_EQ(forced(5, 1, 0x7a), 1);
    CHECK_EQ(forced(5, 1, pa), 4);
    CHECK_EQ(forced(1, 2, 0x20), 5);

    /* a stronger one: above the window, again one more pass only */
    bt_setup();
    det.top16 += 16 * 4;
    r1 = first_search();
    CHECK_EQ(r1 > 24, 1);
    pa = 0x7a;
    (void)cedar_tx_analog_gain_select((int16_t)(20 - r1), &pa, &bb, false, 8);
    bt_setup();
    det.top16 += 16 * 4;
    cedar_bt_tx_power_calibrate(&phy);
    CHECK_EQ(phy.bt_pa_code, pa);
    CHECK_EQ((int8_t)phy.cal.bt_tx_atten, r1);

    /* a PA code that is not a table code counts as gain 8 on this
     * path, which gives another choice than 0 would */
    bt_setup();
    det.top16 += 16 * 4;
    phy.bt_pa_code = 0x5e;
    r = first_search();
    pa = 0x5e;
    (void)cedar_tx_analog_gain_select((int16_t)(20 - r), &pa, &bb, false, 8);
    bb = 0x5e;
    (void)cedar_tx_analog_gain_select((int16_t)(20 - r), &bb, &bb, false, 0);
    CHECK_EQ(pa != bb, 1);
    bt_setup();
    det.top16 += 16 * 4;
    phy.bt_pa_code = 0x5e;
    cedar_bt_tx_power_calibrate(&phy);
    CHECK_EQ(phy.bt_pa_code, pa);
}

/* ------------------------------------------------------------------ */
/* Outside the init path (cal_bt_tx 3)                                 */
/* ------------------------------------------------------------------ */

static void test_exported(void)
{
    /* rerun: three flags cleared, then the set-up for 2437 MHz */
    setup();
    phy.cal.done_flags = 0x00ffffffu;
    phy.rf_dc[0] = 0x00550066u;
    cedar_rx_gain_rerun(&phy, 3);
    CHECK_EQ(phy.cal.done_flags, 0x00ffffffu);
    CHECK_EQ(phy.rx_bb_entries, 28);
    CHECK_EQ(phy.rx_top_rf_gain, 0x50);
    CHECK_EQ(count_rom(63), 1);
    for (size_t i = 0; i < fake_count(); i++)
        if (fake_at(i)->op == OP_ROM && fake_at(i)->a[0] == 63)
            CHECK_EQ(fake_at(i)->a[2], 2437);
    /* the Wi-Fi RX DC calibration ran again, the Bluetooth one and
     * the RX I/Q step did not */
    CHECK_EQ(phy.rf_dc[0], 0x00550066u);
    CHECK_EQ(count_rom(89), 0);
#ifdef CEDAR_USE_HOOK_RX_DC
    CHECK_EQ(count_hook(17), 1);
    CHECK_EQ(count_hook(8), 0);
#else
    check_wifi_tables(9);
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
#endif
    /* the gain memory was written again */
    CHECK_EQ(count_on(OP_WRITE, 0x3ff45038u) > 100, 1);

    /* the level switch: 3 settings left out, or none */
    setup();
    phy.cal.done_flags = 0x00ffffffu;
    cedar_rx_gain_level(&phy, false);
    CHECK_EQ(phy.rx_bb_entries, 22);
    CHECK_EQ(phy.rx_top_rf_gain, 0x5c);
    CHECK_EQ(phy.cal.done_flags, 0x00ffffffu);
    setup();
    phy.cal.done_flags = 0x00ffffffu;
    cedar_rx_gain_level(&phy, true);
    CHECK_EQ(phy.rx_bb_entries, 28);
    CHECK_EQ(phy.rx_top_rf_gain, 0x50);

    /* a set-up that has never run its Bluetooth calibration runs it */
    setup();
    phy.cal.done_flags = 0x00ffffffu & ~CEDAR_CAL_FLAG_BT_RX_DC;
    cedar_rx_gain_rerun(&phy, 3);
    CHECK_EQ(phy.cal.done_flags, 0x00ffffffu);
#ifndef CEDAR_USE_HOOK_RX_DC
    CHECK_EQ(phy.rf_dc[0] != 0, 1);
#endif

    /* power tracking switch: the byte as it comes, and the four
     * updates of the temperature sensor set-up */
    setup();
    cedar_phy_bt_power_track(&phy, 0x55);
    CHECK_EQ(phy.bt_power_track_en, 0x55);
    CHECK_EQ(fake_count(), 8);
    CHECK_EQ(count_on(OP_READ, REG_TSENS), 4);
    CHECK_EQ(count_on(OP_WRITE, REG_TSENS), 4);
    cedar_phy_bt_power_track(&phy, 0);
    CHECK_EQ(phy.bt_power_track_en, 0);
    CHECK_EQ(fake_count(), 16);
}

/* ------------------------------------------------------------------ */
/* State: the saved block and the exchange with the original           */
/* ------------------------------------------------------------------ */

static void test_state(void)
{
    static uint8_t blk[196], out[196];
    static struct cedar_orig_map map;
    static uint8_t pa[2], track;
    struct cedar_cal cal;

    for (unsigned i = 0; i < 196; i++)
        blk[i] = (uint8_t)(i * 7 + 3);
    cedar_cal_block_load(&cal, blk);
    for (unsigned i = 0; i < 5; i++)
        CHECK_EQ(cal.bt_atten_diff[i], (int8_t)blk[139 + i]);
    CHECK_EQ(cal.bt_tx_atten, blk[138]);
    memset(out, 0, sizeof(out));
    cal.bt_atten_diff[3] = -9;
    cedar_cal_block_store(&cal, out);
    CHECK_EQ(out[139], blk[139]);
    CHECK_EQ(out[142], 0xf7);
    CHECK_EQ(out[143], blk[143]);
    CHECK_EQ(out[138], blk[138]);
    CHECK_EQ(out[144], blk[144]);

    /* the Bluetooth PA code goes back with what init wrote; the
     * tracking switch only comes in */
    setup();
    memset(&map, 0, sizeof(map));
    map.bt_pa_code = pa;
    map.bt_power_track_en = &track;
    pa[0] = 0x7a;
    track = 0x33;
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.bt_pa_code, 0x7a);
    CHECK_EQ(phy.bt_power_track_en, 0x33);
    phy.bt_pa_code = 0x16b;
    phy.bt_power_track_en = 1;
    cedar_hybrid_export_init(&phy, &map);
    CHECK_EQ(pa[0], 0x6b);
    CHECK_EQ(pa[1], 0x01);
    cedar_hybrid_export(&phy, &map);
    cedar_hybrid_export_runtime(&phy, &map);
    cedar_hybrid_export_tracking(&phy, &map);
    CHECK_EQ(track, 0x33);
}

int main(void)
{
    test_est_enable();
    test_estimate();
    test_quietest();
    test_dco_cal();
    test_step_rf();
    test_step_bb();
    test_order();
    test_driver_bt();
    test_driver_wifi();
    test_sweep_order();
    test_rx_iq();
    test_bt_gain_index();
    test_bt_power();
    test_exported();
    test_state();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
