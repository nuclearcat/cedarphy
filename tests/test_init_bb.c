/*
 * Host tests of the baseband half of init, the calibration data block
 * and the entry points, against the fake HAL.
 *
 * Expected values are derived by hand from spec/init_baseband.md,
 * spec/init_entry.md and spec/cal_data.md; the section is named beside
 * each test.  In access counts quoted from the specs a set_xpd_sar
 * call stands for the two accesses of the library's default; the fake
 * logs it as one call of another kind.
 */
#include <stdio.h>
#include <string.h>
#include "cedar_phy.h"
#include "cedar_hooks.h"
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

#define REG_BBCFG   0x3ff00024u
#define REG_MC      0x3ff45034u
#define REG_MD      0x3ff45038u
#define REG_FE2_DC  0x3ff450dcu
#define REG_TXBASE  0x3ff46000u
#define REG_BTG0    0x3ff4600cu
#define REG_BTG1    0x3ff46010u
#define REG_TRX     0x3ff460a0u
#define REG_ANA     0x3ff48030u
#define REG_TSENS   0x3ff4884cu
#define REG_FSW     0x3ff4e0c4u
#define REG_MWR     0x3ff4e148u
#define REG_AGC_B   0x3ff5c030u
#define REG_AGC_D   0x3ff5c080u
#define REG_RXOFF   0x3ff5c02cu
#define REG_RXBT    0x3ff5c0a4u
#define REG_TXFILT  0x3ff5c400u
#define REG_TIMER   0x60033c00u
#define REG_MACP    0x60033cb8u

/* Which of the calibrations that exist in both forms this build
 * routes to their hooks (src/cedar_hooks.h). */
#ifdef CEDAR_USE_HOOK_SYNTH_CAL
#define SYNTH_HOOKED 1
#else
#define SYNTH_HOOKED 0
#endif
#ifdef CEDAR_USE_HOOK_RC_FILTER
#define RC_HOOKED 1
#else
#define RC_HOOKED 0
#endif
#ifdef CEDAR_USE_HOOK_CAL_COMPARE
#define COMPARE_HOOKED 1
#else
#define COMPARE_HOOKED 0
#endif
#ifdef CEDAR_USE_HOOK_CAL_EXPORT
#define EXPORT_HOOKED 1
#else
#define EXPORT_HOOKED 0
#endif
/* Record word 2 and the first filter code our own calibrations give
 * when every I2C register they read holds 0. */
#define WORD2_ALL_ZERO   0x4141u
#define FILTER_CAP_RAW_0 38

#define FLAGS_STORED   0x00dfff38u  /* a block written after a full run */
#define FLAGS_BB_ENTRY 0x00defd18u  /* the same, entering step B1 */

static struct cedar_phy phy;
static uint8_t init_data[128];
static uint8_t cal_data[1904];

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
    /* "VCO calibration finished", so that the wait takes one poll */
    fake_set_i2c(0x62, 7, 0x80);
}

/* "Accesses" as the specs count them: register reads and writes,
 * delays, and calls of the four I2C accessors. */
static size_t reg_accesses(size_t from, size_t to)
{
    size_t n = 0;

    for (size_t i = from; i < to; i++) {
        enum fake_op op = fake_at(i)->op;

        n += op == OP_READ || op == OP_READ_RAW || op == OP_WRITE
             || op == OP_DELAY || op == OP_I2C_READ || op == OP_I2C_WRITE
             || op == OP_I2C_READ_MASK || op == OP_I2C_WRITE_MASK;
    }
    return n;
}

static size_t count_hook(uint32_t id)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_HOOK && fake_at(i)->a[0] == id;
    return n;
}

static size_t count_rom(uint32_t entry)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_ROM && fake_at(i)->a[0] == entry;
    return n;
}

static void check_update(size_t i, uint32_t addr, uint32_t value)
{
    CHECK_EQ(fake_at(i)->op, OP_READ);
    CHECK_EQ(fake_at(i)->a[0], addr);
    CHECK_EQ(fake_at(i + 1)->op, OP_WRITE);
    CHECK_EQ(fake_at(i + 1)->a[0], addr);
    CHECK_EQ(fake_at(i + 1)->a[1], value);
}

/* The two words of the gain memory entry written to addr: found by
 * the command that stores the first word (spec/tx_power.md 8). */
static int gain_entry(uint8_t addr, uint32_t *word_a, uint32_t *word_b)
{
    for (size_t i = 2; i + 1 < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

        if (c->op == OP_WRITE && c->a[0] == REG_MC
            && (c->a[1] & 0x3ffffu) == (((uint32_t)addr << 8) | 0x100f0u)) {
            *word_b = fake_at(i - 2)->a[1];
            *word_a = fake_at(i + 1)->a[1];
            return 1;
        }
    }
    return 0;
}

/* spec/init_entry.md 3.1 */
static void test_agc_table_entries(void)
{
    fresh();
    fake_set_reg(REG_AGC_B, 0x03c1a4d5);
    cedar_rom0_phy_disable_agc();
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_AGC_B, 0x03c1a5d5);
    cedar_rom1_phy_enable_agc();
    CHECK_EQ(fake_count(), 4);
    check_update(2, REG_AGC_B, 0x03c1a4d5);
    cedar_rom2_disable_agc();
    check_update(4, REG_AGC_B, 0x03c1a5d5);
    cedar_rom3_enable_agc();
    check_update(6, REG_AGC_B, 0x03c1a4d5);
    CHECK_EQ(fake_count(), 8);
}

/* spec/init_entry.md 2.2, 2.3: the three examples, and offsets */
static void test_divider_bytes(void)
{
    uint8_t d[3];

    fresh();
    cedar_rom56_rfpll_reset();
    CHECK_EQ(fake_count(), 0);

    cedar_rom60_rfpll_set_freq(2412, 0, 0, d);
    CHECK_EQ(d[0], 48);
    CHECK_EQ(d[1], 102);
    CHECK_EQ(d[2], 102);
    cedar_rom60_rfpll_set_freq(2437, 3, 0, d);
    CHECK_EQ(d[0], 49);
    CHECK_EQ(d[1], 59);
    CHECK_EQ(d[2], 187);
    cedar_rom60_rfpll_set_freq(2484, 1, 0, d);
    CHECK_EQ(d[0], 95);
    CHECK_EQ(d[1], 98);
    CHECK_EQ(d[2], 118);
    /* 2400 MHz at 40 MHz is exactly 80: 48, 0, 0.  With an offset of
     * one unit, x / 3 is 3276801.33, which single precision (steps of
     * 0.25 there) holds as 3276801.25; divided by 40960 that is
     * 80 + 2^-15 exactly, so the fraction is 2/65536.  Minus one unit
     * gives 3276798.75 and 80 - 2^-15: 47 + 65534/65536.  (Without
     * the rounding to single precision the last bytes would be 2.13
     * and 253.87.) */
    cedar_rom60_rfpll_set_freq(2400, 0, 0, d);
    CHECK_EQ(d[0], 48);
    CHECK_EQ(d[1], 0);
    CHECK_EQ(d[2], 0);
    cedar_rom60_rfpll_set_freq(2400, 0, 1, d);
    CHECK_EQ(d[0], 48);
    CHECK_EQ(d[1], 0);
    CHECK_EQ(d[2], 2);
    cedar_rom60_rfpll_set_freq(2400, 0, -1, d);
    CHECK_EQ(d[0], 47);
    CHECK_EQ(d[1], 255);
    CHECK_EQ(d[2], 254);
    /* further values of the reference, spec/init_entry.md 2.3 */
    {
        static const struct { uint16_t f; uint8_t x; int16_t o; uint8_t b[3]; }
        ref[] = {
            { 2400, 0, -2, { 47, 255, 251 } },
            { 2412, 0, -1, { 48, 102, 100 } },
            { 2437, 0, -3, { 49, 59, 181 } },
            { 2484, 0, -1, { 50, 204, 203 } },
            { 2400, 1, -1, { 91, 19, 174 } },
            { 2400, 2, -1, { 101, 85, 82 } },
            { 2400, 0, -1024, { 47, 247, 119 } },
        };

        for (size_t i = 0; i < sizeof(ref) / sizeof(ref[0]); i++) {
            cedar_rom60_rfpll_set_freq(ref[i].f, ref[i].x, ref[i].o, d);
            CHECK_EQ(d[0], ref[i].b[0]);
            CHECK_EQ(d[1], ref[i].b[1]);
            CHECK_EQ(d[2], ref[i].b[2]);
        }
    }
    /* 24 and 32 MHz: 2400 MHz gives ratios 133.33 and 100 */
    cedar_rom60_rfpll_set_freq(2400, 2, 0, d);
    CHECK_EQ(d[0], 101);
    CHECK_EQ(d[1], 85);
    cedar_rom60_rfpll_set_freq(2400, 4, 0, d);
    CHECK_EQ(d[0], 68);
    CHECK_EQ(d[1], 0);
    CHECK_EQ(d[2], 0);
    CHECK_EQ(fake_count(), 0);
}

