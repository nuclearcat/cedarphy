/*
 * Host tests of the TX DC and TX I/Q calibrations, Wi-Fi and
 * Bluetooth (spec/cal_tx_dc_iq.md), against the radio model: DC
 * comparators with hidden flip points and a detector that follows the
 * I/Q test signals and the correction register.
 */
#include <stdio.h>
#include <string.h>

#include "cedar_phy.h"
#include "cedar_hal.h"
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

#define REG_TONE1   0x3ff460b8u
#define REG_TSTEP   0x3ff450a8u
#define REG_IQC     0x3ff450dcu
#define REG_DCC     0x3ff4e04cu
#define REG_PF      0x3ff46094u
#define REG_TRX     0x3ff460a0u

static struct cedar_phy phy;

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
    radio_model_install();
    radio_model_typical(16 * 30);
    phy.pwdet_offset = 288;
    phy.initialised = true;
    fake_set_i2c(0x6b, 1, 9);
    fake_set_i2c(0x6b, 2, 2 << 4 | 5);
}

/* Accesses as the specs count them: a masked I2C write is two. */
static size_t accesses(void)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++) {
        enum fake_op op = fake_at(i)->op;

        n += op == OP_READ || op == OP_READ_RAW || op == OP_WRITE
             || op == OP_DELAY || op == OP_I2C_READ || op == OP_I2C_WRITE
             || op == OP_I2C_READ_MASK;
        n += op == OP_I2C_WRITE_MASK ? 2 : 0;
    }
    return n;
}

static int near(int got, int want)
{
    return got >= want && got <= want + 1;
}

static int field(uint16_t word, int gain)
{
    return gain ? rm_sext(word >> 6, 5) : rm_sext(word, 6);
}

/* ---- section 1 ---- */

static void test_small_entries(void)
{
    static const uint16_t gains[6] = { 0x100, 0x20, 0xa0, 0x120, 0x30, 0x100 };

    for (unsigned i = 0; i < 6; i++)
        CHECK_EQ(cedar_rom68_index_to_txbbgain((uint8_t)i), gains[i]);
    CHECK_EQ(cedar_rom68_index_to_txbbgain(200), 0x100);
    /* the inverse of entry 67 */
    for (unsigned i = 0; i < 5; i++)
        CHECK_EQ(cedar_rom67_txbbgain_to_index(
                     cedar_rom68_index_to_txbbgain((uint8_t)i)), i);

    /* entry 74 as the calibration relies on it: clamp, write a field */
    fresh();
    fake_set_reg(REG_IQC, 0xffffffff);
    CHECK_EQ(cedar_hal_rom74_txiq_set_reg(-20, true), -15);
    CHECK_EQ(fake_reg(REG_IQC), 0xffffffe0u | (0x11u));
    CHECK_EQ(cedar_hal_rom74_txiq_set_reg(40, false), 31);
    CHECK_EQ(fake_reg(REG_IQC), 0xfffff800u | 31u << 5 | 0x11u);
    CHECK_EQ(cedar_hal_rom74_txiq_set_reg(-7, false), -7);
    CHECK_EQ((fake_reg(REG_IQC) >> 5) & 0x3f, 0x39);
    CHECK_EQ(fake_count(), 6);
}

/* ---- section 2 ---- */

