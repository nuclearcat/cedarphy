/*
 * Host tests of the transmitter calibrations: the shared tone and
 * detector helpers, the attenuation search, TX capacitor tuning, the
 * supply and temperature reference and the TX power calibration
 * (spec/cal_tx_power.md), and the reference gain of a PA code outside
 * the table on each path (its section 6).
 *
 * Two detectors stand in for the radio.  The "flat" one reads signal
 * equal to reference whatever is transmitted, so that the power
 * reading is exactly the detector offset and every step of a search
 * can be followed by hand.  The "radio" one follows the tone's
 * attenuation and the three capacitor codes, with a compression knee,
 * and shows that the searches arrive where they should.
 */
#include <stdio.h>
#include <string.h>

#include "cedar_phy.h"
#include "cedar_hooks.h"
#include "cedar_hybrid.h"
#include "cedar_cal_block.h"
#include "fake_hal.h"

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

#define REG_TONE1   0x600060b8u
#define REG_TONE2   0x600060bcu
#define REG_TSTEP   0x600050a8u
#define REG_PD      0x3ff4e050u
#define REG_PD2     0x3ff4e05cu
#define REG_SD0     0x3ff4e080u
#define REG_BKO     0x3ff460f8u
#define REG_DG03    0x3ff46004u
#define REG_DG47    0x3ff46008u
#define REG_SARFRC  0x3ff4882cu

static struct cedar_phy phy;

/* ---- detectors ---- */

#define BASELINE   100
#define REF_SAMPLE 1000         /* above the baseline */

static struct {
    int flat;                   /* signal equals reference */
    int top16;                  /* power at attenuation 0, 1/16 dBm */
    int knee16;                 /* above this, 1 dB in gives 0.25 dB */
    int opt[3];                 /* best capacitor codes */
    int offset;                 /* the detector offset the code uses */
    int supply;                 /* when not 0: every sample reads this */
    unsigned busy;              /* PD reads "converting" this often */
} det;

/* 2^(f/48) in 16.16 fixed point. */
static uint32_t pow2_48(unsigned f)
{
    uint64_t m = 65536;

    for (unsigned i = 0; i < f; i++)
        m = m * 66489 / 65536;
    return (uint32_t)m;
}

/* Power of the tone as the radio model has it, 1/16 dBm. */
static int radio_power16(void)
{
    uint32_t tone = fake_reg(REG_TONE1);
    int att = (uint8_t)(0u - ((tone >> 10) & 0xffu));
    int p = det.top16 - 4 * att;
    int cap[3];

    if (p > det.knee16)
        p = det.knee16 + (p - det.knee16) / 4;
    cap[0] = fake_i2c(0x6b, 1) & 15;
    cap[1] = fake_i2c(0x6b, 2) & 15;
    cap[2] = (fake_i2c(0x6b, 2) >> 4) & 7;
    for (int i = 0; i < 3; i++)
        p -= 8 * (cap[i] > det.opt[i] ? cap[i] - det.opt[i]
                                      : det.opt[i] - cap[i]);
    return p;
}

static uint32_t signal_sample(void)
{
    uint32_t tone = fake_reg(REG_TONE1);
    int q, e;
    uint64_t sum;

    if (det.flat)
        return BASELINE + REF_SAMPLE;
    if (!(tone & (1u << 18)))
        return BASELINE;
    q = radio_power16() - det.offset;
    e = q >= 0 ? q / 48 : -((-q + 47) / 48);
    sum = (uint64_t)(2 * REF_SAMPLE) * pow2_48((unsigned)(q - 48 * e));
    sum = e >= 0 ? sum << e : sum >> -e;
    sum >>= 16;
    if (sum > 2 * 3900)
        sum = 2 * 3900;
    return BASELINE + (uint32_t)(sum / 2);
}

static uint32_t detector(uint32_t addr, uint32_t value)
{
    unsigned i;
    uint32_t sample;

    /* busy only once a conversion has been started */
    if (addr == REG_PD && det.busy && (value & 2u)) {
        det.busy--;
        return value | 1u << 25;
    }
    if (addr < REG_SD0 || addr > REG_SD0 + 28)
        return value;
    i = (addr - REG_SD0) / 4;
    if (det.supply)
        sample = (uint32_t)det.supply;
    else if (i >= 6)
        sample = BASELINE;
    else if (i >= 4)
        sample = BASELINE + REF_SAMPLE;
    else if (i >= 2)
        sample = signal_sample();
    else
        sample = 0x123;
    /* the results are stored inverted */
    return ~sample & 0xfffu;
}

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
    fake_set_i2c(0x62, 7, 0x80);
    memset(&det, 0, sizeof(det));
    fake_set_read_hook(detector);
}

/* A flat detector that reads "power" in 1/16 dBm everywhere. */
static void flat(int power16)
{
    fresh();
    det.flat = 1;
    phy.pwdet_offset = (uint16_t)power16;
}

/* A radio: 21 dBm at full tone, linear up to knee. */
static void radio(int knee16)
{
    fresh();
    det.top16 = 16 * 21 + 4 * 43;      /* 21 dBm at attenuation 43 */
    det.knee16 = knee16;
    det.opt[0] = 9;
    det.opt[1] = 5;
    det.opt[2] = 2;
    det.offset = 288;
    phy.pwdet_offset = 288;
    fake_set_i2c(0x6b, 1, 9);
    fake_set_i2c(0x6b, 2, 2 << 4 | 5);
    for (unsigned g = 0; g < 4; g++) {
        phy.cal.tx_cap[3 * g] = 9;
        phy.cal.tx_cap[3 * g + 1] = 5;
        phy.cal.tx_cap[3 * g + 2] = 2;
    }
}