/* spec/init_entry.md 2.4, 2.5 */
static void test_restart_and_wait(void)
{
    static const uint8_t bit[4] = { 6, 5, 5, 6 };
    static const uint8_t val[4] = { 1, 0, 1, 0 };

    fresh();
    cedar_rom57_restart_cal();
    CHECK_EQ(fake_count(), 4);
    for (size_t i = 0; i < 4; i++) {
        const struct fake_call *c = fake_at(i);

        CHECK_EQ(c->op, OP_I2C_WRITE_MASK);
        CHECK_EQ(c->a[0], 0x62);
        CHECK_EQ(c->a[1], 1);
        CHECK_EQ(c->a[2], 0);
        CHECK_EQ(c->a[3], bit[i]);
        CHECK_EQ(c->a[4], bit[i]);
        CHECK_EQ(c->a[5], val[i]);
    }

    /* finished at the first poll: the delay comes first */
    fresh();
    cedar_rom59_wait_rfpll_cal_end();
    CHECK_EQ(fake_count(), 2);
    CHECK_EQ(fake_at(0)->op, OP_DELAY);
    CHECK_EQ(fake_at(0)->a[0], 20);
    CHECK_EQ(fake_at(1)->op, OP_I2C_READ_MASK);
    CHECK_EQ(fake_at(1)->a[0], 0x62);
    CHECK_EQ(fake_at(1)->a[2], 7);
    CHECK_EQ(fake_at(1)->a[3], 7);
    CHECK_EQ(fake_at(1)->a[4], 7);

    /* never finished: 100 delays, 100 reads, one message */
    fresh();
    fake_set_i2c(0x62, 7, 0x7f);
    cedar_rom59_wait_rfpll_cal_end();
    CHECK_EQ(fake_count_op(OP_DELAY), 100);
    CHECK_EQ(fake_count_op(OP_I2C_READ_MASK), 100);
    CHECK_EQ(fake_count_op(OP_LOG), 1);
    CHECK_EQ(fake_count(), 201);
    CHECK_EQ(fake_at(200)->op, OP_LOG);
}

/* spec/cal_data.md 3.2, 3.3 */
static void test_freq_mem_records(void)
{
    static const uint32_t w[3] = { 0x11111111, 0x22222222, 0x33333333 };
    uint8_t rec[85 * 12];

    fresh();
    fake_set_reg(REG_FSW, 0x12340000);
    cedar_freq_mem_store_record(84, w);
    CHECK_EQ(fake_count(), 21);
    check_update(0, REG_FSW, 0x123400fc);
    CHECK_EQ(fake_at(2)->op, OP_WRITE);
    CHECK_EQ(fake_at(2)->a[0], REG_MWR);
    CHECK_EQ(fake_at(2)->a[1], 0x11111111);
    check_update(3, REG_FSW, 0x123402fc);
    check_update(5, REG_FSW, 0x123400fc);
    check_update(7, REG_FSW, 0x123400fd);
    CHECK_EQ(fake_mem(252), 0x11111111);
    CHECK_EQ(fake_mem(253), 0x22222222);
    CHECK_EQ(fake_mem(254), 0x33333333);
    /* the address wraps at 8 bits: record 86 is at 2 */
    cedar_freq_mem_store_record(86, w);
    CHECK_EQ(fake_mem(2), 0x11111111);

    /* word k of record c holds 0x01000000 * c + k + 1, little-endian */
    for (unsigned c = 0; c < 85; c++)
        for (unsigned k = 0; k < 3; k++) {
            rec[12 * c + 4 * k] = (uint8_t)(k + 1);
            rec[12 * c + 4 * k + 1] = 0;
            rec[12 * c + 4 * k + 2] = 0;
            rec[12 * c + 4 * k + 3] = (uint8_t)c;
        }

    /* all 85 */
    fresh();
    phy.cal.done_flags = 0x10;
    cedar_freq_mem_reload(&phy, rec);
    CHECK_EQ(fake_count(), 1785);
    CHECK_EQ(reg_accesses(0, fake_count()), 1785);
    CHECK_EQ(phy.cal.done_flags, 0x18);
    CHECK_EQ(fake_mem(0), 0x00000001);
    CHECK_EQ(fake_mem(37), 0x0c000002);
    CHECK_EQ(fake_mem(254), 0x54000003);

    /* Wi-Fi channels only: records 12, 17, ..., 72 and 84 */
    fresh();
    phy.cal.done_flags = 0x00dfff30;
    phy.wifi_channels_only = true;
    cedar_freq_mem_reload(&phy, rec);
    CHECK_EQ(fake_count(), 294);
    CHECK_EQ(phy.cal.done_flags, 0x00dfff38);
    CHECK_EQ(fake_mem(36), 0x0c000001);
    CHECK_EQ(fake_mem(3 * 17 + 1), 0x11000002);
    CHECK_EQ(fake_mem(3 * 72), 0x48000001);
    CHECK_EQ(fake_mem(3 * 84 + 2), 0x54000003);
    CHECK_EQ(fake_mem(0), 0);
    CHECK_EQ(fake_mem(3 * 13), 0);
    CHECK_EQ(fake_mem(3 * 77), 0);

    /* not calibrated, or already loaded: nothing */
    fresh();
    phy.cal.done_flags = 0x08;
    cedar_freq_mem_reload(&phy, rec);
    phy.cal.done_flags = 0x18;
    cedar_freq_mem_reload(&phy, rec);
    phy.cal.done_flags = 0;
    cedar_freq_mem_reload(&phy, rec);
    CHECK_EQ(fake_count(), 0);
    CHECK_EQ(phy.cal.done_flags, 0);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* spec/cal_data.md 2 */
static void test_container_check(void)
{
    uint8_t k[1904];
    uint8_t p[128];

    fresh();
    /* An empty block with empty init data: the only non-zero word is
     * the version, 0x000012ff, so the checksum is 0xffffed00. */
    memset(k, 0, sizeof(k));
    memset(p, 0, sizeof(p));
    CHECK_EQ(cedar_cal_data_check(false, k, p), 0);
    CHECK_EQ(k[0], 0xff);
    CHECK_EQ(k[1], 0x12);
    CHECK_EQ(k[2], 0);
    CHECK_EQ(k[3], 0);
    CHECK_EQ(k[1384], 0x00);
    CHECK_EQ(k[1385], 0xed);
    CHECK_EQ(k[1386], 0xff);
    CHECK_EQ(k[1387], 0xff);
    CHECK_EQ(cedar_cal_data_check(true, k, p), 0);

    /* One word 0x04030201 in the block and one 0x80000000 in the init
     * data: sum 0x840314ff + 0x12ff - 0x12ff ..., by hand:
     * 0x000012ff + 0x04030201 + 0x80000000 = 0x84031500,
     * complement 0x7bfceaff. */
    k[1000] = 1;
    k[1001] = 2;
    k[1002] = 3;
    k[1003] = 4;
    p[127] = 0x80;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 1);
    CHECK_EQ(k[1384], 0x00);            /* the check does not write it */
    CHECK_EQ(cedar_cal_data_check(false, k, p), 0);
    CHECK_EQ(k[1384], 0xff);
    CHECK_EQ(k[1385], 0xea);
    CHECK_EQ(k[1386], 0xfc);
    CHECK_EQ(k[1387], 0x7b);
    CHECK_EQ(cedar_cal_data_check(true, k, p), 0);

    /* the version field is forced before the sum, in the check too */
    k[0] = 0x55;
    k[3] = 0x77;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 0);
    CHECK_EQ(k[0], 0xff);
    CHECK_EQ(k[3], 0);
    /* the MAC, a data byte, the checksum, the init data: all detected */
    k[4] ^= 1;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 1);
    k[4] ^= 1;
    k[1383] ^= 0x10;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 1);
    k[1383] ^= 0x10;
    k[1387] ^= 0x80;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 1);
    k[1387] ^= 0x80;
    p[0] ^= 1;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 1);
    p[0] ^= 1;
    /* bytes after the checksum are not covered */
    k[1388] ^= 0xff;
    k[1903] ^= 0xff;
    CHECK_EQ(cedar_cal_data_check(true, k, p), 0);
    CHECK_EQ(fake_count(), 0);
}