static void test_dc_search(void)
{
    uint16_t out[4] = { 9, 9, 9, 9 };
    static const int steps[12] = { 124, 63, 32, 17, 9, 5, 3, 2, 1, 1, 1, 1 };
    size_t n_force = 0;
    int a = 0x100;

    fresh();
    fake_set_reg(REG_DCC, 0x5a000000);
    cedar_rom70_txdc_cal_v70(out);
    /* each word at its flip point or one above */
    CHECK_EQ(near(out[0], radio_dc_hidden(2, 1)), 1);
    CHECK_EQ(near(out[1], radio_dc_hidden(3, 1)), 1);
    CHECK_EQ(near(out[2], radio_dc_hidden(2, 2)), 1);
    CHECK_EQ(near(out[3], radio_dc_hidden(3, 2)), 1);
    /* 10, twice 12 x 18 + 10, 2 */
    CHECK_EQ(accesses(), 464);
    CHECK_EQ(fake_count_op(OP_DELAY), 24);
    /* the results are left forced, the comparators idle, the top
     * byte of their register kept */
    CHECK_EQ(det.pbus[2][1], out[0]);
    CHECK_EQ(det.pbus[3][1], out[1]);
    CHECK_EQ(det.pbus[2][2], out[2]);
    CHECK_EQ(det.pbus[3][2], out[3]);
    CHECK_EQ(fake_reg(REG_DCC) & 0x00ffffffu, 0x113cf0);
    /* the two neutral words first, bus 2 then bus 3 */
    CHECK_EQ(fake_at(1)->op, OP_WRITE);
    CHECK_EQ(fake_at(1)->a[0], REG_PF);
    CHECK_EQ((fake_at(1)->a[1] >> 2) & 15, 2);
    CHECK_EQ((fake_at(1)->a[1] >> 15) & 3, 2);
    CHECK_EQ((fake_at(1)->a[1] >> 6) & 0x1ff, 0x100);
    /* the first search's walk on bus 2, word 1: the shrinking steps,
     * each in the direction of the flip point; bus 3 is forced before
     * bus 2 in every pass */
    {
        int hidden = radio_dc_hidden(2, 1);
        unsigned pass = 0;
        unsigned last_bus = 0;

        for (size_t i = 0; i < fake_count() && pass < 12; i++) {
            const struct fake_call *c = fake_at(i);
            unsigned bus, word, val;

            if (c->op != OP_WRITE || c->a[0] != REG_PF || !(c->a[1] & 2u))
                continue;
            n_force++;
            bus = (c->a[1] >> 2) & 15;
            word = (c->a[1] >> 15) & 3;
            val = (c->a[1] >> 6) & 0x1ff;
            if (word == 1 && bus == 2) {
                CHECK_EQ(last_bus, 3);
                CHECK_EQ(val, (unsigned)a);
                a += a > hidden ? -steps[pass] : steps[pass];
                if (a < 0)
                    a = 0;
                if (a > 511)
                    a = 511;
                pass++;
            }
            last_bus = bus;
        }
        CHECK_EQ(pass, 12);
    }
    /* the comparator control words of one pass */
    {
        size_t k = 0;
        static const uint32_t want[2] = { 0x5a113cf1, 0x5a113cf3 };

        for (size_t i = 0; i < fake_count() && k < 2; i++)
            if (fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_DCC)
                CHECK_EQ(fake_at(i)->a[1] & 0x3effffffu,
                         want[k++] & 0x3effffffu);
        CHECK_EQ(k, 2);
    }

    /* flip points outside the range: the ends */
    fresh();
    det.dc_hidden[0][0] = -40;
    det.dc_hidden[1][0] = 700;
    cedar_rom70_txdc_cal_v70(out);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 511);
    /* comparators stuck either way */
    fresh();
    det.dc_stuck = 1;
    cedar_rom70_txdc_cal_v70(out);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[3], 0);
    fresh();
    det.dc_stuck = 2;
    cedar_rom70_txdc_cal_v70(out);
    CHECK_EQ(out[0], 511);
    CHECK_EQ(out[3], 511);

    /* a comparison that takes a while: more reads, the same result */
    fresh();
    det.dc_busy = 5;
    cedar_rom70_txdc_cal_v70(out);
    CHECK_EQ(accesses(), 464 + 5);
    CHECK_EQ(near(out[0], radio_dc_hidden(2, 1)), 1);
}

/* ---- sections 3 and 4 ---- */