/* Power the radio gives at a tone attenuation, 0.25 dBm, rounded. */
static int radio_quarter_dbm(int att)
{
    uint32_t saved = fake_reg(REG_TONE1);
    int p;

    fake_set_reg(REG_TONE1, (uint32_t)(uint8_t)(0 - att) << 10 | 1u << 18);
    p = radio_power16();
    fake_set_reg(REG_TONE1, saved);
    return (p + 2) >> 2;
}

static size_t count_writes(uint32_t addr)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == addr;
    return n;
}

/* Tone starts: writes of the second generator, which only entry 17
 * makes. */
static size_t tone_starts(void)
{
    return count_writes(REG_TONE2);
}

static size_t count_hook(uint32_t id)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_HOOK && fake_at(i)->a[0] == id;
    return n;
}

/* ---- section 1 ---- */

static void test_conversion(void)
{
    int16_t sig = -1, ref = -1;
    static const uint16_t d[8] = { 7, 9, 700, 720, 1500, 1540, 90, 110 };

    fresh();
    fake_set_read_hook(NULL);
    for (unsigned i = 0; i < 8; i++)
        fake_set_reg(REG_SD0 + 4 * i, ~(uint32_t)d[i]);
    fake_set_reg(REG_PD, 0x00f00002);
    CHECK_EQ(cedar_rom76_get_fm_sar_dout(&sig, &ref),
             (720 + 1500 + 1540 + 90) >> 2);
    CHECK_EQ(sig, 700 + 720 - 200);
    CHECK_EQ(ref, 1500 + 1540 - 200);
    /* start low, start high, 10 us, one status read, eight samples */
    CHECK_EQ(fake_count(), 2 + 2 + 1 + 1 + 8);
    CHECK_EQ(fake_at(0)->op, OP_READ);
    CHECK_EQ(fake_at(0)->a[0], REG_PD);
    CHECK_EQ(fake_at(1)->op, OP_WRITE);
    CHECK_EQ(fake_at(1)->a[1], 0x00f00000);
    CHECK_EQ(fake_at(3)->a[1], 0x00f00002);
    CHECK_EQ(fake_at(4)->op, OP_DELAY);
    CHECK_EQ(fake_at(4)->a[0], 10);
    CHECK_EQ(fake_at(5)->op, OP_READ);
    CHECK_EQ(fake_at(5)->a[0], REG_PD);
    CHECK_EQ(fake_at(6)->a[0], REG_SD0);
    CHECK_EQ(fake_at(13)->a[0], REG_SD0 + 28);

    /* below the baseline: 0 */
    fake_set_reg(REG_SD0 + 24, ~3000u);
    (void)cedar_rom76_get_fm_sar_dout(&sig, &ref);
    CHECK_EQ(sig, 0);
    CHECK_EQ(ref, 0);

    /* the conversion still running: read until idle */
    fresh();
    det.flat = 1;
    det.busy = 3;
    (void)cedar_rom76_get_fm_sar_dout(&sig, &ref);
    CHECK_EQ(fake_count(), 2 + 2 + 1 + 4 + 8);
    CHECK_EQ(sig, 2 * REF_SAMPLE);
    CHECK_EQ(ref, 2 * REF_SAMPLE);
}

static void test_tone_power(void)
{
    /* four readings of 322, summed, rounded, halved: 1/8 dBm */
    flat(322);
    CHECK_EQ(cedar_rom95_meas_tone_pwr_db(&phy, 37), (4 * 322 + 4) / 8);
    CHECK_EQ(tone_starts(), 1);
    /* tone on at 37: the attenuation goes in negated; then off */
    CHECK_EQ(fake_at(0)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(0)->a[0], REG_TONE1);
    CHECK_EQ(fake_at(2)->op, OP_WRITE);
    CHECK_EQ(fake_at(2)->a[0], REG_TONE1);
    CHECK_EQ(fake_at(2)->a[1], 128u | 1u << 18 | (uint32_t)(256 - 37) << 10);
    CHECK_EQ(fake_at(4)->a[0], REG_TONE2);
    CHECK_EQ(fake_at(4)->a[1], 0);
    CHECK_EQ(fake_at(5)->a[0], REG_PD);         /* no settling delay */
    CHECK_EQ(fake_count_op(OP_DELAY), 4);
    CHECK_EQ(fake_reg(REG_TONE1), 128u | (uint32_t)(256 - 37) << 10);
    CHECK_EQ(fake_at(fake_count() - 1)->a[0], REG_TONE1);

    /* a negative mean rounds toward zero */
    flat(0xffff - 2);                           /* reads -3 */
    CHECK_EQ(cedar_rom95_meas_tone_pwr_db(&phy, 0), (-12 + 4) / 8);

    /* the fine step unit: the two low bits of the step go elsewhere */
    flat(100);
    fake_set_reg(REG_TONE1, 0xa0000000);
    fake_set_reg(REG_TSTEP, 0xff);
    (void)cedar_rom95_meas_tone_pwr_db(&phy, 1);
    CHECK_EQ(fake_reg(REG_TSTEP), 0xf0);
    CHECK_EQ(fake_reg(REG_TONE1), 0xa0000000u | 32u | 255u << 10);
}

