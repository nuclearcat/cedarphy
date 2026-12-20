/*
 * Host tests of the calibrations: the synthesiser at every frequency
 * with the frequency memory fill, the RC filter measurement, and the
 * comparison and export of the results (spec/cal_synth_rc.md, with
 * spec/cal_data.md sections 4 and 5).  Expected values are the specs'
 * worked examples and check values.
 */
#include <stdio.h>
#include <string.h>

#include "cedar_phy.h"
#include "cedar_hybrid.h"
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

#define REG_FSW     0x3ff4e0c4u
#define REG_MWR     0x3ff4e148u
#define REG_MRD     0x3ff4e0c0u

static struct cedar_phy phy;

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
    /* "VCO calibration finished", so that the wait takes one poll */
    fake_set_i2c(0x62, 7, 0x80);
}

/* Accesses in the specs' simple I2C model: a masked write is a read
 * and a write. */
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

/* The worked example of section 3.6. */
static void synth_example(void)
{
    fresh();
    fake_set_i2c(0x62, 5, 140);
    fake_set_i2c(0x62, 2, 0xd3);        /* bits 6:4 = 5, bit 7 set */
    fake_set_i2c(0x62, 6, 0xf1);
    fake_set_i2c(0x62, 0, 0xff);
    fake_set_i2c(0x68, 0, 0xa5);
    fake_set_i2c(0x66, 5, 0x86);
}

static void test_rx_cap_and_bt_byte(void)
{
    /* 3.4: code 140 gives 13 and 15; whole registers with bit 6 */
    fresh();
    fake_set_i2c(0x62, 5, 140);
    fake_set_i2c(0x64, 4, 0xff);
    cedar_synth_rx_cap_write(0);
    CHECK_EQ(fake_i2c(0x64, 4), 0x4d);
    CHECK_EQ(fake_i2c(0x64, 7), 0x4f);
    CHECK_EQ(fake_count_op(OP_I2C_READ_MASK), 1);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 2);
    CHECK_EQ(fake_count_op(OP_ROM11), 2);
    cedar_synth_rx_cap_write(1);
    CHECK_EQ(fake_i2c(0x64, 4), 0x4d);
    CHECK_EQ(fake_i2c(0x64, 7), 0x4f);
    cedar_synth_rx_cap_write(2);        /* the second by half the range */
    CHECK_EQ(fake_i2c(0x64, 4), 0x4d);
    CHECK_EQ(fake_i2c(0x64, 7), 0x47);
    cedar_synth_rx_cap_write(3);        /* both */
    CHECK_EQ(fake_i2c(0x64, 4), 0x45);
    CHECK_EQ(fake_i2c(0x64, 7), 0x47);
    cedar_synth_rx_cap_write(200);
    CHECK_EQ(fake_i2c(0x64, 4), 0x45);
    fake_set_i2c(0x62, 5, 0);           /* both codes 0: flipped up */
    cedar_synth_rx_cap_write(3);
    CHECK_EQ(fake_i2c(0x64, 4), 0x48);
    CHECK_EQ(fake_i2c(0x64, 7), 0x48);

    /* 3.5: the code less 5, not below 1; the high nibble kept; no
     * write */
    fresh();
    fake_set_i2c(0x64, 4, 0x4d);
    fake_set_i2c(0x64, 7, 0x4f);
    CHECK_EQ(cedar_synth_bt_rx_cap_byte(4), 0x48);
    CHECK_EQ(cedar_synth_bt_rx_cap_byte(7), 0x4a);
    fake_set_i2c(0x64, 4, 0x46);
    CHECK_EQ(cedar_synth_bt_rx_cap_byte(4), 0x41);
    fake_set_i2c(0x64, 4, 0x40);
    CHECK_EQ(cedar_synth_bt_rx_cap_byte(4), 0x41);
    fake_set_i2c(0x64, 4, 0xa7);
    CHECK_EQ(cedar_synth_bt_rx_cap_byte(4), 0xa2);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 0);
    CHECK_EQ(fake_count_op(OP_I2C_READ), 5);
    CHECK_EQ(fake_i2c(0x64, 4), 0xa7);
}

