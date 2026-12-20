/*
 * Host tests of the background tracking against the fake HAL.
 *
 * Every expected value here is derived by hand from
 * spec/tx_tracking.md; the section is named beside each test.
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

#define REG_PD      0x3ff4e050u
#define REG_PM      0x3ff4e060u
#define REG_SD(i)   (0x3ff4e080u + 4u * (i))
#define REG_DG1     0x3ff46008u
#define REG_START_FORCE 0x3ff4882cu
#define REG_ATTEN2  0x3ff48838u
#define REG_ADDR3   0x3ff48844u
#define REG_TSENS   0x3ff4884cu
#define REG_READ_CTRL2 0x3ff48890u
#define REG_MEAS_START2 0x3ff48894u
#define REG_APB_SARADC 0x3ff66010u
#define REG_BBSEL   0x3ff5d008u
#define REG_FSW     0x3ff4e0c4u
#define REG_FST     0x3ff4e168u

static struct cedar_phy phy;

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
}

static void check_write(size_t i, uint32_t addr, uint32_t value)
{
    const struct fake_call *c = fake_at(i);

    CHECK_EQ(c->op, OP_WRITE);
    CHECK_EQ(c->a[0], addr);
    CHECK_EQ(c->a[1], value);
}

static void check_read(size_t i, uint32_t addr)
{
    const struct fake_call *c = fake_at(i);

    CHECK_EQ(c->op, OP_READ);
    CHECK_EQ(c->a[0], addr);
}

static void check_update(size_t i, uint32_t addr, uint32_t value)
{
    check_read(i, addr);
    check_write(i + 1, addr, value);
}

static size_t count_reads(uint32_t addr)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_READ && fake_at(i)->a[0] == addr;
    return n;
}

/* Section 9.3 */
static void test_linear_to_db(void)
{
    static const uint8_t k[16] = {
        0, 4, 8, 12, 16, 19, 22, 25, 28, 31, 34, 36, 39, 41, 44, 46,
    };

    fresh();
    for (int v = 0; v < 16; v++)
        CHECK_EQ(cedar_rom93_linear_to_db(v, 3), k[v]);
    /* 16..31: n = 1, 48 + K[v & 15] */
    CHECK_EQ(cedar_rom93_linear_to_db(16, 3), 48);
    CHECK_EQ(cedar_rom93_linear_to_db(17, 3), 52);
    CHECK_EQ(cedar_rom93_linear_to_db(31, 3), 94);
    /* 32: n = 2, 96 + K[(32 >> 1) & 15] */
    CHECK_EQ(cedar_rom93_linear_to_db(32, 3), 96);
    CHECK_EQ(cedar_rom93_linear_to_db(47, 3), 96 + 25);  /* 23 & 15 = 7 */
    /* 5400: top bit 12, n = 9, 5400 >> 8 = 21 -> K[5] */
    CHECK_EQ(cedar_rom93_linear_to_db(5400, 3), 432 + 19);
    /* 24570, the largest on the path: top bit 14, n = 11,
     * 24570 >> 10 = 23 -> K[7] */
    CHECK_EQ(cedar_rom93_linear_to_db(24570, 3), 528 + 25);
    /* other scalings: s = 0 shifts left by 3, s = 5 right by 2 */
    CHECK_EQ(cedar_rom93_linear_to_db(2, 0), 48);
    CHECK_EQ(cedar_rom93_linear_to_db(1, 2), 8);
    CHECK_EQ(cedar_rom93_linear_to_db(64, 5), 48);
    /* negative after an arithmetic shift: top bit 31, n = 28,
     * 48 * 28 + K[15] */
    CHECK_EQ(cedar_rom93_linear_to_db(-1, 4), 1344 + 46);
    CHECK_EQ(fake_count(), 0);
}