static void test_cal_mode(void)
{
    size_t n;

    fresh();
    phy.cur_pa_code = 0x6f;
    phy.cur_bb_gain = 0x120;
    cedar_txcal_mode_on(&phy, 0);
    n = fake_count();
    CHECK_EQ(n > 20, 1);
    /* the DAC clock, then the detector with its ADC */
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 1);
    CHECK_EQ(fake_reg(0x3ff460a0) >> 16 & 3, 3);
    CHECK_EQ(fake_reg(0x3ff46094) & 1, 1);      /* bus in forced mode */

    cedar_rom73_txcal_work_mode();
    /* tone off first, bus back to the memory last */
    CHECK_EQ(fake_at(n)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(n)->a[0], REG_TONE1);
    CHECK_EQ(fake_reg(0x3ff460a0) >> 16 & 3, 0);
    CHECK_EQ(fake_reg(0x3ff46094) & 1, 0);
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 1);     /* detector stays on */
}

/* ---- section 2 ---- */

static void test_atten_search_flat(void)
{
    uint8_t t;
    int8_t out[6];

    /* reads 80 (0.25 dBm) whatever is sent */
    /* on target at once: measured a second time, then accepted */
    flat(320);
    t = 80;
    cedar_rom97_rfcal_pwrctrl(128, &t, 1, 43, out, 320, 60, false);
    CHECK_EQ(out[0], 60 - 43);
    CHECK_EQ(tone_starts(), 2);
    CHECK_EQ(fake_count_op(OP_DELAY), 2 + 4);   /* 2 us, and conversions */
    CHECK_EQ(fake_reg(REG_TONE1) & (1u << 18), 0);

    /* 10 too strong: each pass adds 10 less a quarter, up to the
     * limit of 100 */
    flat(320);
    t = 70;
    cedar_rom97_rfcal_pwrctrl(128, &t, 1, 43, out, 320, 60, false);
    CHECK_EQ(out[0], 100 - 43);
    CHECK_EQ(tone_starts(), 6);                 /* 60 68 76 84 92 100 */

    /* 10 too weak: 7 less per pass, down to 0; not below -24 */
    flat(320);
    t = 90;
    cedar_rom97_rfcal_pwrctrl(128, &t, 1, 43, out, 320, 60, false);
    CHECK_EQ(out[0], -24);
    CHECK_EQ(tone_starts(), 10);

    /* one unit off: full correction; never on target: ten passes */
    flat(320);
    t = 79;
    cedar_rom97_rfcal_pwrctrl(128, &t, 1, 43, out, 320, 60, false);
    CHECK_EQ(tone_starts(), 10);
    CHECK_EQ(out[0], 60 + 9 - 43);

    /* the error is limited to 24, a negative reading to 0 */
    flat(0xff00);
    t = 100;
    cedar_rom97_rfcal_pwrctrl(128, &t, 1, 43, out, 0xff00, 60, false);
    CHECK_EQ(tone_starts(), 5);                 /* 60 42 24 6 0 */
    CHECK_EQ(out[0], -24);

    /* six levels on a flat reading of 80: the lowest converges where
     * it starts, every other one runs away from its own target, and
     * the top one is pulled to within 50 of the lowest */
    flat(320);
    {
        static const uint8_t six[6] = { 86, 84, 82, 80, 80, 80 };

        memset(out, 0x55, sizeof(out));
        cedar_rom97_rfcal_pwrctrl(128, six, 6, 43, out, 320, 60, false);
        CHECK_EQ(out[5], 17);
        CHECK_EQ(out[4], 17);
        CHECK_EQ(out[3], 17);
        CHECK_EQ(out[2] < 17, 1);
        CHECK_EQ(out[1], -24);
        CHECK_EQ(out[0], -24);
    }
    flat(320);
    {
        static const uint8_t two[2] = { 90, 70 };

        cedar_rom97_rfcal_pwrctrl(128, two, 2, 43, out, 320, 60, false);
        CHECK_EQ(out[1], 57);
        CHECK_EQ(out[0], 57 - 50);
    }

    /* the diagnostic print */
    flat(320);
    t = 80;
    cedar_rom97_rfcal_pwrctrl(128, &t, 1, 43, out, 320, 60, true);
    CHECK_EQ(fake_count_op(OP_PRINTF), 2);

    /* nothing to do: the tone is switched off, nothing is measured */
    flat(320);
    out[0] = 0x55;
    cedar_rom97_rfcal_pwrctrl(128, &t, 0, 43, out, 320, 60, false);
    CHECK_EQ(out[0], 0x55);
    CHECK_EQ(tone_starts(), 0);
}

static void test_atten_search_radio(void)
{
    static const uint8_t target[6] = { 78, 76, 72, 66, 60, 52 };
    int8_t out[6];

    radio(16 * 30);
    cedar_rom97_rfcal_pwrctrl(128, target, 6, 43, out, 288, 60, false);
    for (unsigned k = 0; k < 6; k++) {
        int got = radio_quarter_dbm(out[k] + 43);

        CHECK_EQ(got >= target[k] - 1 && got <= target[k] + 1, 1);
    }
    /* 21 dBm at attenuation 43: 19.5 dBm needs 6 more */
    CHECK_EQ(out[0] >= 5 && out[0] <= 7, 1);
    CHECK_EQ(out[5] >= 31 && out[5] <= 33, 1);
    CHECK_EQ(fake_reg(REG_TONE1) & (1u << 18), 0);
}

/* ---- section 3 ---- */