static void test_vco_one(void)
{
    uint8_t d[3], r[2];
    size_t i = 0;

    synth_example();
    cedar_synth_calibrate_one(&phy, 2412, 0, d, r);
    CHECK_EQ(d[0], 48);
    CHECK_EQ(d[1], 102);
    CHECK_EQ(d[2], 102);
    CHECK_EQ(r[0], 140);
    CHECK_EQ(r[1], 0xd1);
    /* 5 + 8 + 2 + 3 + 3 */
    CHECK_EQ(accesses(), 21);
    /* the divider first */
    while (i < fake_count() && fake_at(i)->op != OP_I2C_WRITE)
        i++;
    CHECK_EQ(fake_at(i)->a[0], 0x63);
    CHECK_EQ(fake_at(i)->a[2], 0);
    CHECK_EQ(fake_at(i)->a[3], 7);
    CHECK_EQ(fake_i2c(0x63, 3), 48);
    CHECK_EQ(fake_i2c(0x63, 5), 102);
    CHECK_EQ(fake_i2c(0x63, 0), 23);
    /* the capacitor code register is read twice */
    {
        size_t n = 0;

        for (i = 0; i < fake_count(); i++)
            n += fake_at(i)->op == OP_I2C_READ_MASK
                 && fake_at(i)->a[0] == 0x62 && fake_at(i)->a[2] == 5;
        CHECK_EQ(n, 2);
    }
    /* the last three accesses: code, register 2 whole, register 6 */
    i = fake_count();
    CHECK_EQ(fake_at(i - 1)->op, OP_I2C_READ_MASK);
    CHECK_EQ(fake_at(i - 1)->a[2], 6);
    CHECK_EQ(fake_at(i - 2)->op, OP_I2C_READ);
    CHECK_EQ(fake_at(i - 2)->a[2], 2);
    CHECK_EQ(fake_at(i - 3)->op, OP_I2C_READ_MASK);
    CHECK_EQ(fake_at(i - 3)->a[2], 5);

    /* the crystal selects the divider: 26 MHz at 2400 */
    synth_example();
    phy.board.xtal_sel = 1;
    cedar_synth_calibrate_one(&phy, 2400, 0, d, r);
    CHECK_EQ(d[0], 91);
    CHECK_EQ(d[1], 19);
    CHECK_EQ(d[2], 177);

    /* a search that never finishes: 100 rounds, results as read */
    synth_example();
    fake_set_i2c(0x62, 7, 0);
    cedar_synth_calibrate_one(&phy, 2400, 0, d, r);
    CHECK_EQ(fake_count_op(OP_DELAY), 100);
    CHECK_EQ(r[0], 140);
    CHECK_EQ(r[1], 0xd1);
}