/* spec/cal_data.md 3.1 and 1.1 */
static void test_restore(void)
{
    uint8_t k[1904];
    uint8_t ref[196];

    fresh();
    for (unsigned i = 0; i < sizeof(k); i++)
        k[i] = (uint8_t)(i * 7 + 3);
    put32(k + 1036, 0x00dfff38);
    k[1036 + 81] = 0xfd;                /* channel -3: taken as it is */
    k[1036 + 88] = 61;
    k[1036 + 89] = 62;
    k[1036 + 138] = 9;
    k[1036 + 144] = 0x30;
    k[1036 + 145] = 0x01;
    k[1036 + 176] = 72;
    k[1036 + 177] = 78;
    k[1036 + 188] = 0x5f;
    k[1036 + 189] = 0;
    k[1036 + 190] = 0x20;
    k[1036 + 191] = 0x01;
    put32(k + 1232 + 4 * 33, 0xa1b2c3d4);
    put32(k + 1368 + 4 * 3, 0x01020304);

    cedar_cal_data_restore(&phy, k);
    CHECK_EQ(fake_count(), 0);
    CHECK_EQ(phy.cal.done_flags, 0x00dfff38);
    CHECK_EQ(phy.cal.channel, -3);
    CHECK_EQ(phy.cal.bt_filter_cap[0], 61);
    CHECK_EQ(phy.cal.bt_filter_cap[1], 62);
    CHECK_EQ(phy.cal.bt_tx_atten, 9);
    CHECK_EQ(phy.cal.bt_bb_gain, 0x130);
    CHECK_EQ(phy.cal.rx_gain_max, 72);
    CHECK_EQ(phy.cal.rx_gain_max_bt, 78);
    CHECK_EQ(phy.cal.cal_pa_code, 0x5f);
    CHECK_EQ(phy.cal.cal_bb_gain, 0x120);
    /* TX capacitor byte 0 is saved block offset 64: byte 1100 */
    CHECK_EQ(phy.cal.tx_cap[0], (uint8_t)(1100 * 7 + 3));
    CHECK_EQ(phy.rf_dc[33], 0xa1b2c3d4);
    CHECK_EQ(phy.rf_dc[0], (uint32_t)((uint8_t)(1232 * 7 + 3))
                           | (uint32_t)((uint8_t)(1233 * 7 + 3)) << 8
                           | (uint32_t)((uint8_t)(1234 * 7 + 3)) << 16
                           | (uint32_t)((uint8_t)(1235 * 7 + 3)) << 24);
    CHECK_EQ(phy.bb_dc[3], 0x01020304);
    CHECK_EQ(memcmp(phy.cal_image, k + 1036, 196), 0);

    cedar_cal_data_reference(k, ref);
    CHECK_EQ(memcmp(ref, k + 1036, 196), 0);
}

/* spec/init_baseband.md 6 */
static void test_rx_gain(void)
{
    uint32_t a, b;

    fresh();
    phy.cal.done_flags = FLAGS_BB_ENTRY;
    phy.cal.channel = 11;
    for (unsigned i = 0; i < 34; i++)
        phy.rf_dc[i] = (0x100u + i) << 16 | (0x80u + i);
    for (unsigned i = 0; i < 4; i++)
        phy.bb_dc[i] = (0x40u + i) << 16 | (0x20u + i);
    phy.cal.rx_iq[0] = 0x123;
    phy.cal.rx_iq[3] = 0xfabc;
    fake_set_reg(REG_RXOFF, 0xffffffff);

    cedar_rx_gain_init(&phy, 2437, 3);

    CHECK_EQ(phy.rx_bb_entries, 28);
    CHECK_EQ(phy.rx_top_rf_gain, 0x50);
    CHECK_EQ(phy.cal.rx_gain_max_bt, 78);
    CHECK_EQ(phy.cal.rx_gain_max, 72);
    CHECK_EQ(phy.cal.done_flags, FLAGS_BB_ENTRY | 0x200 | 0x20);
    CHECK_EQ(fake_count_op(OP_HOOK), 0);

    /* 6.3, check values: first and last index of some rows */
    CHECK_EQ(phy.rx_codes_wifi[0], 0x0000);
    CHECK_EQ(phy.rx_codes_wifi[4], 0x0004);
    CHECK_EQ(phy.rx_codes_wifi[5], 0x0400);
    CHECK_EQ(phy.rx_codes_wifi[13], 0x040a);
    CHECK_EQ(phy.rx_codes_wifi[14], 0x3000);
    CHECK_EQ(phy.rx_codes_wifi[27], 0x3802);
    CHECK_EQ(phy.rx_codes_wifi[38], 0x4404);
    CHECK_EQ(phy.rx_codes_wifi[39], 0x4800);
    CHECK_EQ(phy.rx_codes_wifi[42], 0x4803);
    CHECK_EQ(phy.rx_codes_wifi[43], 0x5000);
    CHECK_EQ(phy.rx_codes_wifi[49], 0x5008);
    CHECK_EQ(phy.rx_codes_wifi[55], 0x5028);
    CHECK_EQ(phy.rx_codes_wifi[61], 0x5068);
    CHECK_EQ(phy.rx_codes_wifi[67], 0x50e8);
    CHECK_EQ(phy.rx_codes_wifi[72], 0x50ed);
    CHECK_EQ(phy.rx_codes_bt[33], 0x4005);
    CHECK_EQ(phy.rx_codes_bt[34], 0x4400);
    CHECK_EQ(phy.rx_codes_bt[42], 0x440a);
    CHECK_EQ(phy.rx_codes_bt[43], 0x5000);
    CHECK_EQ(phy.rx_codes_bt[54], 0x500d);
    CHECK_EQ(phy.rx_codes_bt[55], 0x5408);
    CHECK_EQ(phy.rx_codes_bt[78], 0x54ed);

    /* the tune comes first: entry 63 with (crystal select, 2437, 0),
     * divider bytes 0x31 0x3b 0xbb */
    CHECK_EQ(fake_at(0)->op, OP_ROM);
    CHECK_EQ(fake_at(0)->a[0], 63);
    CHECK_EQ(fake_at(0)->a[1], 0);
    CHECK_EQ(fake_at(0)->a[2], 2437);
    CHECK_EQ(fake_at(0)->a[3], 0);
    CHECK_EQ(fake_at(1)->op, OP_I2C_WRITE);
    CHECK_EQ(fake_at(1)->a[0], 0x63);
    CHECK_EQ(fake_at(1)->a[3], 7);
    CHECK_EQ(fake_at(2)->a[2], 3);
    CHECK_EQ(fake_at(2)->a[3], 0x31);
    CHECK_EQ(fake_at(3)->a[3], 0x3b);
    CHECK_EQ(fake_at(4)->a[3], 0xbb);
    CHECK_EQ(fake_at(5)->a[2], 0);
    CHECK_EQ(fake_at(5)->a[3], 23);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 5);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 4);
    CHECK_EQ(fake_count_op(OP_I2C_READ_MASK), 1);

    /* 79 + 73 entries of 8 accesses, then six field updates */
    CHECK_EQ(reg_accesses(0, fake_count()), 5 + 4 + 2 + 152 * 8 + 12);
    CHECK_EQ(fake_count(), 1 + 5 + 4 + 2 + 152 * 8 + 12);

    /* 6.4: Bluetooth entry 0 (RF DC word 0, neutral baseband terms) */
    CHECK_EQ(gain_entry(128, &a, &b), 1);
    CHECK_EQ(a, 0x00010080);
    CHECK_EQ(b, 0x20200000);
    /* Bluetooth entry 78: code 0x54ed, RF DC word 8 */
    CHECK_EQ(gain_entry(128 + 78, &a, &b), 1);
    CHECK_EQ(a, (0x54edu << 17) + (0x108u << 8) + 128u);
    CHECK_EQ(b, (0x88u << 22) + 0x200000u);
    /* Wi-Fi entry 42: code 0x4803, the eighth RF setting: word 16 */
    CHECK_EQ(gain_entry(42, &a, &b), 1);
    CHECK_EQ(a, 0x90071020);
    CHECK_EQ(b, 0x2404048c);
    /* Wi-Fi entry 43, the first of the top 30: the word of channel 11 */
    CHECK_EQ(gain_entry(43, &a, &b), 1);
    CHECK_EQ(a, 0xa0011e20);
    CHECK_EQ(b, 0x2784048c);
    /* Wi-Fi entry 72: baseband stage 4 uses DC word 3 and IQ word 3 */
    CHECK_EQ(gain_entry(72, &a, &b), 1);
    CHECK_EQ(a, 0xa1db1e21);
    CHECK_EQ(b, 0xa7846af0);
    CHECK_EQ(gain_entry(73, &a, &b), 0);
    CHECK_EQ(gain_entry(127, &a, &b), 0);
    CHECK_EQ(gain_entry(128 + 79, &a, &b), 0);

    /* registers */
    CHECK_EQ(fake_reg(REG_RXOFF), 0xffffc8ff);
    CHECK_EQ(fake_reg(REG_RXBT), 78u << 15);
    CHECK_EQ(fake_reg(REG_FE2_DC), 0x18001800);
    check_update(fake_count() - 12, REG_RXOFF, 0xffffc8ff);
    check_update(fake_count() - 2, REG_FE2_DC, 0x18001800);

    /* tables there, memory written: only the registers */
    fake_reset();
    cedar_rx_gain_init(&phy, 2437, 3);
    CHECK_EQ(fake_count(), 12);

    /* calibrations missing: the hooks, Bluetooth first, each after
     * the tables and before the memory */
    fresh();
    phy.cal.done_flags = 0x18;
    cedar_rx_gain_init(&phy, 2437, 3);
    CHECK_EQ(fake_count_op(OP_HOOK), 2);
    CHECK_EQ(fake_at(12)->op, OP_HOOK);
    CHECK_EQ(fake_at(12)->a[0], 8);
    CHECK_EQ(fake_at(12)->a[1], 0x54);
    CHECK_EQ(fake_at(12)->a[2], 79);
    CHECK_EQ(fake_at(12)->a[3], 0x54ed);
    CHECK_EQ(fake_at(12)->a[4], 9);
    CHECK_EQ(fake_at(13)->op, OP_HOOK);
    CHECK_EQ(fake_at(13)->a[0], 17);
    CHECK_EQ(fake_at(13)->a[1], 0x50);
    CHECK_EQ(fake_at(13)->a[2], 73);
    CHECK_EQ(fake_at(13)->a[3], 0x50ed);
    CHECK_EQ(fake_at(13)->a[4], 9);
    /* bit 10 is the RX IQ step inside the Wi-Fi calibration */
    CHECK_EQ(phy.cal.done_flags,
             0x18 | 0x200 | 0x100 | 0x20000 | 0x400 | 0x20);

    /* fewer than three settings dropped: 22 baseband entries on top,
     * all twelve RF settings with none dropped */
    fresh();
    phy.cal.done_flags = FLAGS_BB_ENTRY;
    cedar_rx_gain_init(&phy, 2437, 0);
    CHECK_EQ(phy.rx_bb_entries, 22);
    CHECK_EQ(phy.rx_top_rf_gain, 0x5c);
    /* 5+9+6+5+3+6+5+4+6+4+5 = 58 entries below the top setting, then
     * steps 0..23 there */
    CHECK_EQ(phy.cal.rx_gain_max, 58 + 23);
    CHECK_EQ(phy.rx_codes_wifi[58], 0x5c00);
    CHECK_EQ(phy.rx_codes_wifi[81], 0x5c6d);
}