static void test_cap_search(void)
{
    uint8_t out[3];

    /* downward from above the optimum */
    radio(16 * 30);
    fake_set_i2c(0x6b, 1, 0xf0 | 15);
    fake_set_i2c(0x6b, 2, 0x80 | 3 << 4 | 7);
    cedar_rom92_rfcal_txcap(128, 80, false, out);
    CHECK_EQ(out[0], 9);
    CHECK_EQ(out[1], 5);
    CHECK_EQ(out[2], 2);
    CHECK_EQ(fake_i2c(0x6b, 1), 0xf0 | 9);
    CHECK_EQ(fake_i2c(0x6b, 2), 0x80 | 2 << 4 | 5);
    CHECK_EQ(fake_reg(REG_TONE1) & (1u << 18), 0);
    CHECK_EQ(tone_starts(), 1);

    /* upward from below it, and from on it */
    radio(16 * 30);
    fake_set_i2c(0x6b, 1, 6);
    fake_set_i2c(0x6b, 2, 0 << 4 | 5);
    cedar_rom92_rfcal_txcap(128, 80, true, out);
    CHECK_EQ(out[0], 9);
    CHECK_EQ(out[1], 5);
    CHECK_EQ(out[2], 2);
    CHECK_EQ(fake_i2c(0x6b, 1), 9);
    CHECK_EQ(fake_i2c(0x6b, 2), 2 << 4 | 5);
    CHECK_EQ(fake_count_op(OP_PRINTF) > 3, 1);

    /* no power at all: every code stays, written back once after one
     * trial */
    fresh();
    fake_set_i2c(0x6b, 1, 4);
    fake_set_i2c(0x6b, 2, 6 << 4 | 15);
    cedar_rom92_rfcal_txcap(128, 80, false, out);
    CHECK_EQ(out[0], 4);
    CHECK_EQ(out[1], 15);
    CHECK_EQ(out[2], 6);
    CHECK_EQ(fake_i2c(0x6b, 1), 4);
    CHECK_EQ(fake_i2c(0x6b, 2), 6 << 4 | 15);
    /* field 0: down sweep one trial, up sweep one trial; field 1 at
     * its top: the up sweep has nowhere to go */
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 3 + 2 + 3);
    CHECK_EQ(fake_count_op(OP_I2C_READ_MASK), 3);
}

static void test_cap_tune(void)
{
    int at_window;

    radio(16 * 30);
    fake_set_i2c(0x6b, 1, 0);
    fake_set_i2c(0x6b, 2, 0);
    memset(phy.cal.tx_cap, 0, sizeof(phy.cal.tx_cap));
    phy.cal.done_flags = 0x10;
    cedar_tx_cap_tune(&phy);
    CHECK_EQ(phy.cal.done_flags, 0x10 | 1u << 18);
    for (unsigned g = 0; g < 4; g++) {
        CHECK_EQ(phy.cal.tx_cap[3 * g], 9);
        CHECK_EQ(phy.cal.tx_cap[3 * g + 1], 5);
        CHECK_EQ(phy.cal.tx_cap[3 * g + 2], 2);
    }
    CHECK_EQ(fake_i2c(0x6b, 1), 9);
    CHECK_EQ(fake_i2c(0x6b, 2), 2 << 4 | 5);
    /* the level window: with the starting codes 15, 7, 3 the output
     * was brought to 10 dBm within 0.75 dB; 2 dB less attenuation is
     * left for the power calibration */
    at_window = phy.tone_atten_start + 8;
    {
        int p = det.top16 - 4 * at_window - 8 * (6 + 2 + 1);

        CHECK_EQ(p >= 4 * 37 && p < 4 * 44, 1);
    }
    /* three retunes, calibration mode off at the end */
    CHECK_EQ(fake_count_op(OP_ROM61) + count_writes(0x3ff4e0c4u) > 0, 1);
    CHECK_EQ(fake_reg(REG_TONE1) & (1u << 18), 0);
    CHECK_EQ(fake_reg(0x3ff46094) & 1, 0);
    CHECK_EQ(fake_reg(0x3ff460a0) >> 16 & 3, 0);

    /* already done: nothing at all */
    fake_reset();
    fake_set_read_hook(detector);
    cedar_tx_cap_tune(&phy);
    CHECK_EQ(fake_count(), 0);

    /* a detector that never reaches the window: four corrections,
     * each a full 6 units up from 80 (reading 46 against 40), then on */
    flat(4 * 46);
    cedar_tx_cap_tune(&phy);
    CHECK_EQ(phy.tone_atten_start, 80 + 4 * 6 - 8);
    /* too little power is corrected at three quarters: 80 - 4 * 15,
     * the reading being 20 */
    flat(4 * 20);
    cedar_tx_cap_tune(&phy);
    CHECK_EQ(phy.tone_atten_start, 80 - 4 * 15 - 8);
    /* in the window at once: 80 stays */
    flat(4 * 43 + 3);
    cedar_tx_cap_tune(&phy);
    CHECK_EQ(phy.tone_atten_start, 72);
    /* the first three I2C accesses set the starting codes */
    {
        size_t k = 0;
        static const uint8_t want[3][4] = {
            { 1, 3, 0, 15 }, { 2, 3, 0, 7 }, { 2, 6, 4, 3 },
        };

        for (size_t i = 0; i < fake_count() && k < 3; i++) {
            const struct fake_call *c = fake_at(i);

            if (c->op != OP_I2C_WRITE_MASK || c->a[0] != 0x6b)
                continue;
            CHECK_EQ(c->a[2], want[k][0]);
            CHECK_EQ(c->a[3], want[k][1]);
            CHECK_EQ(c->a[4], want[k][2]);
            CHECK_EQ(c->a[5], want[k][3]);
            k++;
        }
        CHECK_EQ(k, 3);
    }
}