static void test_synth_all(void)
{
    size_t i;

    synth_example();
    cedar_synth_calibrate_all(&phy);
    CHECK_EQ(phy.cal.done_flags, 1u << 4);
    CHECK_EQ(accesses(), 3831);
    CHECK_EQ(fake_count_op(OP_DELAY), 85);
    /* records 0 and 1, and the last */
    CHECK_EQ(fake_mem(0), 0x0000d18c);
    CHECK_EQ(fake_mem(1), 0x00300000);
    CHECK_EQ(fake_mem(2), 0xa5864a48);
    CHECK_EQ(fake_mem(3), 0x0000d18c);
    CHECK_EQ(fake_mem(4), 0x00300888);
    CHECK_EQ(fake_mem(5), 0xa5864a48);
    CHECK_EQ(fake_mem(3 * 84 + 1), 50u << 16 | 204u << 8 | 205);
    CHECK_EQ(fake_mem(3 * 84 + 2), 0xa5864a48);
    /* what is left behind */
    CHECK_EQ(fake_reg(REG_FSW) & 0xff, 254);
    CHECK_EQ(fake_reg(REG_FSW) & 0x200, 0);
    CHECK_EQ(fake_reg(REG_MWR), 0xa5864a48);
    CHECK_EQ(fake_i2c(0x62, 0) & 0xe0, 0x20);
    CHECK_EQ(fake_i2c(0x62, 2) & 0x80, 0);
    CHECK_EQ(fake_i2c(0x62, 1), 140);
    CHECK_EQ(fake_i2c(0x63, 3), 50);
    CHECK_EQ(fake_i2c(0x63, 4), 204);
    CHECK_EQ(fake_i2c(0x63, 5), 205);
    CHECK_EQ(fake_i2c(0x63, 0), 23);
    CHECK_EQ(fake_i2c(0x64, 4), 0x4d);
    CHECK_EQ(fake_i2c(0x64, 7), 0x4f);
    /* the head: two masked writes, the two copied registers, then the
     * start code 110 */
    CHECK_EQ(fake_at(0)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_at(0)->a[0], 0x62);
    CHECK_EQ(fake_at(0)->a[2], 0);
    CHECK_EQ(fake_at(1)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_at(1)->a[2], 2);
    CHECK_EQ(fake_at(2)->op, OP_I2C_READ);
    CHECK_EQ(fake_at(2)->a[0], 0x68);
    CHECK_EQ(fake_at(2)->a[1], 3);
    CHECK_EQ(fake_at(2)->a[2], 0);
    CHECK_EQ(fake_at(3)->op, OP_I2C_READ);
    CHECK_EQ(fake_at(3)->a[0], 0x66);
    CHECK_EQ(fake_at(3)->a[1], 4);
    CHECK_EQ(fake_at(3)->a[2], 5);
    CHECK_EQ(fake_at(4)->op, OP_I2C_WRITE);
    CHECK_EQ(fake_at(4)->a[0], 0x62);
    CHECK_EQ(fake_at(4)->a[2], 1);
    CHECK_EQ(fake_at(4)->a[3], 110);
    /* every later start code is the code found before */
    {
        size_t n = 0;

        for (i = 5; i < fake_count(); i++)
            if (fake_at(i)->op == OP_I2C_WRITE && fake_at(i)->a[0] == 0x62
                && fake_at(i)->a[2] == 1) {
                CHECK_EQ(fake_at(i)->a[3], 140);
                n++;
            }
        CHECK_EQ(n, 84);
    }

    /* Wi-Fi channels only: fourteen frequencies, the rest untouched */
    synth_example();
    phy.wifi_channels_only = true;
    cedar_synth_calibrate_all(&phy);
    CHECK_EQ(phy.cal.done_flags, 1u << 4);
    CHECK_EQ(accesses(), 636);
    CHECK_EQ(fake_mem(0), 0);
    CHECK_EQ(fake_mem(3 * 13), 0);
    CHECK_EQ(fake_mem(3 * 12), 0x0000d18c);
    CHECK_EQ(fake_mem(3 * 12 + 1), 48u << 16 | 102u << 8 | 102);
    CHECK_EQ(fake_mem(3 * 17 + 2), 0xa5864a48);
    CHECK_EQ(fake_mem(3 * 72), 0x0000d18c);
    CHECK_EQ(fake_mem(3 * 77), 0);
    CHECK_EQ(fake_mem(3 * 84 + 1), 50u << 16 | 204u << 8 | 205);
    {
        size_t n = 0;

        for (i = 0; i < fake_count(); i++)
            n += fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_MWR;
        CHECK_EQ(n, 14 * 3);
    }

    /* every search timing out: 8500 delays, the records still written */
    synth_example();
    fake_set_i2c(0x62, 7, 0);
    cedar_synth_calibrate_all(&phy);
    CHECK_EQ(fake_count_op(OP_DELAY), 8500);
    CHECK_EQ(fake_mem(2), 0xa5864a48);
    CHECK_EQ(phy.cal.done_flags, 1u << 4);
}