static void test_dc_tables(void)
{
    static const uint16_t wifi_gain[5] = { 0x100, 0x20, 0xa0, 0x120, 0x30 };
    static const uint16_t bt_gain[3] = { 0, 0x20, 0x30 };

    fresh();
    phy.cur_pa_code = 0x6f;
    phy.cur_bb_gain = 0x120;
    phy.cal.done_flags = 0x10;
    cedar_tx_dc_calibrate(&phy);
    /* 5, 45, 5 x 469, 25, 5 */
    CHECK_EQ(accesses(), 2425);
    CHECK_EQ(phy.cal.done_flags, 0x10);         /* the caller's bit */
    for (unsigned i = 0; i < 5; i++) {
        det.pbus[1][2] = wifi_gain[i];
        CHECK_EQ(near(phy.cal.tx_dc[i][0], radio_dc_hidden(2, 1)), 1);
        CHECK_EQ(near(phy.cal.tx_dc[i][1], radio_dc_hidden(3, 1)), 1);
        CHECK_EQ(near(phy.cal.tx_dc[i][2], radio_dc_hidden(2, 2)), 1);
        CHECK_EQ(near(phy.cal.tx_dc[i][3], radio_dc_hidden(3, 2)), 1);
    }
    CHECK_EQ(phy.cal.tx_dc[0][0] != phy.cal.tx_dc[1][0], 1);
    /* bus back to the gain memory; the Bluetooth path bit not set;
     * no sample clock, tone or detector touched */
    CHECK_EQ(fake_reg(REG_PF) & 1, 0);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 0);
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 0);
    CHECK_EQ(fake_reg(REG_TRX), 0);
    CHECK_EQ(fake_reg(REG_TONE1), 0);

    fresh();
    phy.cur_pa_code = 0x6f;
    phy.cur_bb_gain = 0x120;
    phy.cal.done_flags = 0x10;
    cedar_bt_tx_dc_calibrate(&phy);
    CHECK_EQ(accesses(), 1493);
    CHECK_EQ(phy.cal.done_flags, 0x10 | 1u << 12);
    for (unsigned i = 0; i < 3; i++) {
        det.pbus[1][2] = bt_gain[i];
        CHECK_EQ(near(phy.cal.bt_tx_dc[i][0], radio_dc_hidden(2, 1)), 1);
        CHECK_EQ(near(phy.cal.bt_tx_dc[i][1], radio_dc_hidden(3, 1)), 1);
        CHECK_EQ(near(phy.cal.bt_tx_dc[i][2], radio_dc_hidden(2, 2)), 1);
        CHECK_EQ(near(phy.cal.bt_tx_dc[i][3], radio_dc_hidden(3, 2)), 1);
    }
    /* the Bluetooth path bit: one read-back of the second enable
     * word, forced again with bit 1 */
    CHECK_EQ(fake_count_op(OP_READ_RAW), 1);
    CHECK_EQ(phy.cal.tx_dc[0][0], 0);           /* the Wi-Fi table untouched */
}

/* ---- section 5 ---- */

static void test_pair_measurement(void)
{
    int16_t p1 = 0, p2 = 0;

    fresh();
    fake_set_reg(REG_TONE1, 0xa0000000u | 0x0fffffffu);
    fake_set_reg(REG_TSTEP, 0xff);
    cedar_rom78_txiq_get_mis_pwr(1, 30, 130, &p1, &p2, false);
    /* the step divided by four, enable with bits 19 and 21, the
     * signal selection 4 then 8, the attenuation negated; the top
     * nibble kept; the two low bits of the step elsewhere */
    CHECK_EQ(fake_at(1)->op, OP_WRITE);
    CHECK_EQ(fake_at(1)->a[0], REG_TONE1);
    CHECK_EQ(fake_at(1)->a[1], 0xa0000000u | 32u | 0x002c0000u | 4u << 24
                               | (uint32_t)(256 - 30) << 10);
    CHECK_EQ(fake_reg(REG_TSTEP), 0xfe);
    CHECK_EQ(fake_reg(REG_TONE1) >> 24, 0xa8);
    CHECK_EQ(fake_reg(REG_TONE1) & (1u << 18), 1u << 18);   /* left on */
    /* reads of the two registers go through the protected read */
    CHECK_EQ(fake_at(0)->op, OP_READ);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 0);
    /* two delays of 10 us around the first measurement, besides the
     * eight conversions */
    CHECK_EQ(fake_count_op(OP_DELAY), 2 + 8);
    CHECK_EQ(p1 > 0 && p2 > 0, 1);

    fresh();
    cedar_rom78_txiq_get_mis_pwr(0, 0, -6, &p1, &p2, false);
    /* a negative step fills the word; nothing is masked per field */
    CHECK_EQ(fake_at(1)->a[1], 0x0ffffffeu);
    CHECK_EQ(fake_reg(REG_TSTEP), 2);
    CHECK_EQ((fake_reg(REG_TONE1) >> 24) & 15, 1);
}