/* ---- section 4 ---- */

static void test_supply(void)
{
    static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };

    CHECK_EQ(cedar_rom93_linear_to_db(3379, 3), 418);

    fresh();
    det.supply = 2900;
    det.busy = 2;
    fake_set_reg(REG_PD2, 1u << 21 | 1u);
    fake_set_reg(0x3ff48838u, 0xffffffffu);
    CHECK_EQ(cedar_rom102_phy_get_vdd33(), 2900);
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 1);
    CHECK_EQ(fake_at(0)->op, OP_READ);
    CHECK_EQ(fake_at(0)->a[0], REG_SARFRC);
    CHECK_EQ(fake_at(4)->op, OP_XPD_SAR);
    CHECK_EQ(fake_at(4)->a[0], 1);
    /* what stays: sample time, detector path, ADC ownership, the
     * attenuation, bit 21; what goes back: the three supply switches */
    CHECK_EQ(fake_reg(REG_SARFRC), 4u << 5);
    CHECK_EQ(fake_reg(0x3ff460c0u), 1u << 7);
    CHECK_EQ(fake_reg(0x3ff48890u), 1u << 27);
    CHECK_EQ(fake_reg(0x3ff48838u), 0x3fffffffu);
    CHECK_EQ(fake_reg(REG_PD2), 1u);
    CHECK_EQ(fake_i2c(0x6b, 9), 0);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 2);
    CHECK_EQ(fake_count_op(OP_DELAY), 1);
    /* 9 register updates before the conversion, 2 for the start, 3
     * after; the waits; eight samples */
    CHECK_EQ(fake_count_op(OP_WRITE), 7 + 2 + 2);
    CHECK_EQ(fake_count_op(OP_READ), 7 + 2 + 2 + (2 + 1 + 1) + 8);

    /* the mean of all eight, rounded */
    fresh();
    fake_set_read_hook(NULL);
    for (unsigned i = 0; i < 8; i++)
        fake_set_reg(REG_SD0 + 4 * i, ~(3000u + i));
    CHECK_EQ(cedar_rom102_phy_get_vdd33(), (8 * 3000 + 28 + 4) >> 3);

    /* the routine: 2900 against 3379 is -1.5 dB */
    fresh();
    det.supply = 2900;
    fake_set_temp_sens(77);
    memcpy(phy.board.target_power, targets, 6);
    phy.cal.done_flags = 0x10;
    cedar_supply_temp_ref(&phy);
    CHECK_EQ(phy.cal.supply_reading, 2900);
    CHECK_EQ(phy.cal.supply_corr, -6);
    CHECK_EQ(phy.cal.cal_temp_code, 77);
    CHECK_EQ(memcmp(phy.cal.level_target, targets, 6), 0);
    CHECK_EQ(phy.cal.done_flags, 0x10 | 1u << 22);
    CHECK_EQ(phy.vdd_offset, 0);                /* recorded, not applied */
    {
        uint8_t blk[CEDAR_SAVED_BLOCK_LEN] = { 0 };
        struct cedar_cal back;

        cedar_cal_block_store(&phy.cal, blk);
        CHECK_EQ(blk[192], 77);
        CHECK_EQ(blk[193], 0xfa);
        CHECK_EQ(blk[194], 2900 & 0xff);
        CHECK_EQ(blk[195], 2900 >> 8);
        CHECK_EQ(blk[90], 78);
        memset(&back, 0, sizeof(back));
        cedar_cal_block_load(&back, blk);
        CHECK_EQ(back.supply_reading, 2900);
        CHECK_EQ(back.supply_corr, -6);
        CHECK_EQ(back.cal_temp_code, 77);
    }
    /* the temperature is read after the supply */
    {
        size_t temp = 0, last_sample = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            if (fake_at(i)->op == OP_ROM
                && fake_at(i)->a[0] == FAKE_TEMP_SENS_READ)
                temp = i;
            if (fake_at(i)->op == OP_READ
                && fake_at(i)->a[0] == REG_SD0 + 28)
                last_sample = i;
        }
        CHECK_EQ(temp > last_sample, 1);
    }

    /* done already: nothing */
    fake_reset();
    cedar_supply_temp_ref(&phy);
    CHECK_EQ(fake_count(), 0);

    /* at or above nominal: no deficit */
    fresh();
    det.supply = 3379;
    cedar_supply_temp_ref(&phy);
    CHECK_EQ(phy.cal.supply_corr, 0);
    CHECK_EQ(phy.cal.supply_reading, 3379);
    fresh();
    det.supply = 4000;
    cedar_supply_temp_ref(&phy);
    CHECK_EQ(phy.cal.supply_corr, 0);
    /* half the nominal: 48 log units, a quarter of twice that, less
     * what the 8-bit intermediate keeps: 2 * -48 = -96, -94 / 4 */
    fresh();
    det.supply = 3379 / 2;
    cedar_supply_temp_ref(&phy);
    CHECK_EQ(phy.cal.supply_corr, -24);
    /* a temperature result wider than a byte spills over, as stored */
    fresh();
    det.supply = 3379;
    fake_set_temp_sens(0x0101);
    cedar_supply_temp_ref(&phy);
    CHECK_EQ(phy.cal.cal_temp_code, 1);
    CHECK_EQ(phy.cal.supply_corr, 1);
}