static void check_codes(uint8_t f0, uint8_t f1, uint8_t f2, uint8_t f3,
                        uint8_t bt)
{
    CHECK_EQ(phy.cal.filter_cap[0], f0);
    CHECK_EQ(phy.cal.filter_cap[1], f1);
    CHECK_EQ(phy.cal.filter_cap[2], f2);
    CHECK_EQ(phy.cal.filter_cap[3], f3);
    CHECK_EQ(phy.cal.bt_filter_cap[0], bt);
    CHECK_EQ(phy.cal.bt_filter_cap[1], bt);
}

static void test_rc_codes(void)
{
    fresh();
    CHECK_EQ(phy.tx_corner_20, 95);
    CHECK_EQ(phy.tx_corner_40, 195);
    cedar_rc_filter_codes(&phy, 0);
    check_codes(38, 38, 12, 14, 68);
    cedar_rc_filter_codes(&phy, 22);
    check_codes(55, 55, 19, 19, 98);
    cedar_rc_filter_codes(&phy, 56);
    check_codes(82, 82, 29, 29, 127);
    /* other transmit corners: only the transmit codes follow */
    phy.tx_corner_20 = 40;
    phy.tx_corner_40 = 30;
    cedar_rc_filter_codes(&phy, 13);
    check_codes(123, 48, 127, 16, 86);
    CHECK_EQ(fake_count(), 0);
}