/* spec/init_baseband.md 7: 158 accesses, two of them set_xpd_sar's */
static void test_register_init(void)
{
    size_t n;

    fresh();
    phy.cal.cal_pa_code = 0x6f;
    phy.cal.cal_bb_gain = 0x130;
    cedar_init_registers(&phy);
    n = fake_count();
    CHECK_EQ(phy.cur_pa_code, 0x6f);
    CHECK_EQ(phy.cur_bb_gain, 0x130);
    CHECK_EQ(reg_accesses(0, n), 156);
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 1);
    CHECK_EQ(count_rom(30), 1);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 4);
    CHECK_EQ(n, 156 + 1 + 1);
    CHECK_EQ(fake_count_op(OP_DELAY), 0);

    /* 7.2 opens the sequence */
    check_update(0, 0x3ff5d000u, 0x1efd0u << 11);
    check_update(2, 0x3ff46048u, 0xa400);
    CHECK_EQ(fake_at(8)->op, OP_WRITE);
    CHECK_EQ(fake_at(8)->a[0], 0x3ff450c4u);
    CHECK_EQ(fake_at(8)->a[1], 1000000);
    CHECK_EQ(fake_at(9)->a[0], 0x3ff450c8u);
    /* 7.9 closes it */
    check_update(n - 2, 0x3ff5c104u, 0x1e2);
    check_update(n - 4, 0x3ff5c804u, 0x9000);

    /* values left behind */
    CHECK_EQ(fake_reg(REG_TXFILT), 0x60a5);
    CHECK_EQ(fake_reg(REG_RXOFF), 0x324048fe);
    CHECK_EQ(fake_reg(REG_AGC_B), 0x03c1a4d5);
    CHECK_EQ(fake_reg(0x3ff5c094u), 0x01b8dd03);
    CHECK_EQ(fake_reg(REG_BBCFG), 0x10000002);
    CHECK_EQ(fake_reg(0x3ff5d03cu), 0x401800aa);
    CHECK_EQ(fake_reg(0x3ff5d040u), 0x80000000);
    CHECK_EQ(fake_reg(0x3ff5c11cu), 0xe000);
    CHECK_EQ(fake_reg(0x3ff5c120u), 0x1e101e1c);
    CHECK_EQ(fake_reg(0x3ff5c044u), 0x01ff2100);
    CHECK_EQ(fake_reg(0x3ff5c124u), 0x8403);
    CHECK_EQ(fake_reg(0x3ff5c01cu), 0x000c00bf);
    /* one register under two addresses: our bits and the ROM's */
    CHECK_EQ(fake_reg(0x3ff5c018u), 0x40000004u | 0x10800000u);
    CHECK_EQ(fake_reg(0x6001c018u), 0x40000004u | 0x10800000u);
    CHECK_EQ(fake_reg(0x3ff4e060u), 2);
    CHECK_EQ(fake_reg(0x3ff4e050u), 0xc0);
    CHECK_EQ(fake_reg(0x3ff460c0u), 0x80);
    CHECK_EQ(fake_reg(0x3ff4e054u), 100);
    CHECK_EQ(fake_reg(0x3ff5cc48u), 0x170433af);

    /* 7.3 step 3 is one update of two fields */
    fresh();
    fake_set_reg(REG_TXFILT, 0xffffffff);
    cedar_init_registers(&phy);
    CHECK_EQ(fake_reg(REG_TXFILT), 0xfff8ffa5 | 0x6000);

    /* 7.7: entry 71 alone is five updates and the ADC set-up */
    fresh();
    cedar_rom71_en_pwdet();
    n = fake_count();
    check_update(0, 0x3ff4e05cu, 0);
    check_update(2, 0x3ff4e05cu, 0);
    check_update(4, 0x3ff4e050u, 0);
    check_update(6, 0x3ff460c0u, 0x80);
    check_update(8, 0x3ff4e050u, 0xc0);
    CHECK_EQ(fake_at(10)->op, OP_XPD_SAR);
    CHECK_EQ(fake_at(10)->a[0], 1);
    cedar_rom105_tx_pwctrl_bg_init();
    CHECK_EQ(fake_count(), 2 * n + 2);
    check_update(2 * n, 0x3ff4e060u, 2);
}

/* The saved block of a calibrated chip, as far as the tests need it. */
static void stored_results(void)
{
    static const uint16_t bt_dc[4] = { 0x101, 0x102, 0x1c3, 0x104 };

    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.cal_pa_code = 0x6f;
    phy.cal.cal_bb_gain = 0x120;
    phy.cal.filter_cap[0] = 55;
    phy.cal.filter_cap[1] = 55;
    phy.cal.filter_cap[2] = 19;
    phy.cal.filter_cap[3] = 19;
    phy.cal.bt_filter_cap[0] = 98;
    phy.cal.bt_filter_cap[1] = 1;
    phy.cal.bt_tx_atten = 0;
    phy.cal.bt_bb_gain = 0x30;
    phy.cal.bt_tx_iq[2] = 0x155;
    memcpy(phy.cal.bt_tx_dc[2], bt_dc, sizeof(bt_dc));
    phy.cal.channel = 3;
    phy.cal.rx_noise = -300;
    phy.cal.noise_est = -310;
}