/* ---- sections 6 and 7 ---- */

static void test_search(void)
{
    int8_t out[2];

    /* the corrections land on the model's best values */
    fresh();
    cedar_txiq_cover(55, 128, out, false);
    CHECK_EQ(out[0] >= -5 && out[0] <= -3, 1);
    CHECK_EQ(out[1] >= 5 && out[1] <= 7, 1);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC), 5), out[0]);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC) >> 5, 6), out[1]);

    /* nothing to correct: the search ends at the fourth pass, with
     * 4 x 2 writes of the fields and two more at the end */
    fresh();
    det.iq_gain = 0;
    det.iq_phase = 0;
    cedar_txiq_cover(55, 128, out, false);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 2 * 4 + 2);

    /* an error beyond the fields: the registers hold the clamped
     * values */
    fresh();
    det.iq_gain = 24;
    det.iq_phase = -50;
    cedar_txiq_cover(55, 128, out, false);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC), 5), 15);
    CHECK_EQ(rm_sext(fake_reg(REG_IQC) >> 5, 6), -31);

    /* the single-arm pair is measured 12 units stronger, not below 0 */
    fresh();
    cedar_txiq_cover(5, 128, out, false);
    {
        unsigned seen0 = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            if (c->op == OP_WRITE && c->a[0] == REG_TONE1
                && ((c->a[1] >> 24) & 15) == 4)
                seen0 += ((c->a[1] >> 10) & 0xff) == 0;
        }
        CHECK_EQ(seen0 > 0, 1);
    }
}