/* ---- section 5 ---- */

static void test_gain_choice(void)
{
    /* the lowest level's target met at the start: attenuation 60 is
     * 17 above the base, inside 12..28: the pair stays */
    flat(4 * 52);
    phy.cal.level_target[5] = 52;
    phy.cur_pa_code = 0x5f;
    phy.cur_bb_gain = 0xa0;
    cedar_tx_power_gain_choice(&phy);
    CHECK_EQ(phy.cur_pa_code, 0x5f);
    CHECK_EQ(phy.cur_bb_gain, 0xa0);
    CHECK_EQ(phy.tone_atten_start, 17 + 49);
    CHECK_EQ(tone_starts(), 2);

    /* found at 100: 57 above the base; a gain 37 lower is asked for
     * and code 0x75 (-34) chosen, with the Wi-Fi baseband gain */
    flat(4 * 52);
    phy.cal.level_target[5] = 52;
    phy.tone_atten_start = 100;
    phy.cur_pa_code = 0x5f;
    phy.cur_bb_gain = 0xa0;
    cedar_tx_power_gain_choice(&phy);
    CHECK_EQ(phy.cur_pa_code, 0x75);
    CHECK_EQ(phy.cur_bb_gain, 0x120);
    CHECK_EQ(phy.tone_atten_start, 69 + 34);

    /* found at 43: more gain is wanted than the table has */
    flat(4 * 52);
    phy.cal.level_target[5] = 52;
    phy.tone_atten_start = 43;
    cedar_tx_power_gain_choice(&phy);
    CHECK_EQ(phy.cur_pa_code, 0x7f);
    CHECK_EQ(phy.tone_atten_start, 69 - 10);

    /* a PA code outside the table counts as gain 0 on this path: the
     * same choice as from 0x5f */
    flat(4 * 52);
    phy.cal.level_target[5] = 52;
    phy.tone_atten_start = 100;
    phy.cur_pa_code = 0x5e;
    phy.floor_level = 5;
    cedar_tx_power_gain_choice(&phy);
    CHECK_EQ(phy.cur_pa_code, 0x75);
    CHECK_EQ(phy.tone_atten_start, 69 + 34);
    /* from 0x6f (gain 5) the same request lands one code earlier */
    flat(4 * 52);
    phy.cal.level_target[5] = 52;
    phy.tone_atten_start = 100;
    phy.cur_pa_code = 0x6f;
    cedar_tx_power_gain_choice(&phy);
    CHECK_EQ(phy.cur_pa_code, 0x69);
    CHECK_EQ(phy.tone_atten_start, 69 + 30);
}

static void test_backoff_flat(void)
{
    bool linear = true;

    /* top target above 19 dBm: the lower level is looked for at
     * 12.5 dBm.  Both levels read the same, so the PA looks fully
     * compressed: ten rounds of backing off, and the backoff is the
     * distance to the target, 1/8 dB halved and rounded up */
    flat(200);
    phy.cal.level_target[0] = 78;
    CHECK_EQ(cedar_tx_power_backoff_search(&phy, &linear),
             (156 - 100 + 1) >> 1);
    CHECK_EQ(linear, false);
    CHECK_EQ(tone_starts(), 2 + 2 * 10);
    CHECK_EQ(phy.tone_atten_start, 60);

    /* top target 15 dBm: 6.5 dB below it; the lower level reads
     * under 10 dBm, the search gives up after one round */
    flat(136);
    phy.cal.level_target[0] = 60;
    linear = true;
    CHECK_EQ(cedar_tx_power_backoff_search(&phy, &linear),
             (120 - 68 + 1) >> 1);
    CHECK_EQ(linear, false);
    CHECK_EQ(tone_starts(), 2 + 2);

    /* power at or above the target: no backoff */
    flat(4 * 46);
    phy.cal.level_target[0] = 40;
    CHECK_EQ(cedar_tx_power_backoff_search(&phy, &linear), 0);
}

static void test_backoff_radio(void)
{
    bool linear = false;
    int b;

    /* a PA that is linear beyond the top target */
    radio(16 * 30);
    phy.cal.level_target[0] = 78;
    b = cedar_tx_power_backoff_search(&phy, &linear);
    CHECK_EQ(b >= 0 && b <= 1, 1);
    CHECK_EQ(linear, true);

    /* one that compresses from 17 dBm on: the top target of 19.5 dBm
     * is out of reach by a couple of dB */
    radio(16 * 17);
    phy.cal.level_target[0] = 78;
    b = cedar_tx_power_backoff_search(&phy, &linear);
    CHECK_EQ(b >= 6 && b <= 14, 1);

    /* a lower top target that the same PA reaches */
    radio(16 * 17);
    phy.cal.level_target[0] = 64;
    b = cedar_tx_power_backoff_search(&phy, &linear);
    CHECK_EQ(b >= 0 && b <= 1, 1);
}