/* spec/init_baseband.md 1 to 5 */
static void test_bb_half(void)
{
    static const uint8_t pa[8] = {
        0x60, 0x44, 0x74, 0x55, 0x75, 0x5a, 0x7a, 0x5f
    };
    static const uint8_t att[8] = { 20, 21, 25, 24, 22, 26, 24, 20 };
    static const uint32_t hooks[4] = { 18, 22, 14, 15 };
    size_t first_hook = 0, park = 0, n_hook = 0, i_tsens = 0;
    uint32_t a, b;

    fresh();
    stored_results();
    phy.cal.done_flags = FLAGS_BB_ENTRY;
    cedar_init_bb_half(&phy);

    CHECK_EQ(phy.cal.done_flags, FLAGS_STORED);
    CHECK_EQ(phy.cur_pa_code, 0x6f);
    CHECK_EQ(phy.cur_bb_gain, 0x120);
    CHECK_EQ(phy.cal.channel, 11);
    CHECK_EQ(phy.cal.bw_cfg, 0);
    CHECK_EQ(phy.cal.rx_gain_max, 72);
    CHECK_EQ(phy.cal.rx_gain_max_bt, 78);
    CHECK_EQ(phy.rx_bb_entries, 28);

    /* with every result there, the four self-gated hooks are called
     * and find nothing to do; no calibration hook runs */
    for (size_t i = 0; i < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

        if (c->op != OP_HOOK)
            continue;
        if (n_hook == 0)
            first_hook = i;
        if (n_hook < 4) {
            CHECK_EQ(c->a[0], hooks[n_hook]);
            CHECK_EQ(c->a[1], 0);
        }
        n_hook++;
    }
    CHECK_EQ(n_hook, 4);
    CHECK_EQ(fake_at(first_hook + 1)->a[0], 22);
    CHECK_EQ(fake_at(first_hook + 1)->a[2], 0);

    /* B1 (214 accesses, spec/init_defaults.md) then B2: ten I2C
     * writes, the last four the Bluetooth filter */
    CHECK_EQ(reg_accesses(0, first_hook), 214 + 10);
    CHECK_EQ(first_hook, 214 + 10);
    for (size_t i = 214; i < 224; i++) {
        CHECK_EQ(fake_at(i)->op, OP_I2C_WRITE);
        CHECK_EQ(fake_at(i)->a[0], 0x67);
        CHECK_EQ(fake_at(i)->a[1], 1);
    }
    CHECK_EQ(fake_at(220)->a[2], 7);
    CHECK_EQ(fake_at(220)->a[3], 96);
    CHECK_EQ(fake_at(221)->a[2], 8);
    CHECK_EQ(fake_at(221)->a[3], 98);
    CHECK_EQ(fake_at(222)->a[2], 5);
    CHECK_EQ(fake_at(222)->a[3], 0xff);     /* 1 - 2, as a byte */
    CHECK_EQ(fake_at(223)->a[2], 6);
    CHECK_EQ(fake_at(223)->a[3], 1);

    /* B8, B9 right after the hooks: 74 accesses up to the Bluetooth
     * part, which starts by parking transmitter and receiver */
    for (size_t i = first_hook + 4; i < fake_count(); i++)
        if (fake_at(i)->op == OP_HOOK) {
            park = i + 1;
            break;
        }
    CHECK_EQ(reg_accesses(first_hook + 3, park), 74);
    /* B9 with argument 0 is the fixed form (spec/tx_power.md 6) */
    CHECK_EQ(fake_reg(0x3ff4503cu), 0x77777777);
    CHECK_EQ(fake_reg(0x3ff4506cu), 0xfedcba98);

    /* B10, 4.3: the level table for PA code 0x7a, attenuation 0 */
    for (unsigned k = 0; k < 8; k++) {
        CHECK_EQ(phy.cal.bt_pa_level[k], pa[k]);
        CHECK_EQ(phy.cal.bt_atten_level[k], att[k]);
    }
    CHECK_EQ(phy.bt_pa_code, 0x7a);
    CHECK_EQ(phy.cal.bt_bb_gain, 0x30);
    /* 4.2: 79 accesses: 6 (two updates, two delays), 1 + 64, 2, 6 */
    for (size_t i = park; i < fake_count(); i++)
        if (fake_at(i)->op == OP_READ && fake_at(i)->a[0] == REG_TSENS) {
            i_tsens = i;
            break;
        }
    CHECK_EQ(reg_accesses(park, i_tsens), 6 + 1 + 64 + 2 + 6);
    CHECK_EQ(fake_at(park)->a[0], REG_TRX);
    CHECK_EQ(fake_at(park + 6)->op, OP_READ);
    CHECK_EQ(fake_at(park + 6)->a[0], REG_TXBASE);
    /* 4.4: entries 118..125 behind the Wi-Fi ones at 110 */
    CHECK_EQ(gain_entry(118, &a, &b), 1);
    CHECK_EQ(a, 0x2ab01817);
    CHECK_EQ(b, 0x0e098180);
    CHECK_EQ(gain_entry(125, &a, &b), 1);
    CHECK_EQ(a, 0x2ab01817);
    CHECK_EQ(b, 0x0e080180u | 0x5fu << 10);
    /* 4.5 */
    CHECK_EQ(fake_reg(REG_BTG0), 0xe8e7ebec);
    CHECK_EQ(fake_reg(REG_BTG1), 0xece8e6ea);

    /* B11 */
    check_update(i_tsens, REG_TSENS, 2u << 16);
    check_update(i_tsens + 2, REG_TSENS, 0x02020000);
    check_update(i_tsens + 4, REG_TSENS, 0x02020000);
    check_update(i_tsens + 6, REG_TSENS, 0x03020000);
    /* B12 follows at once */
    CHECK_EQ(fake_at(i_tsens + 8)->op, OP_ROM);
    CHECK_EQ(fake_at(i_tsens + 8)->a[0], 63);
    CHECK_EQ(fake_at(i_tsens + 8)->a[2], 2437);

    /* B15 survives B16: the noise floor the receiver starts with */
    CHECK_EQ(phy.cal.rx_noise, -384);
    CHECK_EQ(phy.cal.noise_est, -384);
    /* B16: protection released at the very end */
    check_update(fake_count() - 2, REG_MACP, 0);
    check_update(fake_count() - 4, REG_AGC_B, 0x03c1a4d5 & ~0x100u);

    /* Bluetooth gains frozen: no table, no memory entries */
    fresh();
    stored_results();
    phy.cal.done_flags = FLAGS_BB_ENTRY;
    phy.bt_gain_forced = 1;
    phy.cal.bt_pa_level[0] = 0x11;
    cedar_init_bb_half(&phy);
    CHECK_EQ(phy.cal.bt_pa_level[0], 0x11);
    CHECK_EQ(gain_entry(118, &a, &b), 0);
    CHECK_EQ(fake_reg(REG_BTG0), 0);

    /* nothing calibrated: every hook once, in the order of the steps;
     * the RC measurement is among them only when it is routed out */
    fresh();
    phy.cal.done_flags = 0x2008;
    cedar_init_bb_half(&phy);
    {
        static const uint32_t all[11] = {
            23, 19, 18, 22, 20, 14, 12, 11, 15, 8, 17
        };
        const uint32_t *want = all + !RC_HOOKED;
        size_t n_want = 11 - !RC_HOOKED;
        size_t k = 0;

        for (size_t i = 0; i < fake_count(); i++)
            if (fake_at(i)->op == OP_HOOK) {
                if (k < n_want)
                    CHECK_EQ(fake_at(i)->a[0], want[k]);
                if (fake_at(i)->a[0] == 20)
                    CHECK_EQ(fake_at(i)->a[2], 1);
                k++;
            }
        CHECK_EQ(k, n_want);
    }
    CHECK_EQ(phy.cal.filter_cap[0], RC_HOOKED ? 0 : FILTER_CAP_RAW_0);
    CHECK_EQ(phy.cal.done_flags, 0x00dfff28 | 0x2008);
}

/* spec/init_entry.md 3.2 to 3.4 */
static void test_mac_protection(void)
{
    fresh();
    fake_set_reg(REG_MACP, 0x00000007);
    cedar_mac_protect_on();
    CHECK_EQ(fake_count(), 8);
    check_update(0, REG_MACP, 0x00008007);
    CHECK_EQ(fake_at(2)->op, OP_READ);
    CHECK_EQ(fake_at(2)->a[0], REG_MACP);
    check_update(3, REG_MACP, 0x07ff8007);
    CHECK_EQ(fake_at(5)->op, OP_READ);
    check_update(6, REG_AGC_B, 0x100);
    CHECK_EQ(fake_count_op(OP_DELAY), 0);

    cedar_mac_protect_off();
    CHECK_EQ(fake_count(), 12);
    check_update(8, REG_AGC_B, 0);
    check_update(10, REG_MACP, 0x00000007);

    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    cedar_set_channel_protected(&phy, 11, 0);
    CHECK_EQ(phy.cal.channel, 11);
    check_update(0, REG_MACP, 0x8000);
    CHECK_EQ(fake_at(8)->op, OP_READ_RAW);      /* the channel change */
    CHECK_EQ(fake_at(8)->a[0], REG_TIMER);
    check_update(fake_count() - 2, REG_MACP, 0);
}