static void test_rc_measure(void)
{
    /* reg, msb, lsb, value of the nine masked writes */
    static const uint8_t writes[9][5] = {
        { 0x6a, 6, 4, 0, 2 }, { 0x6a, 0, 5, 4, 2 }, { 0x6a, 4, 7, 4, 11 },
        { 0x68, 1, 5, 5, 1 }, { 0x6a, 4, 0, 0, 1 }, { 0x6a, 4, 3, 3, 0 },
        { 0x6a, 4, 3, 3, 1 }, { 0x68, 1, 5, 5, 0 }, { 0x6a, 4, 0, 0, 0 },
    };
    size_t k = 0;

    fresh();
    fake_set_i2c(0x6a, 5, 0xc0 | 22);   /* only [5:0] is the code */
    fake_set_i2c(0x6a, 4, 0x08);
    fake_set_i2c(0x68, 1, 0xdf);
    phy.cal.done_flags = 0x10;
    cedar_rc_filter_measure(&phy);
    CHECK_EQ(phy.cal.rc_raw, 22);
    check_codes(55, 55, 19, 19, 98);
    CHECK_EQ(phy.cal.done_flags, 0x10 | 1u << 23);
    CHECK_EQ(accesses(), 20);
    CHECK_EQ(fake_count(), 11);
    for (size_t i = 0; i < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

        if (i == 7) {
            CHECK_EQ(c->op, OP_DELAY);
            CHECK_EQ(c->a[0], 100);
        } else if (i == 8) {
            CHECK_EQ(c->op, OP_I2C_READ_MASK);
            CHECK_EQ(c->a[0], 0x6a);
            CHECK_EQ(c->a[1], 2);
            CHECK_EQ(c->a[2], 5);
            CHECK_EQ(c->a[3], 5);
            CHECK_EQ(c->a[4], 0);
        } else {
            CHECK_EQ(c->op, OP_I2C_WRITE_MASK);
            CHECK_EQ(c->a[0], writes[k][0]);
            CHECK_EQ(c->a[1], writes[k][0] == 0x6a ? 2 : 3);
            CHECK_EQ(c->a[2], writes[k][1]);
            CHECK_EQ(c->a[3], writes[k][2]);
            CHECK_EQ(c->a[4], writes[k][3]);
            CHECK_EQ(c->a[5], writes[k][4]);
            k++;
        }
    }
    /* left behind: divider and start bit set, enable and gate off */
    CHECK_EQ(fake_i2c(0x6a, 4), 0xb8);
    CHECK_EQ(fake_i2c(0x68, 1), 0xdf);
    CHECK_EQ(fake_i2c(0x6a, 6), 2);
    CHECK_EQ(fake_i2c(0x6a, 0), 0x20);
    /* no access to the filter block */
    for (size_t i = 0; i < fake_count(); i++)
        CHECK_EQ(fake_at(i)->a[0] == 0x67, 0);

    /* the divider follows the crystal */
    fresh();
    phy.board.xtal_sel = 1;
    cedar_rc_filter_measure(&phy);
    CHECK_EQ(fake_i2c(0x6a, 4) >> 4, 7);
    CHECK_EQ(phy.cal.rc_raw, 0);
    check_codes(38, 38, 12, 14, 68);
    fresh();
    phy.board.xtal_sel = 2;
    cedar_rc_filter_measure(&phy);
    CHECK_EQ(fake_i2c(0x6a, 4) >> 4, 6);
    fresh();
    phy.board.xtal_sel = 3;
    cedar_rc_filter_measure(&phy);
    CHECK_EQ(fake_i2c(0x6a, 4) >> 4, 11);
}

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void test_compare(void)
{
    uint8_t ref[CEDAR_SAVED_BLOCK_LEN];

    fresh();
    memset(ref, 0, sizeof(ref));
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
    CHECK_EQ(fake_count(), 0);

    /* 4 does not count, 5 does, in either direction */
    phy.cal.tx_dc[0][0] = 4;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
    phy.cal.tx_dc[0][0] = 5;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    put16(ref + 12, 10);
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    put16(ref + 12, 9);
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);

    /* of a row of four DC entries only the first two */
    fresh();
    memset(ref, 0, sizeof(ref));
    phy.cal.tx_dc[4][1] = 100;
    phy.cal.tx_dc[4][2] = 100;
    phy.cal.tx_dc[2][3] = 100;
    phy.cal.bt_tx_dc[2][1] = 100;
    phy.cal.bt_tx_dc[0][2] = 100;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 2);

    /* I/Q words: two signed fields each, the top five bits ignored */
    fresh();
    memset(ref, 0, sizeof(ref));
    phy.cal.tx_iq[0] = 0xf800;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
    phy.cal.tx_iq[0] = 5;                       /* low field +5 */
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    phy.cal.tx_iq[0] = 5u << 6 | 4;             /* high +5, low +4 */
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    phy.cal.tx_iq[0] = 0x3c;                    /* low field -4 */
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
    phy.cal.tx_iq[0] = 0x3b;                    /* low field -5 */
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    phy.cal.tx_iq[0] = 0x1bu << 6;              /* high field -5 */
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    phy.cal.tx_iq[0] = 0x10u << 6 | 0x20;       /* -16 and -32 */
    put16(ref + 52, 0x0fu << 6 | 0x1f);         /* +15 and +31 */
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 2);
    put16(ref + 52, 0);
    phy.cal.tx_iq[0] = 0;
    phy.cal.tx_iq[1] = 0x7ff;
    phy.cal.rx_iq[0] = 0x7ff;
    phy.cal.rx_iq[3] = 0x7ff;
    phy.cal.bt_tx_iq[2] = 0x7ff;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);     /* -1 and -1 */
    phy.cal.rx_iq[3] = 0x20;
    phy.cal.bt_tx_iq[2] = 0x400;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 2);

    /* attenuations are signed bytes; the Bluetooth one is unsigned */
    fresh();
    phy.cal.tx_atten[0][0] = -3;
    ref[96] = 2;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    ref[96] = 1;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
    ref[96] = 0;
    phy.cal.tx_atten[3][5] = -128;
    ref[119] = 127;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    ref[119] = 0x80;
    phy.cal.bt_tx_atten = 0xff;
    ref[138] = 0;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);
    ref[138] = 0xfb;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);

    /* the first nine capacitor values */
    fresh();
    memset(ref, 0, sizeof(ref));
    phy.cal.tx_cap[8] = 5;
    phy.cal.tx_cap[9] = 50;
    phy.cal.tx_cap[11] = 50;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 1);

    /* everything that counts: 68; nothing else does */
    fresh();
    memset(ref, 0, sizeof(ref));
    for (unsigned r = 0; r < 5; r++)
        for (unsigned i = 0; i < 4; i++)
            phy.cal.tx_dc[r][i] = 0x100;
    for (unsigned r = 0; r < 3; r++)
        for (unsigned i = 0; i < 4; i++)
            phy.cal.bt_tx_dc[r][i] = 0x100;
    phy.cal.tx_iq[0] = phy.cal.tx_iq[1] = 0x208;
    for (unsigned i = 0; i < 4; i++)
        phy.cal.rx_iq[i] = 0x208;
    for (unsigned i = 0; i < 3; i++)
        phy.cal.bt_tx_iq[i] = 0x208;
    for (unsigned r = 0; r < 4; r++)
        for (unsigned i = 0; i < 6; i++)
            phy.cal.tx_atten[r][i] = 8;
    phy.cal.bt_tx_atten = 8;
    for (unsigned i = 0; i < 12; i++)
        phy.cal.tx_cap[i] = 8;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 68);
    fresh();
    phy.cal.done_flags = 0x00dfff38;
    phy.cal.rc_raw = 40;
    phy.cal.filter_cap[0] = 90;
    phy.cal.bt_filter_cap[1] = 90;
    phy.cal.channel = 13;
    phy.cal.bt_pa_level[0] = 90;
    phy.rf_dc[0] = 0x12345678;
    CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