/* Section 9.4 */
static void test_filter(void)
{
    int16_t acc;

    /* shift 4, step 1: threshold 64 */
    acc = 0;
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(10, &acc, 4, 1), 0);
    CHECK_EQ(acc, 10);
    acc = 60;                               /* 10 + 60 - 3 = 67 */
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(10, &acc, 4, 1), -1);
    CHECK_EQ(acc, 3);
    acc = -60;                              /* -60 >> 4 = -4: -66 */
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(-10, &acc, 4, 1), 1);
    CHECK_EQ(acc, -2);
    acc = -1;                               /* -1 >> 4 = -1: 0 */
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(0, &acc, 4, 1), 0);
    CHECK_EQ(acc, 0);
    acc = 0;                                /* exactly at the threshold */
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(64, &acc, 4, 1), -1);
    CHECK_EQ(acc, 0);
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(-64, &acc, 4, 1), 1);
    CHECK_EQ(acc, 0);
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(63, &acc, 4, 1), 0);
    CHECK_EQ(acc, 63);
    /* a constant error of 4 settles at 64 and steps; 3 never does:
     * from 48, 3 + 48 - 3 = 48 */
    acc = 48;
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(3, &acc, 4, 1), 0);
    CHECK_EQ(acc, 48);
    /* shift 2, step 3: threshold 3 << 4 = 48 */
    acc = 0;
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(50, &acc, 2, 3), -3);
    CHECK_EQ(acc, 2);
    acc = 0;
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(-48, &acc, 2, 3), 3);
    CHECK_EQ(acc, 0);
    /* 16-bit wrap of the sum: 32767 + 32767 - 2047 = 63487 = -2049 */
    acc = 32767;
    CHECK_EQ(cedar_rom104_get_pwctrl_correct(32767, &acc, 4, 1), 1);
    CHECK_EQ(acc, -1985);
}

/* Conversions d = {4095, 1000 x 3, 500 x 2, 100 x 2}, stored
 * inverted: r = 600, sig = 6000 - 600 = 5400, ref = 3000 - 600 = 2400.
 * L(5400) = 451 (above); L(2400): top bit 11, n = 8, 2400 >> 7 = 18
 * -> K[2]: 384 + 8 = 392.  So entry 103 returns offset + 59. */
static void set_detector(void)
{
    static const uint16_t d[8] = {
        4095, 1000, 1000, 1000, 500, 500, 100, 100,
    };

    for (unsigned i = 0; i < 8; i++)
        fake_set_reg(REG_SD(i), 0xabcde000u | (~(uint32_t)d[i] & 0xfffu));
}

/* Sections 9.1 and 9.2 */
static void test_sar_dout(void)
{
    uint16_t d[8];

    fresh();
    for (unsigned i = 0; i < 8; i++)
        fake_set_reg(REG_SD(i), 0xfffff000u | (i * 0x111u));
    cedar_rom75_read_sar_dout(d);
    CHECK_EQ(fake_count(), 8);
    for (unsigned i = 0; i < 8; i++) {
        check_read(i, REG_SD(i));
        CHECK_EQ(d[i], 0xfffu - i * 0x111u);
    }

    fake_reset();
    set_detector();
    CHECK_EQ(cedar_rom103_get_sar_dout(300), 359);
    CHECK_EQ(fake_count(), 8);
    CHECK_EQ(cedar_rom103_get_sar_dout(0xffff), 58);    /* 16-bit sum */

    /* signal below the baseline: sig = max(-600, 0) = 0, L = 0 */
    for (unsigned i = 1; i <= 3; i++)
        fake_set_reg(REG_SD(i), 0xfff);
    CHECK_EQ(cedar_rom103_get_sar_dout(300), 300 - 392);
}

/* Sections 6 and 7 */
static void test_temperature(void)
{
    CHECK_EQ(cedar_temp_gain_step(100, 100), 0);
    CHECK_EQ(cedar_temp_gain_step(106, 100), 0);
    CHECK_EQ(cedar_temp_gain_step(107, 100), 1);
    CHECK_EQ(cedar_temp_gain_step(100, 106), 0);    /* toward zero */
    CHECK_EQ(cedar_temp_gain_step(100, 107), -1);
    CHECK_EQ(cedar_temp_gain_step(255, 0), 24);     /* 36 clamped */
    CHECK_EQ(cedar_temp_gain_step(0, 255), -24);
    CHECK_EQ(cedar_temp_gain_step(168, 0), 24);
    CHECK_EQ(cedar_temp_gain_step(167, 0), 23);

    fresh();
    fake_set_reg(REG_ADDR3, (0x5au << 22) | 0xc03fffffu);
    CHECK_EQ(cedar_temp_read(), 0x5a);
    CHECK_EQ(fake_count(), 10);
    check_update(0, REG_TSENS, 1u << 26);
    CHECK_EQ(fake_at(2)->op, OP_DELAY);
    CHECK_EQ(fake_at(2)->a[0], 1);
    check_read(3, REG_ADDR3);
    check_update(4, REG_TSENS, 0);
    check_update(6, REG_TSENS, 0);
    check_update(8, REG_TSENS, 1u << 24);
}