static void test_one_calibration(void)
{
    uint16_t word = 0xffff;
    uint16_t row[4] = { 0x101, 0x102, 0x103, 0x104 };

    /* Wi-Fi mode */
    fresh();
    phy.cur_pa_code = 0x5f;
    phy.cur_bb_gain = 0x120;
    fake_set_reg(REG_TONE1, 0x20000000);
    fake_set_reg(REG_IQC, 1u << 12);
    cedar_txiq_cal_one(&phy, 0x20, row, &word, 128, 55, 0);
    CHECK_EQ(field(word, 1) >= -5 && field(word, 1) <= -3, 1);
    CHECK_EQ(field(word, 0) >= 5 && field(word, 0) <= 7, 1);
    CHECK_EQ(word >> 11, 0);
    /* the DC row was forced, not changed */
    CHECK_EQ(det.pbus[2][1], 0x101);
    CHECK_EQ(det.pbus[3][2], 0x104);
    CHECK_EQ(row[0], 0x101);
    CHECK_EQ(det.pbus[1][2], 0);                /* receive words after */
    /* on return: correction enabled and taken from the gain memory
     * again, the tone register as found, calibration mode off, the
     * detector switched on once */
    CHECK_EQ(fake_reg(REG_IQC) >> 11 & 3, 3);
    CHECK_EQ(fake_reg(REG_TONE1), 0x20000000);
    CHECK_EQ(fake_reg(REG_PF) & 1, 0);
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 1);
    CHECK_EQ(fake_i2c(0x67, 0), 0);
    /* the first two accesses: bit 11 set, then bit 12 cleared */
    CHECK_EQ(fake_at(1)->a[1], 1u << 12 | 1u << 11);
    CHECK_EQ(fake_at(3)->a[1], 1u << 11);

    /* Bluetooth mode: the path bit, and the model's other optimum */
    fresh();
    phy.cur_pa_code = 0x5f;
    phy.cur_bb_gain = 0x120;
    cedar_txiq_cal_one(&phy, 0x20, row, &word, 32, 55, 1);
    CHECK_EQ(field(word, 1) >= -2 && field(word, 1) <= 0, 1);
    CHECK_EQ(field(word, 0) >= 5 && field(word, 0) <= 7, 1);
    CHECK_EQ(row[2], 0x103);

    /* loopback mode: the switch closed for the search and opened
     * after, both clocks off, the DC words searched into the row */
    fresh();
    phy.cur_pa_code = 0x5f;
    phy.cur_bb_gain = 0x120;
    cedar_txiq_cal_one(&phy, 0x30, row, &word, 128, 55, 2);
    CHECK_EQ(field(word, 0) >= 3 && field(word, 0) <= 5, 1);
    CHECK_EQ(fake_i2c(0x67, 0) & 0x40, 0);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 2);
    CHECK_EQ(fake_reg(REG_TRX) >> 14 & 15, 0);
    det.pbus[1][2] = 0x30;
    CHECK_EQ(near(row[0], radio_dc_hidden(2, 1)), 1);
    CHECK_EQ(near(row[3], radio_dc_hidden(3, 2)), 1);

    /* the clamped words: +15 and -31, then -15 and +31 */
    fresh();
    det.iq_gain = 24;
    det.iq_phase = -50;
    cedar_txiq_cal_one(&phy, 0x20, row, &word, 128, 55, 0);
    CHECK_EQ(word, 0x3c0 | 33);
    fresh();
    det.iq_gain = -24;
    det.iq_phase = 50;
    cedar_txiq_cal_one(&phy, 0x20, row, &word, 128, 55, 0);
    CHECK_EQ(word, 0x440 | 31);

    /* the level adjustment: a tone far too weak is raised 1 dB a
     * pass, four times, and the search runs at the last value
     * without measuring it */
    fresh();
    det.top16 -= 16 * 12;
    cedar_txiq_cal_one(&phy, 0x20, row, &word, 128, 55, 0);
    {
        unsigned starts = 0, last = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            /* tone starts by the ROM: plain store of the generator */
            if (c->op == OP_WRITE && c->a[0] == 0x600060b8u
                && (c->a[1] & (1u << 18))) {
                starts++;
                last = (uint8_t)(0u - ((c->a[1] >> 10) & 0xff));
            }
        }
        CHECK_EQ(starts, 4);
        CHECK_EQ(last, 55 - 12);
    }
    /* far too strong: 4 dB more attenuation */
    fresh();
    det.top16 += 16 * 12;
    det.knee16 = 16 * 60;
    cedar_txiq_cal_one(&phy, 0x20, row, &word, 128, 55, 0);
    {
        unsigned seen = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            if (c->op == OP_WRITE && c->a[0] == REG_TONE1
                && ((c->a[1] >> 24) & 15) == 0 && (c->a[1] & (1u << 19)))
                seen += (uint8_t)(0u - ((c->a[1] >> 10) & 0xff)) == 55 + 16;
        }
        CHECK_EQ(seen > 0, 1);
    }
}

/* ---- sections 8 and 9 ---- */