static void test_export(void)
{
    static uint8_t k[1904];
    size_t rd = 0, wr = 0;

    fresh();
    for (unsigned a = 0; a < 255; a++)
        fake_set_mem((uint8_t)a, 0xa0b0c000u + a);
    fake_set_reg(REG_FSW, 0x12345600);
    phy.cal.done_flags = 0x00dfff38;
    phy.cal.rc_raw = 22;
    phy.cal.filter_cap[2] = 19;
    phy.cal.tx_cap[11] = 7;
    phy.cal_image[137] = 0x74;          /* bytes without a field */
    phy.cal_image[187] = 0x99;
    phy.cal.supply_reading = 0x0d33;
    for (unsigned i = 0; i < 34; i++)
        phy.rf_dc[i] = 0x11000000u + i;
    for (unsigned i = 0; i < 4; i++)
        phy.bb_dc[i] = 0x22000000u + i;
    memset(k, 0xee, sizeof(k));
    cedar_cal_data_export(&phy, k);

    /* three accesses per word: select (read, write), read */
    CHECK_EQ(accesses(), 765);
    for (size_t i = 0; i < fake_count(); i++) {
        rd += fake_at(i)->op == OP_READ && fake_at(i)->a[0] == REG_MRD;
        wr += fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_FSW;
    }
    CHECK_EQ(rd, 255);
    CHECK_EQ(wr, 255);
    CHECK_EQ(fake_reg(REG_FSW), 0x123456fe);
    CHECK_EQ(get32(k + 12), 0xa0b0c000);
    CHECK_EQ(get32(k + 16), 0xa0b0c001);
    CHECK_EQ(get32(k + 12 + 12 * 84 + 8), 0xa0b0c0fe);
    CHECK_EQ(get32(k + 1036), 0x00dfff38);
    CHECK_EQ(k[1036 + 80], 22);
    CHECK_EQ(k[1036 + 86], 19);
    CHECK_EQ(k[1036 + 75], 7);
    CHECK_EQ(k[1036 + 137], 0x74);
    CHECK_EQ(k[1036 + 187], 0x99);
    CHECK_EQ(k[1036 + 194], 0x33);
    CHECK_EQ(k[1036 + 195], 0x0d);
    CHECK_EQ(get32(k + 1232), 0x11000000);
    CHECK_EQ(get32(k + 1232 + 4 * 33), 0x11000021);
    CHECK_EQ(get32(k + 1368), 0x22000000);
    CHECK_EQ(get32(k + 1380), 0x22000003);
    /* not written: the head, the hole, the checksum and what follows */
    for (unsigned i = 0; i < 12; i++)
        CHECK_EQ(k[i], 0xee);
    for (unsigned i = 1032; i < 1036; i++)
        CHECK_EQ(k[i], 0xee);
    for (unsigned i = 1384; i < 1904; i += 13)
        CHECK_EQ(k[i], 0xee);

    /* what was exported restores to the same state and compares equal */
    {
        struct cedar_phy other;
        uint8_t ref[CEDAR_SAVED_BLOCK_LEN];

        cedar_phy_reset(&other);
        cedar_cal_data_restore(&other, k);
        cedar_cal_data_reference(k, ref);
        CHECK_EQ(other.cal.filter_cap[2], 19);
        CHECK_EQ(other.rf_dc[33], 0x11000021);
        CHECK_EQ(cedar_cal_data_compare(&phy, ref), 0);
    }

    /* Wi-Fi channels only: fourteen records, the others left alone */
    fake_reset();
    for (unsigned a = 0; a < 255; a++)
        fake_set_mem((uint8_t)a, 0xa0b0c000u + a);
    phy.wifi_channels_only = true;
    memset(k, 0xee, sizeof(k));
    cedar_cal_data_export(&phy, k);
    CHECK_EQ(accesses(), 126);
    CHECK_EQ(get32(k + 12), 0xeeeeeeee);
    CHECK_EQ(get32(k + 12 + 12 * 12), 0xa0b0c000 + 36);
    CHECK_EQ(get32(k + 12 + 12 * 13), 0xeeeeeeee);
    CHECK_EQ(get32(k + 12 + 12 * 72 + 4), 0xa0b0c000 + 217);
    CHECK_EQ(get32(k + 12 + 12 * 77), 0xeeeeeeee);
    CHECK_EQ(get32(k + 12 + 12 * 84 + 8), 0xa0b0c0fe);
    CHECK_EQ(fake_reg(REG_FSW) & 0xff, 254);
    CHECK_EQ(get32(k + 1036), 0x00dfff38);
}