/* Sections 3 and 4 */
static void test_arm(void)
{
    fresh();
    cedar_pwdet_adc_setup();
    CHECK_EQ(fake_count(), 19);
    CHECK_EQ(fake_at(0)->op, OP_XPD_SAR);
    CHECK_EQ(fake_at(0)->a[0], 1);
    check_update(1, REG_READ_CTRL2, 1u << 27);
    check_update(3, REG_APB_SARADC, 0);
    check_update(5, REG_READ_CTRL2, 1u << 27);
    check_update(7, REG_MEAS_START2, 1u << 31);
    check_update(9, REG_MEAS_START2, 1u << 31);
    check_update(11, REG_START_FORCE, 3u << 2);
    check_update(13, REG_ATTEN2, 0);
    check_update(15, REG_ATTEN2, 0);
    check_update(17, REG_START_FORCE, (3u << 2) | (4u << 5));

    /* the fields that are cleared */
    fake_reset();
    fake_set_reg(REG_READ_CTRL2, 0xffffffff);
    fake_set_reg(REG_APB_SARADC, 0xffffffff);
    fake_set_reg(REG_MEAS_START2, 0xffffffff);
    fake_set_reg(REG_ATTEN2, 0xffffffff);
    fake_set_reg(REG_START_FORCE, 0xffffffff);
    fake_set_reg(REG_PM, 0xffffffff);
    cedar_pwdet_arm(&phy);
    CHECK_EQ(fake_count(), 23);
    check_update(3, REG_APB_SARADC, 0xfffffffb);
    check_update(5, REG_READ_CTRL2, 0xefffffff);
    check_update(9, REG_MEAS_START2, 0x8007ffff);
    check_update(13, REG_ATTEN2, 0x3fffffff);
    check_update(15, REG_ATTEN2, 0x3ffffffc);
    check_update(17, REG_START_FORCE, 0xffffff9f);
    check_update(19, REG_PM, 0xfffffffe);
    check_update(21, REG_PM, 0xffffffff);
    CHECK_EQ(phy.pwdet_armed, 1);
}

/* Section 8.  Channel 1 is code 12, whose record starts at frequency
 * memory address 36; the comparator model is that of the capacitor
 * correction tests. */
static void test_cap_track(void)
{
    /* tracking disabled */
    fresh();
    phy.cal.channel = 1;
    phy.synth_track_enabled = 0;
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_count(), 2);
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(1)->op, OP_CRIT_EXIT);

    /* enabled is the initial state; Bluetooth owns channel selection */
    fresh();
    phy.cal.channel = 1;
    fake_set_reg(REG_BBSEL, 1u << 29);
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_count(), 3);
    check_read(1, REG_BBSEL);

    /* software retune in progress */
    fresh();
    phy.cal.channel = 1;
    phy.sw_retune_active = 1;
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_count(), 3);

    /* comparator off: "off" (6 calls), one I2C read, "on" (4) */
    fresh();
    phy.cal.channel = 1;
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_count(), 14);
    check_read(2, REG_FST);
    CHECK_EQ(fake_at(8)->op, OP_I2C_READ_MASK);
    check_read(9, REG_FSW);
    CHECK_EQ(fake_at(13)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 0);

    /* ... and with the Wi-Fi channel held, no "on" */
    fresh();
    phy.cal.channel = 1;
    phy.hold_wifi_channel = 1;
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_count(), 10);

    /* a step up: the correction's 12 calls, then the direct write of
     * the new code to block 0x62, host 1, register 1 */
    fresh();
    phy.cal.channel = 1;
    fake_set_i2c(0x62, 0, 0x80);
    fake_set_i2c(0x62, 5, 0x01);
    fake_set_mem(36, 0x10abcd20);
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_count(), 2 + 6 + 12 + 1 + 4 + 1);
    CHECK_EQ(fake_mem(36), 0x11abcd21);
    CHECK_EQ(fake_at(20)->op, OP_I2C_WRITE);
    CHECK_EQ(fake_at(20)->a[0], 0x62);
    CHECK_EQ(fake_at(20)->a[1], 1);
    CHECK_EQ(fake_at(20)->a[2], 1);
    CHECK_EQ(fake_at(20)->a[3], 0x21);

    /* a new code of 0 is stored but not written to the block */
    fresh();
    phy.cal.channel = 1;
    fake_set_i2c(0x62, 0, 0x80);
    fake_set_i2c(0x62, 5, 0x01);
    fake_set_mem(36, 0x000000ff);
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_mem(36), 0x01000000);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 0);
    CHECK_EQ(fake_count(), 2 + 6 + 12 + 4 + 1);

    /* channel codes: 13 -> 72 (address 216), 14 -> 84 (address 252) */
    fresh();
    phy.cal.channel = 13;
    fake_set_i2c(0x62, 0, 0x80);
    fake_set_i2c(0x62, 5, 0x02);
    fake_set_mem(216, 0x00000010);
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_mem(216), 0xff00000f);
    CHECK_EQ(fake_i2c(0x62, 1), 0x0f);
    fresh();
    phy.cal.channel = 14;
    fake_set_i2c(0x62, 0, 0x80);
    fake_set_i2c(0x62, 5, 0x01);
    fake_set_mem(252, 0x00000010);
    cedar_synth_cap_track(&phy);
    CHECK_EQ(fake_mem(252), 0x01000011);
}