static void test_drivers(void)
{
    uint16_t dc_before[5][4];

    fresh();
    phy.cur_pa_code = 0x5f;
    phy.cur_bb_gain = 0x120;
    cedar_tx_dc_calibrate(&phy);
    cedar_bt_tx_dc_calibrate(&phy);
    memcpy(dc_before, phy.cal.tx_dc, sizeof(dc_before));
    /* level 2 was found at attenuation 55 by the power calibration */
    phy.cal.tx_atten[3][2] = 12;
    fake_reset();
    radio_model_reinstall();
    fake_set_i2c(0x6b, 1, 9);
    fake_set_i2c(0x6b, 2, 2 << 4 | 5);

    cedar_tx_iq_calibrate(&phy);
    CHECK_EQ(phy.cal.done_flags & (1u << 14), 1u << 14);
    /* the two normal words: the model's best values at each gain
     * (phase 2 further at 0x30); the loopback word 4 lower again */
    CHECK_EQ(field(phy.cal.tx_iq[0], 1) >= -5 && field(phy.cal.tx_iq[0], 1) <= -3, 1);
    CHECK_EQ(field(phy.cal.tx_iq[0], 0) >= 5 && field(phy.cal.tx_iq[0], 0) <= 7, 1);
    CHECK_EQ(field(phy.cal.tx_iq[1], 0) >= 7 && field(phy.cal.tx_iq[1], 0) <= 9, 1);
    CHECK_EQ(field(phy.cal.loopback_iq, 0) >= 3
             && field(phy.cal.loopback_iq, 0) <= 5, 1);
    /* the DC table is read only */
    CHECK_EQ(memcmp(dc_before, phy.cal.tx_dc, sizeof(dc_before)), 0);
    /* three calibrations: the detector switched on three times */
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 3);
    /* tone levels: the gain in use is 10 dB; at 6 dB the tone is 16
     * units stronger, at 12 dB 8 weaker; the loopback one 40 above
     * that */
    {
        unsigned k = 0;
        unsigned first[3] = { 0, 0, 0 };
        int in_cal = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            /* each calibration begins by clearing bit 12 */
            if (c->op == OP_WRITE && c->a[0] == REG_IQC
                && !(c->a[1] & (1u << 12)) && !in_cal)
                in_cal = 1;
            if (in_cal == 1 && c->op == OP_WRITE && c->a[0] == 0x600060b8u
                && (c->a[1] & (1u << 18))) {
                if (k < 3)
                    first[k] = (uint8_t)(0u - ((c->a[1] >> 10) & 0xff));
                k++;
                in_cal = 2;
            }
            if (c->op == OP_WRITE && c->a[0] == REG_IQC
                && (c->a[1] & (1u << 12)) && in_cal == 2)
                in_cal = 0;
        }
        CHECK_EQ(k, 3);
        CHECK_EQ(first[0], 55 - 16);
        CHECK_EQ(first[1], 55 + 8);
        CHECK_EQ(first[2], 55 + 8 - 40);
    }
    /* on return */
    CHECK_EQ(fake_reg(REG_IQC) >> 11 & 3, 3);
    CHECK_EQ(fake_reg(REG_TSTEP) & 3, 0);
    CHECK_EQ(fake_reg(REG_TRX) >> 14 & 15, 0);
    CHECK_EQ(fake_i2c(0x67, 0) & 0x40, 0);
    CHECK_EQ(fake_reg(REG_DCC) & 0x00ffffffu, 0x113cf0);
    {
        uint8_t blk[CEDAR_SAVED_BLOCK_LEN] = { 0 };
        struct cedar_cal back;

        cedar_cal_block_store(&phy.cal, blk);
        CHECK_EQ(blk[76] | blk[77] << 8, phy.cal.loopback_iq);
        CHECK_EQ(blk[52] | blk[53] << 8, phy.cal.tx_iq[0]);
        memset(&back, 0, sizeof(back));
        cedar_cal_block_load(&back, blk);
        CHECK_EQ(back.loopback_iq, phy.cal.loopback_iq);
    }

    /* done already: nothing */
    fake_reset();
    cedar_tx_iq_calibrate(&phy);
    CHECK_EQ(fake_count(), 0);

    /* Bluetooth: three words, the path's other gain optimum, tone
     * step 32 */
    fake_reset();
    radio_model_reinstall();
    fake_set_i2c(0x6b, 1, 9);
    fake_set_i2c(0x6b, 2, 2 << 4 | 5);
    cedar_bt_tx_iq_calibrate(&phy);
    CHECK_EQ(phy.cal.done_flags & (1u << 11), 1u << 11);
    for (unsigned i = 0; i < 3; i++) {
        int g = field(phy.cal.bt_tx_iq[i], 1);
        int p = field(phy.cal.bt_tx_iq[i], 0);
        int want_p = 6 + (i == 2 ? 2 : 0);

        CHECK_EQ(g >= -2 && g <= 0, 1);
        CHECK_EQ(p >= want_p - 1 && p <= want_p + 1, 1);
    }
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 3);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 0);     /* no loopback */
    {
        unsigned n32 = 0, n_other = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            if (c->op == OP_WRITE && c->a[0] == 0x600060b8u
                && (c->a[1] & (1u << 18))) {
                if ((c->a[1] & 0x3ff) == 32)
                    n32++;
                else
                    n_other++;
            }
        }
        CHECK_EQ(n32 >= 3, 1);
        CHECK_EQ(n_other, 0);
    }
    CHECK_EQ(memcmp(dc_before, phy.cal.tx_dc, sizeof(dc_before)), 0);
}

int main(void)
{
    test_small_entries();
    test_dc_search();
    test_dc_tables();
    test_pair_measurement();
    test_search();
    test_one_calibration();
    test_drivers();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