static void test_power_cal_channel(void)
{
    static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };

    /* without the backoff search, on a channel that is no anchor */
    radio(16 * 30);
    memcpy(phy.cal.level_target, targets, 6);
    phy.cal.backoff_anchor[3] = 99;
    cedar_tx_power_cal_channel(&phy, 3, 0);
    CHECK_EQ(phy.cal.backoff_anchor[3], 0);
    CHECK_EQ(count_writes(REG_BKO), 1);
    for (unsigned k = 0; k < 6; k++) {
        int got = radio_quarter_dbm(phy.cal.tx_atten[3][k] + 43);

        CHECK_EQ(got >= targets[k] - 1 && got <= targets[k] + 1, 1);
    }
    CHECK_EQ(phy.tone_atten_start, (uint8_t)(phy.cal.tx_atten[3][5] + 43));
    CHECK_EQ(phy.cal.tx_atten[0][0], 0);
    CHECK_EQ(phy.cur_pa_code, 0x5f);            /* no choice off channel 6 */

    /* a compressing PA on channel 1: the targets come down by the
     * backoff and the attenuations are for the lowered targets */
    radio(16 * 17);
    memcpy(phy.cal.level_target, targets, 6);
    fake_set_reg(REG_BKO, 0x11223344);
    cedar_tx_power_cal_channel(&phy, 1, 1);
    {
        int b = phy.cal.backoff_anchor[0];

        CHECK_EQ(b >= 6 && b <= 14, 1);
        CHECK_EQ(fake_reg(REG_BKO), 0x11223300u | (uint32_t)b);
        for (unsigned k = 0; k < 6; k++) {
            int got = radio_quarter_dbm(phy.cal.tx_atten[0][k] + 43);
            int want = targets[k] - b;

            CHECK_EQ(got >= want - 1 && got <= want + 1, 1);
        }
    }
    CHECK_EQ(memcmp(phy.cal.level_target, targets, 6), 0);
}

static void test_power_cal(void)
{
    static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };

    radio(16 * 30);
    memcpy(phy.cal.level_target, targets, 6);
    phy.cal.done_flags = 0x10;
    phy.cal.channel = 3;
    cedar_tx_power_calibrate(&phy, 1);
    CHECK_EQ(phy.cal.done_flags, 0x10 | 1u << 20);
    CHECK_EQ(phy.cal.channel, 14);
    CHECK_EQ(phy.cal.cal_pa_code, phy.cur_pa_code);
    CHECK_EQ(phy.cal.cal_bb_gain, phy.cur_bb_gain);
    /* 13 dBm at the lowest level needs 32 units of attenuation with
     * the default code: outside 12..28, so the gain is lowered to
     * bring it to about 20, with code 0x7a (-8) */
    CHECK_EQ(phy.cur_pa_code, 0x7a);
    CHECK_EQ(phy.cur_bb_gain, 0x120);
    for (unsigned j = 0; j < 3; j++) {
        CHECK_EQ(phy.cal.backoff_anchor[j] >= 0
                 && phy.cal.backoff_anchor[j] <= 1, 1);
        for (unsigned k = 0; k < 6; k++) {
            int got = radio_quarter_dbm(phy.cal.tx_atten[j][k] + 43);
            int want = targets[k] - phy.cal.backoff_anchor[j];

            CHECK_EQ(got >= want - 1 && got <= want + 1, 1);
        }
    }
    CHECK_EQ(phy.cal.backoff_anchor[3], phy.cal.backoff_anchor[2]);
    CHECK_EQ(memcmp(phy.cal.tx_atten[3], phy.cal.tx_atten[2], 6), 0);
    /* three of the four result bytes are shown */
    CHECK_EQ(count_writes(REG_BKO), 3);
    CHECK_EQ(fake_reg(REG_BKO),
             (uint32_t)(uint8_t)phy.cal.backoff_anchor[0]
             | (uint32_t)(uint8_t)phy.cal.backoff_anchor[1] << 8
             | (uint32_t)(uint8_t)phy.cal.backoff_anchor[2] << 16);
    CHECK_EQ(fake_reg(REG_TONE1) & (1u << 18), 0);
    CHECK_EQ(fake_reg(0x3ff46094) & 1, 0);
}

/* ---- the three in the init sequence ---- */

static void test_in_sequence(void)
{
    static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };

    radio(16 * 30);
    fake_set_i2c(0x6b, 1, 0);
    fake_set_i2c(0x6b, 2, 0);
    memset(phy.cal.tx_cap, 0, sizeof(phy.cal.tx_cap));
    memcpy(phy.board.target_power, targets, 6);
    phy.board.xtal_sel = 0;
    phy.cal.done_flags = 0x2008;
    fake_set_temp_sens(120);
    cedar_init_bb_half(&phy);
    /* our three ran instead of their hooks, each setting its flag */
    CHECK_EQ(count_hook(18), 0);
    CHECK_EQ(count_hook(22), 0);
    CHECK_EQ(count_hook(20), 0);
    CHECK_EQ(count_hook(19), 1);
    CHECK_EQ(count_hook(14), 1);
    CHECK_EQ(phy.cal.done_flags & (1u << 18 | 1u << 20 | 1u << 22),
             1u << 18 | 1u << 20 | 1u << 22);
    CHECK_EQ(phy.cal.tx_cap[0], 9);
    CHECK_EQ(phy.cal.tx_cap[4], 5);
    CHECK_EQ(phy.cal.tx_cap[11], 2);
    CHECK_EQ(phy.cal.cal_temp_code, 120);
    CHECK_EQ(memcmp(phy.cal.level_target, targets, 6), 0);
    CHECK_EQ(phy.cal.cal_pa_code, phy.cur_pa_code);
    CHECK_EQ(phy.cal.tx_atten[1][5] - phy.cal.tx_atten[1][0] >= 24, 1);
    CHECK_EQ(phy.cal.tx_atten[1][5] - phy.cal.tx_atten[1][0] <= 28, 1);
    /* the order: capacitors (I2C block 0x6b), then the temperature,
     * then the backoff shown for channel 6 */
    {
        size_t cap = 0, temp = 0, bko = 0, tx_dc = 0, tx_iq = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            if (!cap && c->op == OP_I2C_WRITE_MASK && c->a[0] == 0x6b
                && c->a[2] == 1)
                cap = i;
            if (c->op == OP_ROM && c->a[0] == FAKE_TEMP_SENS_READ)
                temp = i;
            if (!bko && c->op == OP_WRITE && c->a[0] == REG_BKO)
                bko = i;
            if (c->op == OP_HOOK && c->a[0] == 19)
                tx_dc = i;
            if (c->op == OP_HOOK && c->a[0] == 14)
                tx_iq = i;
        }
        CHECK_EQ(tx_dc < cap, 1);
        CHECK_EQ(cap < temp, 1);
        CHECK_EQ(temp < bko, 1);
        CHECK_EQ(bko < tx_iq, 1);
    }

    /* with stored results none of the three touches anything: the
     * analogue gain pair is taken over */
    fake_reset();
    fake_set_read_hook(detector);
    phy.cur_pa_code = 0x5f;
    phy.cal.cal_pa_code = 0x69;
    cedar_init_bb_half(&phy);
    CHECK_EQ(phy.cur_pa_code, 0x69);
    {
        size_t temp = 0;

        for (size_t i = 0; i < fake_count(); i++)
            temp += fake_at(i)->op == OP_ROM
                    && fake_at(i)->a[0] == FAKE_TEMP_SENS_READ;
        CHECK_EQ(temp, 0);
    }
    CHECK_EQ(count_writes(REG_BKO), 0);
}