/* A state in which one call measures and nothing else happens: a
 * single measurement armed and finished (PD all zero), capacitor
 * tracking off, every class target 78 (19.5 dBm, 312 in 1/16 dBm),
 * frame rate 16 (MCS 0, 20 MHz).  The detector reads offset + 59. */
static void measuring(int power)
{
    fresh();
    set_detector();
    phy.synth_track_enabled = 0;
    phy.pwdet_armed = 1;
    phy.pwdet_offset = (uint16_t)(power - 59);
    memset(phy.class_power, 78, sizeof(phy.class_power));
    phy.cal.channel = 1;
    fake_set_reg(REG_PM, 0x40u << 24);
}

/* Section 1: early returns, the gate, re-arming */
static void test_entry(void)
{
    /* tracking disabled: one read of PD (step 6; continuous mode, so
     * no arming), then the capacitor tracking's nested critical
     * section */
    fresh();
    phy.synth_track_enabled = 0;
    phy.tracking_disabled = 1;
    phy.track_meas_power = 77;
    phy.skip_power_detect_once = 0x9c;
    fake_set_reg(REG_PD, 1);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(fake_count(), 5);
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    check_read(1, REG_PD);
    CHECK_EQ(fake_at(2)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(3)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(3)->a[0], 0xc0de0002u);
    CHECK_EQ(fake_at(4)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(4)->a[0], 0xc0de0001u);
    CHECK_EQ(phy.track_meas_power, 77);         /* kept */
    CHECK_EQ(phy.track_passes, 0);
    CHECK_EQ(phy.skip_power_detect_once, 0);    /* step 7 */

    /* skip once: the same, and the flag is cleared */
    fresh();
    phy.synth_track_enabled = 0;
    phy.skip_power_detect_once = 1;
    phy.track_meas_power = 77;
    fake_set_reg(REG_PD, 1);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(fake_count(), 5);
    CHECK_EQ(phy.track_meas_power, 77);
    CHECK_EQ(phy.skip_power_detect_once, 0);

    /* nothing armed, detector not continuous: two reads, gate fails,
     * P <- 0; step 6 reads again and arms (23 calls) */
    fresh();
    phy.synth_track_enabled = 0;
    phy.track_meas_power = 77;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(fake_count(), 1 + 2 + 1 + 23 + 2 + 1);
    check_read(1, REG_PD);
    check_read(2, REG_PD);
    check_read(3, REG_PD);
    CHECK_EQ(fake_at(4)->op, OP_XPD_SAR);
    CHECK_EQ(phy.track_meas_power, 0);
    CHECK_EQ(phy.track_passes, 0);
    CHECK_EQ(phy.pwdet_armed, 1);
    CHECK_EQ(fake_reg(REG_PM), 1);

    /* continuous, but the state machine is busy: three reads, fail */
    fresh();
    phy.synth_track_enabled = 0;
    phy.track_meas_power = 77;
    fake_set_reg(REG_PD, 1u | (1u << 24));
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(fake_count(), 1 + 3 + 1 + 2 + 1);
    CHECK_EQ(phy.track_meas_power, 0);
    CHECK_EQ(phy.pwdet_armed, 0);

    /* armed but not finished (bit 31): two reads, fail; stays armed */
    fresh();
    phy.synth_track_enabled = 0;
    phy.pwdet_armed = 1;
    fake_set_reg(REG_PD, 1u << 31);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(fake_count(), 1 + 2 + 1 + 2 + 1);
    CHECK_EQ(phy.pwdet_armed, 1);

    /* "armed" must be exactly 1 */
    fresh();
    phy.synth_track_enabled = 0;
    phy.pwdet_armed = 2;
    fake_set_reg(REG_PD, 1u << 24);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_PD), 3);           /* 2 + step 6 */
    CHECK_EQ(phy.pwdet_armed, 1);               /* armed again */

    /* armed and finished: two reads of PD, PM, the eight results, no
     * step (error 0, fast start; target 75 is 300, not above 304, so
     * the temperature sensor is not consulted), PD again, armed flag
     * cleared */
    measuring(300);
    memset(phy.class_power, 75, sizeof(phy.class_power));
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(fake_count(), 1 + 2 + 1 + 8 + 1 + 2 + 1);
    check_read(1, REG_PD);
    check_read(2, REG_PD);
    check_read(3, REG_PM);
    check_read(4, REG_SD(0));
    check_read(11, REG_SD(7));
    check_read(12, REG_PD);
    CHECK_EQ(phy.track_meas_power, 300);
    CHECK_EQ(phy.track_err, 0);
    CHECK_EQ(phy.track_passes, 1);
    CHECK_EQ(phy.pwdet_armed, 0);
    CHECK_EQ(fake_count_op(OP_WRITE), 0);

    /* the pass counter stops at 20 */
    measuring(312);
    phy.track_passes = 19;
    cedar_tx_pwctrl_background(&phy, 0, 0);
    CHECK_EQ(phy.track_passes, 20);
    measuring(312);
    phy.track_passes = 20;
    cedar_tx_pwctrl_background(&phy, 0, 0);
    CHECK_EQ(phy.track_passes, 20);
}