/* The corner parameters come from the original where the map has
 * them, and are never written back. */
static void test_hybrid_corners(void)
{
    struct cedar_orig_map map;
    uint8_t c20 = 75, c40 = 150;

    fresh();
    memset(&map, 0, sizeof(map));
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.tx_corner_20, 95);
    CHECK_EQ(phy.tx_corner_40, 195);
    map.tx_corner_20 = &c20;
    map.tx_corner_40 = &c40;
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.tx_corner_20, 75);
    CHECK_EQ(phy.tx_corner_40, 150);
    cedar_rc_filter_codes(&phy, 22);
    /* (78 * 750 / 75 - 57) / 10 and (78 * 620 / 150 - 57) / 10 */
    check_codes(72, 55, 26, 19, 98);
    phy.tx_corner_20 = 1;
    phy.tx_corner_40 = 2;
    cedar_hybrid_export(&phy, &map);
    cedar_hybrid_export_runtime(&phy, &map);
    cedar_hybrid_export_tracking(&phy, &map);
    cedar_hybrid_export_init(&phy, &map);
    CHECK_EQ(c20, 75);
    CHECK_EQ(c40, 150);
}

int main(void)
{
    test_rx_cap_and_bt_byte();
    test_vco_one();
    test_synth_all();
    test_rc_codes();
    test_rc_measure();
    test_compare();
    test_export();
    test_hybrid_corners();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