/* ---- the reference gain of a PA code outside the table ---- */

static void test_off_table_reference(void)
{
    uint16_t pa, bb = 0;
    uint32_t dg03, dg47;
    size_t n;

    /* a table code: the argument plays no part */
    pa = 0x5f;
    CHECK_EQ(cedar_tx_analog_gain_select(0, &pa, &bb, true, 5), 0);
    CHECK_EQ(pa, 0x5f);
    /* 0x5e is not in the table.  With 0, as on the calibration path,
     * it counts as 0x5f; with the floor level 5, as on the
     * per-channel path, as 0x6f */
    pa = 0x5e;
    CHECK_EQ(cedar_tx_analog_gain_select(0, &pa, &bb, true, 0), 0);
    CHECK_EQ(pa, 0x5f);
    pa = 0x5e;
    CHECK_EQ(cedar_tx_analog_gain_select(0, &pa, &bb, true, 5), 0);
    CHECK_EQ(pa, 0x6f);
    pa = 0x5e;
    CHECK_EQ(cedar_tx_analog_gain_select(-20, &pa, &bb, true, 5), -13);
    CHECK_EQ(pa, 0x7a);
    pa = 0x5e;
    CHECK_EQ(cedar_tx_analog_gain_select(-20, &pa, &bb, true, 0), -18);
    CHECK_EQ(pa, 0x5a);

    /* the per-channel gain computation with 0x5e and floor level 5
     * writes exactly what it writes with 0x6f */
    fresh();
    phy.cur_pa_code = 0x6f;
    phy.floor_level = 5;
    (void)cedar_tx_digital_gain(&phy, 6);
    dg03 = fake_reg(REG_DG03);
    dg47 = fake_reg(REG_DG47);
    n = fake_count();
    fresh();
    phy.cur_pa_code = 0x5e;
    phy.floor_level = 5;
    (void)cedar_tx_digital_gain(&phy, 6);
    CHECK_EQ(fake_reg(REG_DG03), dg03);
    CHECK_EQ(fake_reg(REG_DG47), dg47);
    CHECK_EQ(fake_count(), n);
    CHECK_EQ(phy.cur_pa_code, 0x5e);            /* a copy was selected on */

    /* five units, a byte each, separate the two readings of 0x5e */
    fresh();
    phy.cur_pa_code = 0x5e;
    cedar_tx_apply_gain_table(&phy, 5);
    dg03 = fake_reg(REG_DG03);
    fresh();
    phy.cur_pa_code = 0x5e;
    cedar_tx_apply_gain_table(&phy, 0);
    CHECK_EQ((int8_t)(uint8_t)dg03 - (int8_t)(uint8_t)fake_reg(REG_DG03), 5);
    CHECK_EQ((int8_t)(uint8_t)(dg03 >> 24)
             - (int8_t)(uint8_t)(fake_reg(REG_DG03) >> 24), 5);
}

/* The search start crosses to the original and back whenever the map
 * has it. */
static void test_hybrid_search_start(void)
{
    struct cedar_orig_map map;
    uint8_t att0 = 71;

    fresh();
    CHECK_EQ(phy.tone_atten_start, 60);
    memset(&map, 0, sizeof(map));
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.tone_atten_start, 60);
    map.tone_atten_start = &att0;
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.tone_atten_start, 71);
    phy.tone_atten_start = 88;
    cedar_hybrid_export_init(&phy, &map);
    CHECK_EQ(att0, 88);
}

int main(void)
{
    test_conversion();
    test_tone_power();
    test_cal_mode();
    test_atten_search_flat();
    test_atten_search_radio();
    test_cap_search();
    test_cap_tune();
    test_supply();
    test_gain_choice();
    test_backoff_flat();
    test_backoff_radio();
    test_power_cal_channel();
    test_power_cal();
    test_in_sequence();
    test_off_table_reference();
    test_hybrid_search_start();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