/* spec/init_entry.md 4 */
static void test_freq_offset(void)
{
    size_t n;

    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.channel = 6;
    phy.cal.bw_cfg = 0;
    cedar_apply_freq_offset(&phy, 37);
    n = fake_count();
    CHECK_EQ(phy.freq_offset, 37);
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(n - 1)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(1)->op, OP_ROM);
    CHECK_EQ(fake_at(1)->a[0], 62);
    CHECK_EQ(fake_at(1)->a[1], 1);
    CHECK_EQ(fake_at(1)->a[2], 37);
    /* entry 62 is eight updates with plain loads; then 4.2 steps 2, 3 */
    CHECK_EQ(fake_at(2)->op, OP_READ_RAW);
    check_update(18, REG_TXFILT, 0);
    check_update(20, 0x3ff4e054u, 200);
    /* k = 2 * 37 / 5 = 14 */
    CHECK_EQ(fake_reg(0x600050c8u), 1000014);
    CHECK_EQ(fake_reg(0x6001c850u), 31u << 9 | 14u);

    /* forced offset of the init data: 8 units per step, added */
    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.channel = 6;
    phy.board.force_freq_offset_en = 1;
    phy.board.force_freq_offset = -5;
    cedar_apply_freq_offset(&phy, 0);
    CHECK_EQ(phy.freq_offset, -40);
    CHECK_EQ(fake_at(1)->a[2], (uint32_t)-40);
    phy.board.force_freq_offset = 127;
    cedar_apply_freq_offset(&phy, 3);
    CHECK_EQ(phy.freq_offset, 1019);
}

/* A block that passes the check, with the saved block of a calibrated
 * chip in it. */
static void make_cal_data(uint32_t flags)
{
    memset(init_data, 0, sizeof(init_data));
    memset(cal_data, 0, sizeof(cal_data));
    put32(cal_data + 1036, flags);
    cal_data[1036 + 81] = 6;            /* channel when it was written */
    cal_data[1036 + 84] = 55;
    cal_data[1036 + 88] = 98;
    cal_data[1036 + 89] = 98;
    cal_data[1036 + 188] = 0x6f;
    cal_data[1036 + 190] = 0x20;
    cal_data[1036 + 191] = 0x01;
    for (unsigned c = 0; c < 85; c++)
        put32(cal_data + 12 + 12 * c + 8, 0xc0000000u + c);
    (void)cedar_cal_data_check(false, cal_data, init_data);
}

/* spec/init_entry.md 1, spec/cal_data.md 6 */
static void test_entry_point(void)
{
    uint8_t before[1904];
    size_t n, i_reload = 0;

    /* mode none, valid block */
    fresh();
    make_cal_data(FLAGS_STORED);
    cal_data[0] = 0;                    /* the check rewrites these */
    memcpy(before, cal_data, sizeof(before));
    fake_set_reg(0x3ff48844u, 0x5au << 22);  /* temperature code 0x5a */
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 0);
    n = fake_count();
    CHECK_EQ(phy.cal.done_flags, FLAGS_STORED);
    CHECK_EQ(phy.reentry, 1);
    CHECK_EQ(phy.initialised, 0);
    CHECK_EQ(phy.keep_hw_switch_off, 0);
    CHECK_EQ(phy.cal.channel, 11);
    CHECK_EQ(phy.cur_pa_code, 0x6f);
    CHECK_EQ(phy.pwdet_offset, 0x120);
    CHECK_EQ(phy.max_power, phy.board.target_power[0]);
    CHECK_EQ(phy.ref_temp_code, phy.temp_code_at_init);
    CHECK_EQ(cal_data[0], 0xff);
    before[0] = 0xff;
    CHECK_EQ(memcmp(before, cal_data, sizeof(before)), 0);
    /* phase 0, 1 */
    CHECK_EQ(fake_at(0)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(0)->a[0], REG_TIMER);
    CHECK_EQ(fake_at(1)->op, OP_ROM);
    CHECK_EQ(fake_at(1)->a[0], FAKE_ROM_TABLE_INSTALL);
    /* no calibration, no compare, no export */
    CHECK_EQ(count_hook(4), 0);
    CHECK_EQ(count_hook(23), 0);
    CHECK_EQ(count_hook(20), 0);
    CHECK_EQ(count_hook(FAKE_HOOK_COMPARE), 0);
    CHECK_EQ(count_hook(FAKE_HOOK_EXPORT), 0);
    CHECK_EQ(fake_count_op(OP_HOOK), 4);
    /* phase 6: the reload, 1785 accesses, starts at record 0 */
    for (size_t i = 0; i < n; i++)
        if (fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_MWR) {
            i_reload = i - 2;
            break;
        }
    CHECK_EQ(fake_at(i_reload + 1784)->op, OP_WRITE);
    CHECK_EQ(fake_at(i_reload + 1784)->a[0], REG_FSW);
    CHECK_EQ(fake_at(i_reload + 1785)->a[0] == REG_FSW
             && fake_at(i_reload + 1786)->a[0] == REG_MWR, 0);
    CHECK_EQ(fake_mem(2), 0xc0000000);
    CHECK_EQ(fake_mem(3 * 84 + 2), 0xc0000054);
    /* phases 0 to 2 before it: 1, the reset 27, hardware switching
     * off 6, the start bit 2, the I2C masters 10 */
    CHECK_EQ(reg_accesses(0, i_reload), 46);
    /* phases 10 to 12: 23 accesses, from the read of the divider
     * block on */
    {
        size_t i = n;

        while (i > 0 && fake_at(i - 1)->op != OP_I2C_READ)
            i--;
        CHECK_EQ(fake_at(i - 1)->a[0], 0x63);
        CHECK_EQ(fake_at(i - 1)->a[1], 0);
        CHECK_EQ(fake_at(i - 1)->a[2], 0);
        CHECK_EQ(reg_accesses(i - 1, n), 23);
    }
    /* phase 12: hardware switching, then the AGC */
    CHECK_EQ(fake_at(n - 1)->op, OP_WRITE);
    CHECK_EQ(fake_at(n - 1)->a[0], 0x3ff5c038u);
    CHECK_EQ(fake_reg(REG_AGC_D) & 0xc0, 0);

    /* a second call is the wake, and nothing but */
    {
        size_t n2, n3;

        fake_reset();
        fake_set_i2c(0x62, 7, 0x80);
        CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 2), 0);
        n2 = fake_count();
        CHECK_EQ(fake_at(0)->op, OP_READ_RAW);
        CHECK_EQ(fake_at(1)->op, OP_CRIT_ENTER);
        CHECK_EQ(fake_at(n2 - 1)->op, OP_CRIT_EXIT);
        CHECK_EQ(count_rom(FAKE_ROM_TABLE_INSTALL), 0);
        fake_reset();
        fake_set_i2c(0x62, 7, 0x80);
        cedar_phy_wakeup_init(&phy);
        n3 = fake_count();
        CHECK_EQ(n2, n3 + 1);
        /* null init data after init: the same */
        fake_reset();
        fake_set_i2c(0x62, 7, 0x80);
        CHECK_EQ(cedar_register_chipv7_phy(&phy, NULL, cal_data, 1), 0);
        CHECK_EQ(fake_count(), n2);
    }

    /* null init data before any init: nothing but the first load */
    fresh();
    CHECK_EQ(cedar_register_chipv7_phy(&phy, NULL, cal_data, 1), 0);
    CHECK_EQ(fake_count(), 1);
    CHECK_EQ(phy.reentry, 0);

    /* mode 257 is mode 1 */
    fresh();
    make_cal_data(FLAGS_STORED);
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 257), 0);
    CHECK_EQ(count_hook(FAKE_HOOK_EXPORT), 0);
    CHECK_EQ(fake_count(), n);

    /* mode none, valid block whose records are not calibrated: no
     * reload, the synthesiser calibration runs, still returns 0 */
    fresh();
    make_cal_data(FLAGS_STORED & ~0x10u);
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 0);
    CHECK_EQ(count_hook(4), SYNTH_HOOKED);
    CHECK_EQ(fake_mem(2), SYNTH_HOOKED ? 0 : WORD2_ALL_ZERO);
    CHECK_EQ(count_hook(FAKE_HOOK_EXPORT), 0);
    CHECK_EQ(phy.cal.done_flags, FLAGS_STORED);

    /* mode none, bad block: full calibration, export, stamp, 1 */
    fresh();
    make_cal_data(FLAGS_STORED);
    cal_data[1036 + 84] ^= 1;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 1);
    CHECK_EQ(count_hook(4), SYNTH_HOOKED);
    CHECK_EQ(count_hook(23), RC_HOOKED);
    CHECK_EQ(count_hook(20), 1);
    CHECK_EQ(count_hook(17), 1);
    CHECK_EQ(count_hook(FAKE_HOOK_COMPARE), 0);
    CHECK_EQ(count_hook(FAKE_HOOK_EXPORT), EXPORT_HOOKED);
    /* nothing restored: the records and the codes are new or absent */
    CHECK_EQ(fake_mem(2), SYNTH_HOOKED ? 0 : WORD2_ALL_ZERO);
    CHECK_EQ(phy.cal.filter_cap[0], RC_HOOKED ? 0 : FILTER_CAP_RAW_0);
    if (!EXPORT_HOOKED) {
        /* our export wrote the block before the stamp */
        CHECK_EQ(cal_data[1036 + 2], 0xdf);
        CHECK_EQ(cal_data[1036 + 81], 11);
        CHECK_EQ(cal_data[12 + 8], fake_mem(2) & 0xff);
    }
    CHECK_EQ(cedar_cal_data_check(true, cal_data, init_data), 0);
    /* 0x8 at the start, then every step sets its bit; bit 21 is not
     * among them */
    CHECK_EQ(phy.cal.done_flags, FLAGS_STORED);
    /* not restored: no second tune, so one MAC timer load fewer */
    CHECK_EQ(phy.cal.channel, 11);

    /* partial, valid block: restored, everything but bit 21's step
     * redone, compared */
    fresh();
    make_cal_data(FLAGS_STORED);
    fake_set_compare_result(0);
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 0), 0);
    /* the stored code, or the one measured again */
    CHECK_EQ(phy.cal.filter_cap[0], RC_HOOKED ? 55 : FILTER_CAP_RAW_0);
    CHECK_EQ(count_hook(4), SYNTH_HOOKED);
    CHECK_EQ(count_hook(19), 1);
    CHECK_EQ(count_hook(FAKE_HOOK_COMPARE), COMPARE_HOOKED);
    CHECK_EQ(count_hook(FAKE_HOOK_EXPORT), EXPORT_HOOKED);
    CHECK_EQ(phy.cal.done_flags, FLAGS_STORED | 0x00200000);
    /* a comparison that counts something: 1.  Only the stand-in can
     * be told to; in this mode our own comparison meets the restored
     * block again, since the stand-in calibrations change nothing.
     * It gets its difference in the full mode below. */
    fresh();
    make_cal_data(FLAGS_STORED);
    fake_set_compare_result(3);
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 0),
             COMPARE_HOOKED);

    /* full, valid block: not restored, compared with what the state
     * held before the call plus the new results */
    fresh();
    make_cal_data(FLAGS_STORED);
    fake_set_compare_result(68);
    phy.cal.tx_cap[3] = 5;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 2), 1);
    CHECK_EQ(phy.cal.filter_cap[0], RC_HOOKED ? 0 : FILTER_CAP_RAW_0);
    CHECK_EQ(count_hook(FAKE_HOOK_COMPARE), COMPARE_HOOKED);
    CHECK_EQ(count_hook(FAKE_HOOK_EXPORT), EXPORT_HOOKED);
    CHECK_EQ(phy.cal.done_flags, FLAGS_STORED);
    if (!EXPORT_HOOKED)
        CHECK_EQ(cal_data[1036 + 64 + 3], 5);
    /* a difference of 4 does not count */
    fresh();
    make_cal_data(FLAGS_STORED);
    phy.cal.tx_cap[3] = 4;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 2), 0);
    fresh();
    make_cal_data(FLAGS_STORED);
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 255), 0);

    /* Wi-Fi declared unused before init: AGC_D[7:6] at the very end */
    fresh();
    make_cal_data(FLAGS_STORED);
    phy.init_option = 1;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 0);
    check_update(fake_count() - 2, REG_AGC_D, 0xc0);

    /* Wi-Fi channels only: 14 records */
    fresh();
    make_cal_data(FLAGS_STORED);
    phy.wifi_channels_only = true;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 0);
    CHECK_EQ(fake_count(), n - (1785 - 294));
    CHECK_EQ(fake_mem(3 * 12 + 2), 0xc000000c);
    CHECK_EQ(fake_mem(3 * 13 + 2), 0);
}