/* Section 2.2.  Class i has target 60 + i, so the error names the
 * class: err = 320 + adj - 4 * (60 + i).  Every error is 8 or more,
 * so the fast start steps down and the temperature sensor is not
 * consulted; nothing is applied. */
static void test_rate_class(void)
{
    static const struct {
        uint8_t field;      /* PM[31:24] */
        uint8_t lr;         /* long range flag */
        uint8_t cls;
        int8_t adj;
    } t[] = {
        { 0x00, 0, 16, -8 }, { 0x1f, 0, 16, -8 },   /* rates 0, 7 */
        { 0x20, 0, 5, 0 }, { 0x24, 0, 3, 0 }, { 0x28, 0, 1, 0 },
        { 0x2c, 0, 0, 0 }, { 0x30, 0, 6, 0 }, { 0x34, 0, 4, 0 },
        { 0x38, 0, 2, 0 }, { 0x3c, 0, 0, 0 },       /* rates 8..15 */
        { 0x3f, 0, 0, 2 },                          /* rate 15, sub 3 */
        { 0x40, 0, 0, 0 }, { 0x43, 0, 8, 2 },       /* rate 16 */
        { 0x5c, 0, 7, 0 }, { 0x5f, 0, 15, 2 },      /* rate 23 */
        { 0x60, 0, 0, 0 }, { 0x7f, 0, 0, 0 },       /* rates 24, 31 */
        { 0xc0, 0, 0, 0 },                          /* bit 7 ignored */
        { 0x24, 1, 16, 0 }, { 0x2b, 1, 16, 2 },     /* long range 9, 10 */
        { 0x20, 1, 5, 0 }, { 0x2c, 1, 0, 0 },       /* not long-range */
        { 0x04, 1, 16, -8 }, { 0x64, 1, 0, 0 },     /* rates 1, 25 */
    };

    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        measuring(320);
        for (unsigned c = 0; c < 17; c++)
            phy.class_power[c] = (uint8_t)(60 + c);
        phy.long_range = t[i].lr;
        fake_set_reg(REG_PM, (uint32_t)t[i].field << 24);
        cedar_tx_pwctrl_background(&phy, 0, 0);
        CHECK_EQ(phy.track_meas_power, 320 + t[i].adj);
        CHECK_EQ(phy.track_err, 320 + t[i].adj - 4 * (60 + t[i].cls));
        CHECK_EQ(fake_count_op(OP_WRITE), 0);
    }
}