/* spec/init_entry.md 5, 6 */
static void test_wake_and_close(void)
{
    size_t n, i;

    /* close: 40 accesses, 2 of them set_xpd_sar's */
    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    fake_set_reg(REG_ANA, 0xffffffff);
    fake_set_reg(REG_BBCFG, 0x10000002);
    cedar_phy_close_rf(&phy);
    n = fake_count();
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(n - 1)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(n - 1)->a[0], 0xc0de0001);
    CHECK_EQ(fake_at(n - 2)->op, OP_XPD_SAR);
    CHECK_EQ(fake_at(n - 2)->a[0], 0);
    check_update(n - 4, REG_ANA, 0x27ffffff);
    CHECK_EQ(fake_reg(REG_BBCFG), 0x10000000);
    CHECK_EQ(reg_accesses(0, n), 38);

    /* wake */
    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.channel = 14;
    phy.cal.bw_cfg = 0;
    phy.cal.rx_noise = -392;
    phy.reentry = true;
    fake_set_reg(REG_FSW, 0x00530000);
    cedar_phy_wakeup_init(&phy);
    n = fake_count();
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    check_update(1, REG_TRX, 0xa00);
    CHECK_EQ(fake_at(n - 1)->op, OP_CRIT_EXIT);
    CHECK_EQ(phy.initialised, 0);
    CHECK_EQ(phy.keep_hw_switch_off, 0);
    CHECK_EQ(fake_count_op(OP_PRINTF), 0);
    CHECK_EQ(fake_reg(REG_TRX) & 0xf00, 0);
    /* 5.2: channel 14 is 2484 MHz, code 168; the two timing fields
     * come back, the mode ends at 0 */
    for (i = 0; i < n; i++)
        if (fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == REG_FSW
            && (fake_at(i)->a[1] & 0x18000000u) == 0x10000000u)
            break;
    CHECK_EQ(i < n, 1);
    CHECK_EQ(fake_at(i + 1)->op, OP_READ);
    CHECK_EQ(fake_at(i + 2)->op, OP_READ);
    CHECK_EQ(fake_at(i + 4)->a[1] & 0x000f0000u, 0);
    CHECK_EQ(fake_at(i + 6)->a[1] & 0x00ff0000u, 0);
    CHECK_EQ(fake_at(i + 8)->a[1] & 0x100u, 0);
    CHECK_EQ(fake_at(i + 10)->a[1] & 0xffu, 168);
    CHECK_EQ(fake_at(i + 12)->a[1] & 0x1ffu, 0x100u | 168u);
    CHECK_EQ(fake_reg(REG_FSW) & 0x18ff0000u, 0x00530000);
    CHECK_EQ(fake_reg(REG_FSW) & 0x100u, 0);
    /* the wake does not retune through the ROM or gate the MAC */
    CHECK_EQ(fake_count_op(OP_ROM61), 0);
    CHECK_EQ(fake_reg(REG_MACP), 0);
    CHECK_EQ(count_rom(62), 0);
    CHECK_EQ(count_rom(30), 1);

    /* a channel outside 1..14 is logged at both look-ups */
    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.channel = 15;
    cedar_phy_wakeup_init(&phy);
    CHECK_EQ(fake_count_op(OP_PRINTF), 2);
    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.channel = 0;
    cedar_phy_wakeup_init(&phy);
    CHECK_EQ(fake_count_op(OP_PRINTF), 2);

    /* forced offset: its baseband side is redone at the end of 5.2 */
    fresh();
    phy.cal.done_flags = FLAGS_STORED;
    phy.cal.channel = 1;
    phy.board.force_freq_offset_en = 1;
    phy.freq_offset = 250;
    phy.init_option = 1;
    cedar_phy_wakeup_init(&phy);
    n = fake_count();
    CHECK_EQ(count_rom(62), 1);
    CHECK_EQ(fake_reg(0x3ff4e054u), 200);
    CHECK_EQ(fake_reg(0x600050c8u), 1000100);
    /* and the Wi-Fi-unused option last */
    check_update(n - 3, REG_AGC_D, 0xc0);
}

/* The init export puts back what the import took: both blocks, field
 * for field, and the RX DC words. */
static void test_hybrid_export_init(void)
{
    static struct cedar_phy other;
    struct cedar_orig_map map, out;
    uint8_t cal[196], board[94], rf[136], bb[16];
    uint8_t cal2[196], board2[94], rf2[136], bb2[16];
    uint8_t v8[8];

    for (unsigned i = 0; i < sizeof(cal); i++)
        cal[i] = (uint8_t)(i * 5 + 1);
    for (unsigned i = 0; i < sizeof(board); i++)
        board[i] = (uint8_t)(i * 3 + 2);
    for (unsigned i = 0; i < sizeof(rf); i++)
        rf[i] = (uint8_t)(i + 9);
    for (unsigned i = 0; i < sizeof(bb); i++)
        bb[i] = (uint8_t)(i + 77);
    memset(&map, 0, sizeof(map));
    map.cal_block = cal;
    map.board_block = board;
    map.rf_dc = rf;
    map.bb_dc = bb;
    fresh();
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(memcmp(phy.cal_image, cal, sizeof(cal)), 0);
    CHECK_EQ(phy.cal.rc_raw, cal[80]);
    CHECK_EQ(phy.cal.bt_tx_dc[2][3], cal[174] | cal[175] << 8);

    memset(cal2, 0, sizeof(cal2));
    memset(board2, 0, sizeof(board2));
    memset(rf2, 0, sizeof(rf2));
    memset(bb2, 0, sizeof(bb2));
    memset(v8, 0xee, sizeof(v8));
    memset(&out, 0, sizeof(out));
    out.cal_block = cal2;
    out.board_block = board2;
    out.rf_dc = rf2;
    out.bb_dc = bb2;
    out.reentry = &v8[0];
    out.ref_temp_code = &v8[1];
    out.temp_code_at_init = &v8[2];
    out.bias_value = &v8[3];
    out.pwdet_offset = &v8[4];
    phy.reentry = true;
    phy.ref_temp_code = 0x5a;
    phy.temp_code_at_init = 0x5b;
    phy.pwdet_offset = 0x138;
    cedar_hybrid_export_init(&phy, &out);
    CHECK_EQ(memcmp(rf2, rf, sizeof(rf)), 0);
    CHECK_EQ(memcmp(bb2, bb, sizeof(bb)), 0);
    CHECK_EQ(v8[0], 1);
    CHECK_EQ(v8[1], 0x5a);
    CHECK_EQ(v8[2], 0x5b);
    CHECK_EQ(v8[3], 38);
    CHECK_EQ(v8[4], 0x38);
    CHECK_EQ(v8[5], 0x01);
    CHECK_EQ(v8[6], 0xee);
    /* spec/hybrid_link.md, M3: all 196 bytes go back, the ones
     * without a field (76..77, 128, 137, 139..143, 186..187, 192..195)
     * as they were loaded */
    CHECK_EQ(memcmp(cal2, cal, sizeof(cal)), 0);
    CHECK_EQ(cal2[76], cal[76]);
    CHECK_EQ(cal2[128], cal[128]);
    CHECK_EQ(cal2[137], cal[137]);
    CHECK_EQ(cal2[143], cal[143]);
    CHECK_EQ(cal2[187], cal[187]);
    CHECK_EQ(cal2[195], cal[195]);
    /* a field changed since the load wins over the image */
    phy.cal.channel = 11;
    phy.cal.bt_pa_level[7] = 0x5f;
    cedar_hybrid_export_init(&phy, &out);
    CHECK_EQ(cal2[81], 11);
    CHECK_EQ(cal2[127], 0x5f);
    CHECK_EQ(cal2[128], cal[128]);
    CHECK_EQ(cal2[80], cal[80]);
    /* board block offsets 0 and 5..10 (spec/state.md) */
    CHECK_EQ(board2[0], board[0]);
    CHECK_EQ(memcmp(board2 + 5, board + 5, 6), 0);
    CHECK_EQ(phy.board.version, board[0]);
    CHECK_EQ(phy.board.rx_comp_second[1], (int8_t)board[6]);
    CHECK_EQ(phy.board.rx_comp_third[2], (int8_t)board[10]);
    /* a second import of the exported blocks gives the same state */
    cedar_phy_reset(&other);
    cedar_hybrid_import(&other, &out);
    CHECK_EQ(other.cal.done_flags, phy.cal.done_flags);
    CHECK_EQ(other.cal.bt_bb_gain, phy.cal.bt_bb_gain);
    CHECK_EQ(other.cal.track_atten, phy.cal.track_atten);
    CHECK_EQ(other.board.xtal_sel, phy.board.xtal_sel);
    CHECK_EQ(other.board.pwdet_option, phy.board.pwdet_option);
    CHECK_EQ(other.board.force_freq_offset, phy.board.force_freq_offset);
    CHECK_EQ(other.board.spur[2].en, phy.board.spur[2].en);
    CHECK_EQ(other.board.spur[1].num, phy.board.spur[1].num);
    CHECK_EQ(memcmp(other.board.limit_20_second, phy.board.limit_20_second,
                    sizeof(phy.board.limit_20_second)), 0);
    CHECK_EQ(memcmp(other.board.target_power, phy.board.target_power,
                    sizeof(phy.board.target_power)), 0);
}

/* What init itself leaves for the export: the parsed board block with
 * offsets 0 and 5..10 (spec/state.md, spec/init_data.md), the saved
 * block of the calibration data byte for byte apart from what init
 * recomputes, and the channel data source map
 * (spec/init_defaults.md 7.2 step 3). */
static void test_init_export(void)
{
    struct cedar_orig_map out;
    uint8_t cal2[196], board2[94], map2[11];

    fresh();
    make_cal_data(FLAGS_STORED);
    /* ESP-IDF's default values of the bytes concerned */
    init_data[0] = 3;
    init_data[32] = (uint8_t)-4;
    init_data[33] = (uint8_t)-4;
    init_data[34] = (uint8_t)-2;
    init_data[35] = (uint8_t)-16;
    init_data[36] = (uint8_t)-16;
    init_data[37] = (uint8_t)-16;
    /* bytes of the saved block no procedure uses */
    cal_data[1036 + 76] = 0x71;
    cal_data[1036 + 77] = 0x72;
    cal_data[1036 + 128] = 0x73;
    cal_data[1036 + 137] = 0x74;
    cal_data[1036 + 139] = 0x75;
    cal_data[1036 + 143] = 0x76;
    cal_data[1036 + 186] = 0x77;
    cal_data[1036 + 187] = 0x78;
    cal_data[1036 + 192] = 0x79;
    cal_data[1036 + 195] = 0x7a;
    (void)cedar_cal_data_check(false, cal_data, init_data);
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 0);

    memset(cal2, 0, sizeof(cal2));
    memset(board2, 0xee, sizeof(board2));
    memset(map2, 0xee, sizeof(map2));
    memset(&out, 0, sizeof(out));
    out.cal_block = cal2;
    out.board_block = board2;
    out.chan_src_map = map2;
    cedar_hybrid_export_init(&phy, &out);

    CHECK_EQ(board2[0], 3);
    CHECK_EQ((int8_t)board2[5], -20);
    CHECK_EQ((int8_t)board2[6], -20);
    CHECK_EQ((int8_t)board2[7], -18);
    CHECK_EQ((int8_t)board2[8], -30);
    CHECK_EQ((int8_t)board2[9], -30);
    CHECK_EQ((int8_t)board2[10], -30);
    CHECK_EQ((int8_t)board2[2], -4);

    CHECK_EQ(cal2[76], 0x71);
    CHECK_EQ(cal2[77], 0x72);
    CHECK_EQ(cal2[128], 0x73);
    CHECK_EQ(cal2[137], 0x74);
    CHECK_EQ(cal2[139], 0x75);
    CHECK_EQ(cal2[143], 0x76);
    CHECK_EQ(cal2[186], 0x77);
    CHECK_EQ(cal2[187], 0x78);
    CHECK_EQ(cal2[192], 0x79);
    CHECK_EQ(cal2[195], 0x7a);
    CHECK_EQ(cal2[0], 0x38);
    CHECK_EQ(cal2[1], 0xff);
    CHECK_EQ(cal2[2], 0xdf);
    CHECK_EQ(cal2[81], 11);             /* init ends on channel 11 */
    CHECK_EQ(cal2[84], 55);
    CHECK_EQ(cal2[176], 72);
    CHECK_EQ(cal2[177], 78);

    /* the map is what the sequencer programming stored, and that is
     * not the reset state */
    CHECK_EQ(memcmp(map2, phy.chan_src_map, sizeof(map2)), 0);
    {
        static struct cedar_phy blank;

        cedar_phy_reset(&blank);
        CHECK_EQ(memcmp(map2, blank.chan_src_map, sizeof(map2)) != 0, 1);
    }
}

int main(void)
{
    test_agc_table_entries();
    test_divider_bytes();
    test_restart_and_wait();
    test_freq_mem_records();
    test_container_check();
    test_restore();
    test_rx_gain();
    test_register_init();
    test_bb_half();
    test_mac_protection();
    test_freq_offset();
    test_entry_point();
    test_wake_and_close();
    test_hybrid_export_init();
    test_init_export();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