/* Section 2.3, fast start (fewer than 4 passes) */
static void test_fast_start(void)
{
    /* e = 8: -((8 + 2) >> 2) = -2, applied */
    measuring(320);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.track_err, 8);
    CHECK_EQ(phy.cal.track_power, -2);
    CHECK_EQ(phy.cal.track_power2, -2);
    CHECK_EQ(phy.track_last_step, -2);
    CHECK_EQ(phy.track_last_step_err, 8);
    CHECK_EQ(phy.cal.track_acc, 0);         /* not touched */
    CHECK_EQ(count_reads(REG_DG1), 0);
    CHECK_EQ(fake_count_op(OP_PRINTF), 0);

    /* not applied when the first argument is 0 in its low 8 bits */
    measuring(320);
    cedar_tx_pwctrl_background(&phy, 0x100, 0);
    CHECK_EQ(phy.track_err, 8);
    CHECK_EQ(phy.cal.track_power, 0);
    CHECK_EQ(phy.track_last_step, 0);
    CHECK_EQ(phy.track_passes, 1);
    CHECK_EQ(fake_count_op(OP_WRITE), 0);

    /* error clamped to 32: -((32 + 8) >> 2) = -10; the stored error
     * is not clamped */
    measuring(400);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.track_err, 88);
    CHECK_EQ(phy.cal.track_power, -10);

    /* e = -16: ignored; power 296 is not above 304 */
    measuring(296);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 0);
    CHECK_EQ(fake_count_op(OP_WRITE), 0);

    /* e = -17: -((-17 - (-5)) >> 2) = -(-12 >> 2) = 3 */
    measuring(295);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 3);
    /* e = -32 (clamped from -62): -((-32 + 8) >> 2) = 6 */
    measuring(250);
    phy.cal.track_power = 19;               /* still allowed */
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 25);
    CHECK_EQ(phy.cal.track_power2, 6);
    /* above the ceiling: no step up (D; power not above 304) */
    measuring(250);
    phy.cal.track_power = 20;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 20);
    CHECK_EQ(fake_count_op(OP_WRITE), 0);

    /* target 31 or less: not tracked, no step whatever the error */
    measuring(200);
    phy.class_power[0] = 31;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.track_err, 200 - 124);
    CHECK_EQ(phy.cal.track_power, 0);
}

/* Section 2.3, filtered (4 passes or more) */
static void test_filtered(void)
{
    /* err 8, accumulator 60: 8 + 60 - 3 = 65: step down, 1 left */
    measuring(320);
    phy.track_passes = 4;
    phy.cal.track_acc = 60;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_acc, 1);
    CHECK_EQ(phy.cal.track_power, -1);
    CHECK_EQ(phy.track_last_step, -1);

    /* untracked target: the filter is fed 0 and the accumulator
     * decays: 100 - 6 = 94, step down, 30 left */
    measuring(100);
    phy.track_passes = 4;
    phy.class_power[0] = 31;
    phy.cal.track_acc = 100;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_acc, 30);
    CHECK_EQ(phy.cal.track_power, -1);

    /* step up: err -8, accumulator -60: -8 - 60 + 4 = -64.  The last
     * step was not +1, so it is taken. */
    measuring(304);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_acc, 0);
    CHECK_EQ(phy.cal.track_power, 1);
    CHECK_EQ(phy.track_last_step, 1);
    CHECK_EQ(phy.track_last_step_err, -8);

    /* after a step up at the same error: withheld; the accumulator
     * has still been reduced */
    measuring(304);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;
    phy.track_last_step = 1;
    phy.track_last_step_err = -8;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_acc, 0);
    CHECK_EQ(phy.cal.track_power, 0);
    /* error higher than then by exactly 1: still withheld */
    measuring(304);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;
    phy.track_last_step = 1;
    phy.track_last_step_err = -9;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 0);
    /* by 2: taken */
    measuring(304);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;
    phy.track_last_step = 1;
    phy.track_last_step_err = -10;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 1);
    CHECK_EQ(phy.track_last_step_err, -8);

    /* clearly low (err -16 < -12): taken regardless.
     * -16 - 60 + 4 = -72: 8 below the threshold stay */
    measuring(296);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;
    phy.track_last_step = 1;
    phy.track_last_step_err = 0;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_acc, -8);
    CHECK_EQ(phy.cal.track_power, 1);
    /* err -12 is not "clearly low" */
    measuring(300);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;                /* -12 - 60 + 4 = -68 */
    phy.track_last_step = 1;
    phy.track_last_step_err = 0;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 0);

    /* correction above 19: no step up */
    measuring(296);
    phy.track_passes = 4;
    phy.cal.track_acc = -60;
    phy.cal.track_power = 20;
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, 20);
    CHECK_EQ(fake_count_op(OP_WRITE), 0);
}

/* Section 2.3 E: above 304 measured, the temperature decides */
static void test_temperature_step(void)
{
    /* from D: step up wanted (err -4, accumulator -64:
     * -4 - 64 + 4 = -64) but the correction is 20.  Reference code
     * 100, now 93: step(100, 93) = 1, t = -1 < 20: one step down. */
    measuring(308);
    phy.track_passes = 4;
    phy.cal.track_acc = -64;
    phy.cal.track_power = 20;
    phy.ref_temp_code = 100;
    fake_set_reg(REG_ADDR3, 93u << 22);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_ADDR3), 1);
    CHECK_EQ(phy.cal.track_power, 19);
    CHECK_EQ(phy.track_last_step, -1);
    CHECK_EQ(fake_reg(REG_TSENS), 1u << 24);

    /* same, sensor unchanged: t = 0, no step */
    measuring(308);
    phy.track_passes = 4;
    phy.cal.track_acc = -64;
    phy.cal.track_power = 20;
    phy.ref_temp_code = 100;
    fake_set_reg(REG_ADDR3, 100u << 22);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_ADDR3), 1);
    CHECK_EQ(phy.cal.track_power, 20);

    /* from C: no step wanted (fast start, err -4).  Now 79:
     * step = 3, t = -3; taken only while t is below the correction */
    measuring(308);
    phy.ref_temp_code = 100;
    fake_set_reg(REG_ADDR3, 79u << 22);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(phy.cal.track_power, -1);
    measuring(308);
    phy.cal.track_power = -3;
    phy.ref_temp_code = 100;
    fake_set_reg(REG_ADDR3, 79u << 22);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_ADDR3), 1);
    CHECK_EQ(phy.cal.track_power, -3);

    /* e = 3 gives a fast-start step of 0, which also asks the sensor */
    measuring(315);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_ADDR3), 1);
    CHECK_EQ(phy.cal.track_power, 0);

    /* 304 itself is not "above": the sensor is left alone */
    measuring(304);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_ADDR3), 0);

    /* a step down from the filter is kept, sensor not consulted */
    measuring(320);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    CHECK_EQ(count_reads(REG_ADDR3), 0);
}

/* Sections 2.4 and 2.5: the diagnostic lines.  The wording is ours;
 * the values and their order are the spec's. */
static void test_print(void)
{
    /* no step: one line, one extra read of DG1.  DG1[15:8] = 0xf6 is
     * -10, printed negated. */
    measuring(312);
    fake_set_reg(REG_DG1, 0x1234f678);
    cedar_tx_pwctrl_background(&phy, 1, 1);
    CHECK_EQ(count_reads(REG_DG1), 1);
    CHECK_EQ(fake_count_op(OP_PRINTF), 1);
    CHECK_EQ(strcmp(fake_last_print(),
                    "pwctrl: target 78, measured 312, error 0, step 0, "
                    "acc 0, corr 0, atten 0, pa 5f, bb 120, code 64, "
                    "rate 16, chan 1, dig 10\n"), 0);

    /* only the low 8 bits of the second argument count */
    measuring(312);
    cedar_tx_pwctrl_background(&phy, 1, 0x100);
    CHECK_EQ(count_reads(REG_DG1), 0);
    CHECK_EQ(fake_count_op(OP_PRINTF), 0);

    /* a long-range rate prints its code as 0 */
    measuring(312);
    phy.long_range = 1;
    phy.cal.track_atten = -7;
    fake_set_reg(REG_PM, 0x26u << 24);
    cedar_tx_pwctrl_background(&phy, 0, 1);
    CHECK_EQ(strcmp(fake_last_print(),
                    "pwctrl: target 78, measured 312, error 0, step 0, "
                    "acc 0, corr 0, atten -7, pa 5f, bb 120, code 0, "
                    "rate 9, chan 1, dig 0\n"), 0);

    /* a step applied: a second line with the new correction */
    measuring(320);
    cedar_tx_pwctrl_background(&phy, 1, 1);
    CHECK_EQ(fake_count_op(OP_PRINTF), 2);
    CHECK_EQ(strcmp(fake_last_print(),
                    "pwctrl: corr -2, pa 5f, bb 120, atten 0\n"), 0);
    /* a step chosen but not applied: one line */
    measuring(320);
    cedar_tx_pwctrl_background(&phy, 0, 1);
    CHECK_EQ(fake_count_op(OP_PRINTF), 1);
}

/* State exchange; copy-back rule of spec/state.md */
static void test_hybrid_tracking(void)
{
    uint8_t cal[196], ref[196];
    uint8_t en = 1, off[2] = { 261 & 0xff, 261 >> 8 }, armed = 1;
    uint8_t last = 0x9c, last_err[2] = { 0x34, 0x12 }, err[2] = { 1, 2 };
    uint8_t passes = 2, power[2] = { 3, 4 }, temp = 100, skip = 0;
    uint8_t tp[17];
    struct cedar_orig_map map;

    memset(&map, 0, sizeof(map));
    for (size_t i = 0; i < sizeof(cal); i++)
        cal[i] = (uint8_t)(0x40 + i);
    cal[81] = 1;
    cal[180] = 0x10; cal[181] = 0;                  /* accumulator 16 */
    cal[182] = 0; cal[183] = 0;
    cal[184] = 5;                                   /* correction */
    cal[185] = 0xfe;                                /* second total -2 */
    memcpy(ref, cal, sizeof(cal));
    memset(tp, 78, sizeof(tp));
    map.cal_block = cal;
    map.synth_track_enabled = &en;
    map.pwdet_offset = off;
    map.pwdet_armed = &armed;
    map.track_last_step = &last;
    map.track_last_step_err = last_err;
    map.track_err = err;
    map.track_passes = &passes;
    map.track_meas_power = power;
    map.ref_temp_code = &temp;
    map.skip_power_detect = &skip;
    map.class_power = tp;

    fresh();
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.synth_track_enabled, 1);
    CHECK_EQ(phy.pwdet_offset, 261);
    CHECK_EQ(phy.pwdet_armed, 1);
    CHECK_EQ(phy.track_last_step, -100);
    CHECK_EQ(phy.track_last_step_err, 0x1234);
    CHECK_EQ(phy.track_err, 0x0201);
    CHECK_EQ(phy.track_passes, 2);
    CHECK_EQ(phy.track_meas_power, 0x0403);
    CHECK_EQ(phy.ref_temp_code, 100);
    CHECK_EQ(phy.cal.track_acc, 16);
    CHECK_EQ(phy.cal.track_power, 5);
    CHECK_EQ(phy.cal.track_power2, -2);
    /* nothing run: everything goes back untouched, by any export */
    cedar_hybrid_export(&phy, &map);
    cedar_hybrid_export_runtime(&phy, &map);
    cedar_hybrid_export_tracking(&phy, &map);
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(last, 0x9c);
    CHECK_EQ(last_err[1], 0x12);

    /* one measuring call: power 320, error 8, fast start, step -2 */
    fresh();
    set_detector();
    fake_set_reg(REG_PM, 0x40u << 24);
    fake_set_reg(REG_BBSEL, 1u << 29);      /* no capacitor tracking */
    cedar_hybrid_import(&phy, &map);
    cedar_tx_pwctrl_background(&phy, 1, 0);
    /* the other exports leave the loop's state alone */
    cedar_hybrid_export(&phy, &map);
    cedar_hybrid_export_runtime(&phy, &map);
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(passes, 2);
    cedar_hybrid_export_tracking(&phy, &map);
    ref[184] = 3;
    ref[185] = 0xfc;
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(armed, 0);
    CHECK_EQ(last, 0xfe);
    CHECK_EQ(last_err[0], 8);
    CHECK_EQ(last_err[1], 0);
    CHECK_EQ(err[0], 8);
    CHECK_EQ(passes, 3);
    CHECK_EQ(power[0], 320 & 0xff);
    CHECK_EQ(power[1], 320 >> 8);
    CHECK_EQ(en, 1);
    CHECK_EQ(temp, 100);
}

int main(void)
{
    test_linear_to_db();
    test_filter();
    test_sar_dout();
    test_temperature();
    test_arm();
    test_cap_track();
    test_entry();
    test_rate_class();
    test_fast_start();
    test_filtered();
    test_temperature_step();
    test_print();
    test_hybrid_tracking();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
