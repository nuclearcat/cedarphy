/*
 * Host tests of the run-time entry points against the fake HAL.
 *
 * Every expected value here is derived by hand from spec/runtime.md;
 * the section is named beside each test.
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

#define REG_NF    0x3ff5c018u
#define REG_NFM   0x3ff5c050u
#define REG_NGATE 0x3ff5d044u
#define REG_NARM  0x3ff5d050u
#define REG_WDR   0x3ff5d03cu
#define REG_WDI   0x3ff5d040u
#define REG_ANT   0x3ff5c11cu
#define REG_ANT_A 0x3ff45104u
#define REG_ANT_B 0x3ff45108u
#define REG_ANT_C 0x3ff4510cu
#define REG_ANT_D 0x3ff45110u
#define REG_BTHOP 0x3ff51040u
#define REG_BBSEL 0x3ff5d008u
#define REG_FSW   0x3ff4e0c4u
#define REG_FST   0x3ff4e168u
#define REG_AGC_E 0x3ff5c07cu
#define REG_AGC_D 0x3ff5c080u
#define REG_TXDLY 0x3ff450d0u
#define REG_LR_A  0x3ff5c860u
#define REG_LR_B  0x3ff5c87cu
#define REG_AGC_A 0x3ff5c01cu
#define REG_SNS_A 0x3ff5c010u
#define REG_SNS_B 0x3ff5c014u
#define REG_SNS_C 0x3ff5c0ccu
#define REG_SNS_D 0x3ff5c044u
#define REG_SNS_E 0x3ff5c124u
#define REG_TIMER 0x60033c00u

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

/* Calls i and i + 1 are one field update of addr leaving value. */
static void check_update(size_t i, uint32_t addr, uint32_t value)
{
    check_read(i, addr);
    check_write(i + 1, addr, value);
}

/* Section 1.1 */
static void test_read_noisefloor(void)
{
    fresh();
    fake_set_reg(REG_NF, (640u << 5) | 0x1fu | 0xffff8000u);
    CHECK_EQ(cedar_read_hw_noisefloor(&phy), -384);
    CHECK_EQ(fake_count(), 1);
    check_read(0, REG_NF);

    fake_reset();
    CHECK_EQ(cedar_read_hw_noisefloor(&phy), -1024);
    fake_set_reg(REG_NF, 0x3ffu << 5);
    CHECK_EQ(cedar_read_hw_noisefloor(&phy), -1);
}

/* One noise check with the given previous estimate, noise floor and
 * raw reading. */
static void noise_step(int est, int nf, unsigned raw, int update)
{
    fake_reset();
    phy.cal.noise_est = (int16_t)est;
    phy.cal.rx_noise = (int16_t)nf;
    fake_set_reg(REG_NFM, raw | 0xfffffc00u);
    cedar_noise_check_loop(&phy, 0, update);
}

/* Section 1.2 */
static void test_noise_check(void)
{
    /* Cleared state, reading 640 (-384): the trace of steps 1 to 5,
     * step 8 last row (0 - 12), step 9 (-12 < 0 - 4), the setter with
     * -12 clamped to -352 (field 672), step 11. */
    fresh();
    fake_set_reg(REG_NGATE, 0xffffffff);
    fake_set_reg(REG_NFM, 640);
    cedar_noise_check_loop(&phy, 1, 1);
    CHECK_EQ(fake_count(), 15);
    check_update(0, REG_NGATE, 0xfffffffe);
    check_update(2, REG_NARM, 1);
    check_update(4, REG_NF, 1u << 27);
    check_update(6, REG_NF, 0);
    check_read(8, REG_NFM);
    check_update(9, REG_NF, 672u << 5);
    check_update(11, REG_NF, (672u << 5) | (1u << 4));
    check_update(13, REG_NGATE, 0xffffffff);
    CHECK_EQ(phy.last_noise_meas, -384);
    CHECK_EQ(phy.cal.noise_est, -12);
    CHECK_EQ(phy.cal.rx_noise, -12);

    /* Row 1: p = -390 < m = -380: floor((-1170 - 380 + 1) / 4) =
     * floor(-387.25) = -388.  Within 4 of nf = -388: no setter. */
    noise_step(-390, -388, 644, 1);
    CHECK_EQ(phy.cal.noise_est, -388);
    CHECK_EQ(phy.cal.rx_noise, -388);
    CHECK_EQ(fake_count(), 11);
    check_update(9, REG_NGATE, 1);

    /* Row 3: p = -380, m = -390 >= p - 16: floor((-1170 - 380 + 1) / 4)
     * = -388.  -388 < nf - 4 = -384: nf stored; update 0: no setter. */
    noise_step(-380, -380, 634, 0);
    CHECK_EQ(phy.cal.noise_est, -388);
    CHECK_EQ(phy.cal.rx_noise, -388);
    CHECK_EQ(fake_count(), 11);
    /* only the low 8 bits of update count */
    noise_step(-380, -380, 634, 0x100);
    CHECK_EQ(phy.cal.rx_noise, -388);
    CHECK_EQ(fake_count(), 11);
    noise_step(-380, -380, 634, 0x101);
    CHECK_EQ(fake_count(), 15);

    /* Row 3 at its edge (m = p - 16) and row 4 just past it. */
    noise_step(-370, -370, 638, 0);     /* m = -386: (-1158-370+1)/4 */
    CHECK_EQ(phy.cal.noise_est, -382);  /* floor(-381.75) */
    noise_step(-370, -370, 637, 0);     /* m = -387 < p - 16 */
    CHECK_EQ(phy.cal.noise_est, -382);  /* p - 12 */

    /* Row 2: equal; nf + 4 = -386 < -384: nf follows, setter runs. */
    noise_step(-384, -390, 640, 1);
    CHECK_EQ(phy.cal.noise_est, -384);
    CHECK_EQ(phy.cal.rx_noise, -384);
    CHECK_EQ(fake_count(), 15);
    /* exactly 4 apart on either side: nothing */
    noise_step(-384, -388, 640, 1);
    CHECK_EQ(phy.cal.rx_noise, -388);
    CHECK_EQ(fake_count(), 11);
    noise_step(-384, -380, 640, 1);
    CHECK_EQ(phy.cal.rx_noise, -380);
    CHECK_EQ(fake_count(), 11);

    /* Step 6: 620 and 684 are dropped, 621 and 683 accepted and
     * clamped to -392 and -352 (equal to the estimate here). */
    noise_step(-384, -384, 620, 1);
    CHECK_EQ(phy.last_noise_meas, -404);
    CHECK_EQ(phy.cal.noise_est, -384);
    CHECK_EQ(fake_count(), 11);
    noise_step(-384, -384, 684, 1);
    CHECK_EQ(phy.last_noise_meas, -340);
    CHECK_EQ(phy.cal.noise_est, -384);
    noise_step(-392, -392, 621, 1);
    CHECK_EQ(phy.last_noise_meas, -403);
    CHECK_EQ(phy.cal.noise_est, -392);
    noise_step(-353, -353, 683, 1);     /* m = -352: (-1059-352+1)/4 */
    CHECK_EQ(phy.cal.noise_est, -353);  /* floor(-352.5) */

    /* Step 9, alternate mapping: no hysteresis; est < -383 is taken
     * as it is, otherwise (est - 384) / 2 truncating toward zero. */
    phy.alt_noise_mapping = 1;
    noise_step(-384, -384, 640, 1);
    CHECK_EQ(phy.cal.rx_noise, -384);
    CHECK_EQ(fake_count(), 15);
    noise_step(-380, 0, 644, 1);
    CHECK_EQ(phy.cal.rx_noise, -382);
    noise_step(-381, 0, 643, 0);
    CHECK_EQ(phy.cal.rx_noise, -382);   /* -765 / 2 */
    CHECK_EQ(fake_count(), 11);
    noise_step(-383, 0, 641, 0);
    CHECK_EQ(phy.cal.rx_noise, -383);   /* -767 / 2 */
    phy.alt_noise_mapping = 0;
}

/* Section 2 */
static void test_watchdog(void)
{
    fresh();
    cedar_bb_wdt_int_enable(&phy, 1);
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_WDI, 1u << 30);
    cedar_bb_wdt_int_enable(&phy, 3);
    CHECK_EQ(fake_reg(REG_WDI), 1u << 30);

    fake_reset();
    fake_set_reg(REG_WDI, 0xffffffff);
    cedar_bb_wdt_int_enable(&phy, 2);       /* bit 0 only */
    check_update(0, REG_WDI, 0xbfffffff);

    fake_reset();
    cedar_bb_wdt_timeout_clear(&phy);
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_WDI, 1u << 29);
}

/* Section 3 */
static void test_antenna(void)
{
    fresh();
    cedar_ant_dft_cfg(&phy, true);
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_ANT, 1u << 11);
    fake_reset();
    fake_set_reg(REG_ANT, 0xffffffff);
    cedar_ant_dft_cfg(&phy, false);
    check_update(0, REG_ANT, 0xfffff7ff);

    fake_reset();
    cedar_ant_tx_cfg(&phy, 0xf5);           /* low nibble only */
    CHECK_EQ(fake_count(), 8);
    check_update(0, REG_ANT_A, 0x00000500);
    check_update(2, REG_ANT_A, 0x00050500);
    check_update(4, REG_ANT_B, 0x05000000);
    check_update(6, REG_ANT_C, 0x00000005);

    fake_reset();
    cedar_ant_rx_cfg(&phy, true, 0x13, 0x2c);
    CHECK_EQ(fake_count(), 20);
    check_update(0, REG_ANT, 0x2);
    check_update(2, REG_ANT_A, 0x03000000);
    check_update(4, REG_ANT_B, 0x00000003);
    check_update(6, REG_ANT_B, 0x00000c03);
    check_update(8, REG_ANT_B, 0x000c0c03);
    check_update(10, REG_ANT, 0xa);
    check_update(12, REG_ANT_C, 0x00000300);
    check_update(14, REG_ANT_C, 0x00030300);
    check_update(16, REG_ANT_C, 0x0c030300);
    check_update(18, REG_ANT_D, 0x0000000c);

    fake_reset();
    fake_set_reg(REG_ANT, 0xffffffff);
    cedar_ant_rx_cfg(&phy, false, 0, 0);
    CHECK_EQ(fake_reg(REG_ANT), 0xfffffff5);
}

/* Section 4.1 */
static void test_force_wifi_chan(void)
{
    uint32_t key;

    /* Bluetooth not in charge: steps 1 to 7 and 10. */
    fresh();
    fake_set_reg(REG_BTHOP, 1);
    cedar_phy_force_wifi_chan(&phy);
    CHECK_EQ(fake_count(), 16);
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    check_update(1, REG_WDR, 1u << 30);
    check_update(3, REG_WDI, 1u << 31);
    check_update(5, REG_BTHOP, 0);
    CHECK_EQ(fake_at(7)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(7)->a[0], REG_TIMER);
    check_read(8, REG_BBSEL);
    check_read(9, REG_FST);                 /* "off" */
    check_update(10, REG_FSW, 1u << 25);
    check_update(12, REG_FSW, 1u << 25);
    CHECK_EQ(fake_at(14)->op, OP_DELAY);
    CHECK_EQ(fake_at(14)->a[0], 2);
    CHECK_EQ(fake_at(15)->op, OP_CRIT_EXIT);
    CHECK_EQ(phy.hold_wifi_channel, 1);
    CHECK_EQ(phy.keep_hw_switch_off, 1);

    /* Bluetooth keeps the radio; the counter advances 60 per read:
     * differences 60 (not above 100) and 120, so two reads of BBSEL
     * and three of the counter, then "off" and the sequence by hand.
     * The fake shows bit 31 as soon as bit 8 is set, so the wait is a
     * single read. */
    fresh();
    fake_set_reg(REG_BBSEL, 1u << 29);
    fake_set_timer(0xffffffd0u, 60);        /* and across the wrap */
    cedar_phy_force_wifi_chan(&phy);
    CHECK_EQ(fake_count(), 28);
    CHECK_EQ(fake_at(7)->op, OP_READ_RAW);
    check_read(8, REG_BBSEL);
    CHECK_EQ(fake_at(9)->op, OP_READ_RAW);
    check_read(10, REG_BBSEL);
    CHECK_EQ(fake_at(11)->op, OP_READ_RAW);
    check_read(12, REG_FST);
    CHECK_EQ(fake_at(17)->op, OP_DELAY);
    check_update(18, REG_FSW, 1u << 25);
    check_update(20, REG_FSW, (1u << 25) | (2u << 27));
    check_update(22, REG_FSW, (1u << 25) | (2u << 27) | (1u << 8));
    check_read(24, REG_FSW);
    check_read(25, REG_FSW);
    CHECK_EQ(fake_at(26)->op, OP_WRITE);
    CHECK_EQ(fake_at(26)->a[1] & 0x1a000100u, (1u << 25) | (2u << 27));
    CHECK_EQ(fake_count_op(OP_DELAY), 1);   /* none in step 9 */
    key = fake_at(0)->op == OP_CRIT_ENTER ? 0xc0de0001u : 0;
    CHECK_EQ(fake_at(27)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(27)->a[0], key);

    /* exactly 100 is not a timeout: 50, 100, 150 */
    fresh();
    fake_set_reg(REG_BBSEL, 1u << 29);
    fake_set_timer(7, 50);
    cedar_phy_force_wifi_chan(&phy);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 4);
    CHECK_EQ(fake_count(), 30);

    /* step 9.4, second exit: bit 31 never shows but bit 8 reads 0
     * (hardware cleared the request): cannot be shown with the fake,
     * which keeps bit 8; a late "done" costs two reads per pass. */
    fresh();
    fake_set_reg(REG_BBSEL, 1u << 29);
    fake_set_timer(0, 200);
    fake_set_fsw_done_after(3);
    cedar_phy_force_wifi_chan(&phy);
    /* 7 + (raw, BBSEL, raw) + off 6 + 6 + wait 3 + 2 + exit */
    CHECK_EQ(fake_count(), 28);

    /* timed out during a software retune: step 9 is skipped */
    fresh();
    fake_set_reg(REG_BBSEL, 1u << 29);
    fake_set_timer(0, 60);
    phy.sw_retune_active = 1;
    cedar_phy_force_wifi_chan(&phy);
    CHECK_EQ(fake_count(), 19);
    CHECK_EQ(fake_reg(REG_FSW), 1u << 25);
    CHECK_EQ(fake_at(18)->op, OP_CRIT_EXIT);
}

/* Section 4.2 */
static void test_unforce_wifi_chan(void)
{
    fresh();
    phy.hold_wifi_channel = 1;
    phy.keep_hw_switch_off = 1;
    fake_set_reg(REG_FSW, (1u << 25) | (2u << 27));
    fake_set_reg(REG_WDR, 0xffffffff);
    fake_set_reg(REG_WDI, 0xffffffff);
    cedar_phy_unforce_wifi_chan(&phy);
    CHECK_EQ(fake_count(), 15);
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    check_update(1, REG_WDR, 0xbfffffff);
    check_update(3, REG_WDI, 0x7fffffff);
    check_read(5, REG_FST);
    check_update(6, REG_FSW, 1u << 25);
    check_update(8, REG_FSW, 0);
    check_update(10, REG_AGC_E, 0x009c0000);
    check_update(12, REG_BTHOP, 1);
    CHECK_EQ(fake_at(14)->op, OP_CRIT_EXIT);
    CHECK_EQ(phy.hold_wifi_channel, 0);
    CHECK_EQ(phy.keep_hw_switch_off, 0);

    /* a switch in flight but a software request pending: FST, then
     * FSW bit 8 */
    fresh();
    fake_set_reg(REG_FST, 1u << 31);
    fake_set_reg(REG_FSW, 1u << 8);
    cedar_phy_unforce_wifi_chan(&phy);
    CHECK_EQ(fake_count(), 16);
    check_read(5, REG_FST);
    check_read(6, REG_FSW);
    check_read(7, REG_FSW);

    /* during a software retune the mode is left alone */
    fresh();
    phy.sw_retune_active = 1;
    fake_set_reg(REG_FSW, (1u << 25) | (2u << 27));
    cedar_phy_unforce_wifi_chan(&phy);
    CHECK_EQ(fake_count(), 12);
    CHECK_EQ(fake_reg(REG_FSW), 2u << 27);
    CHECK_EQ(fake_reg(REG_BTHOP), 1);
}

/* Section 5 */
static void test_fetx_delay(void)
{
    fresh();
    CHECK_EQ(cedar_phy_get_fetx_delay(&phy), 40);
    CHECK_EQ(fake_count(), 1);
    check_read(0, REG_TXDLY);
    fake_set_reg(REG_TXDLY, 1u << 30);
    CHECK_EQ(cedar_phy_get_fetx_delay(&phy), 0);
    fake_set_reg(REG_TXDLY, ~(1u << 30));
    CHECK_EQ(cedar_phy_get_fetx_delay(&phy), 40);
}

/* Section 6 */
static void test_disable_low_rate(void)
{
    /* Cleared state: three updates, then eight plain writes of 0. */
    fresh();
    phy.long_range = 1;
    fake_set_reg(REG_LR_A, 0xffffffff);
    fake_set_reg(REG_LR_B, 0xffffffff);
    cedar_phy_disable_low_rate(&phy);
    CHECK_EQ(phy.long_range, 0);
    CHECK_EQ(fake_count(), 14);
    check_update(0, REG_LR_A, 0xfffffbff);
    check_update(2, REG_LR_A, 0xfffff3ff);
    check_update(4, REG_LR_B, 0xfffff7ff);
    for (size_t i = 6; i < 14; i++) {
        CHECK_EQ(fake_at(i)->op, OP_WRITE);
        CHECK_EQ(fake_at(i)->a[1], 0);
    }
}

/* Section 7 */
static void test_options(void)
{
    fresh();
    fake_set_reg(REG_AGC_D, 0xffffffff);
    cedar_phy_wifi_enable_set(&phy, 1);
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_AGC_D, 0xffffff3f);
    cedar_phy_wifi_enable_set(&phy, 0);
    CHECK_EQ(fake_reg(REG_AGC_D), 0xffffffff);
    fake_set_reg(REG_AGC_D, 0x40);
    cedar_phy_wifi_enable_set(&phy, 0x80);  /* any non-zero value */
    CHECK_EQ(fake_reg(REG_AGC_D), 0);
    cedar_phy_wifi_enable_set(&phy, 0);
    CHECK_EQ(fake_reg(REG_AGC_D), 0xc0);

    fake_reset();
    cedar_phy_init_param_set(&phy, 3);
    CHECK_EQ(phy.init_option, 1);
    cedar_phy_init_param_set(&phy, 2);
    CHECK_EQ(phy.init_option, 0);
    CHECK_EQ(fake_count(), 0);
}

/* Section 8 */
static void test_version(void)
{
    const char *s;

    fresh();
    CHECK_EQ(cedar_phy_get_rf_cal_version(&phy), 4863);
    memset(phy.version_str, 'x', sizeof(phy.version_str));
    s = cedar_get_phy_version_str(&phy);
    CHECK_EQ(s == phy.version_str, 1);
    CHECK_EQ(strlen(s), 33);
    CHECK_EQ(strcmp(s, "4863,a3a4459,Oct 28 2025,14:30:06"), 0);
    CHECK_EQ(fake_count(), 0);
}

/* Section 9.  Fake entry 99 with backoff 0 copies the calibrated
 * targets. */
static void test_most_tpw(void)
{
    static const uint8_t targets[6] = { 78, 72, 66, 60, 56, 52 };
    static const uint8_t high[6] = { 250, 240, 230, 220, 210, 200 };

    fresh();
    memcpy(phy.cal.level_target, targets, 6);
    phy.cal.cal_pa_code = 0x5f;
    phy.cal.channel = 1;
    phy.board.target_power[0] = 77;
    phy.effective_max_power = 10;

    /* 9.2: flag not exactly 1: the board's first target */
    CHECK_EQ(cedar_phy_get_most_tpw(&phy), 77);
    phy.limit_changed = 2;
    CHECK_EQ(cedar_phy_get_most_tpw(&phy), 77);
    phy.limit_changed = 1;
    CHECK_EQ(cedar_phy_get_most_tpw(&phy), 10);
    CHECK_EQ(fake_count(), 0);

    /* 9.1: 62 lies between T[2] = 66 and T[3] = 60 */
    phy.limit_changed = 0;
    cedar_phy_set_most_tpw(&phy, 62);
    CHECK_EQ(phy.max_power, 62);
    CHECK_EQ(phy.floor_level, 3);
    CHECK_EQ(phy.limit_changed, 1);
    CHECK_EQ(cedar_phy_get_most_tpw(&phy), 60);

    /* 9.1, 8-bit difference: T[5] = 200, Pmax = -100 gives 300, taken
     * as 44: PA low nibble 5, effective maximum 200 - 44 = 156, which
     * a signed byte shows as -100. */
    fresh();
    memcpy(phy.cal.level_target, high, 6);
    phy.cal.cal_pa_code = 0x5f;
    phy.cal.channel = 1;
    cedar_phy_set_most_tpw(&phy, -100);
    CHECK_EQ(phy.tracking_disabled, 1);
    CHECK_EQ(phy.cur_pa_code & 0x0f, 5);
    CHECK_EQ((uint8_t)phy.effective_max_power, 156);
    CHECK_EQ(cedar_phy_get_most_tpw(&phy), -100);
}

/* Section 10.  Noise floor field 640 is n = -384, h = -383 / 2 = -191. */
static void test_rx_sense(void)
{
    /* s = 0: every default */
    fresh();
    fake_set_reg(REG_NF, 640u << 5);
    phy.cca_correction = 5;
    cedar_set_rx_sense(&phy, 0);
    CHECK_EQ(phy.cca_correction, 0);
    CHECK_EQ(fake_count(), 17);
    check_read(0, REG_NF);
    check_update(1, REG_AGC_A, 18u << 16);
    check_update(3, REG_SNS_A, 12u << 23);
    check_update(5, REG_SNS_B, 2u << 23);
    check_update(7, REG_SNS_C, 680);
    check_update(9, REG_SNS_C, 680 | (654u << 10));
    check_update(11, REG_SNS_C, 680 | (654u << 10) | (680u << 20));
    check_update(13, REG_SNS_D, 254);
    check_update(15, REG_SNS_E, 32u << 16);

    /* s = -70: t = -140 + 191 = 51, u = -280 + 1024 = 744: all
     * computed.  The argument's upper bits are ignored. */
    fresh();
    fake_set_reg(REG_NF, 640u << 5);
    cedar_set_rx_sense(&phy, 0x1ba);
    CHECK_EQ(phy.cca_correction, -70);
    CHECK_EQ(fake_reg(REG_AGC_A), 51u << 16);
    CHECK_EQ(fake_reg(REG_SNS_A), 51u << 23);
    CHECK_EQ(fake_reg(REG_SNS_B), 51u << 23);
    CHECK_EQ(fake_reg(REG_SNS_C), 744 | (744u << 10) | (744u << 20));
    CHECK_EQ(fake_reg(REG_SNS_D), 51);
    CHECK_EQ(fake_reg(REG_SNS_E), 51u << 16);

    /* s = -90: t = 11, u = 664: only updates 3, 5 and 7 leave their
     * defaults */
    fresh();
    fake_set_reg(REG_NF, 640u << 5);
    cedar_set_rx_sense(&phy, -90);
    CHECK_EQ(fake_reg(REG_AGC_A), 18u << 16);
    CHECK_EQ(fake_reg(REG_SNS_A), 12u << 23);
    CHECK_EQ(fake_reg(REG_SNS_B), 11u << 23);
    CHECK_EQ(fake_reg(REG_SNS_C), 680 | (664u << 10) | (680u << 20));
    CHECK_EQ(fake_reg(REG_SNS_D), 11);
    CHECK_EQ(fake_reg(REG_SNS_E), 32u << 16);

    /* rounding of h: field 642 is n = -382, h = -381 / 2 = -190, so
     * t = 10 */
    fresh();
    fake_set_reg(REG_NF, 642u << 5);
    cedar_set_rx_sense(&phy, -90);
    CHECK_EQ(fake_reg(REG_SNS_D), 10);

    /* update 7 around its condition, with s = -128: field 514 is
     * n = -510, h = -509 / 2 = -254, t = -2: the default, 254.  Field
     * 513 is n = -511, h = -255, t = -1: stored as 255. */
    fresh();
    fake_set_reg(REG_NF, 514u << 5);
    cedar_set_rx_sense(&phy, -128);
    CHECK_EQ(fake_reg(REG_SNS_D), 254);
    fresh();
    fake_set_reg(REG_NF, 513u << 5);
    cedar_set_rx_sense(&phy, -128);
    CHECK_EQ(fake_reg(REG_SNS_D), 255);
    CHECK_EQ(fake_reg(REG_SNS_B), 2u << 23);
    CHECK_EQ(fake_reg(REG_SNS_C), 680 | (654u << 10) | (680u << 20));

    /* wrap of the 8-bit fields: s = -40, n = -427 (field 597):
     * h = -213, t = 133 */
    fresh();
    fake_set_reg(REG_NF, 597u << 5);
    cedar_set_rx_sense(&phy, -40);
    CHECK_EQ(fake_reg(REG_SNS_D), 133);
    CHECK_EQ(fake_reg(REG_SNS_A), 133u << 23);

    /* spec/channel_change.md 7.1 step 4: the noise floor setter runs
     * the procedure with the stored request, after its own two
     * updates; the noise floor it reads is the one just written. */
    fresh();
    phy.cca_correction = -70;
    cedar_rom33_set_noise_floor(&phy, -384);
    CHECK_EQ(fake_count(), 21);
    check_read(4, REG_NF);
    CHECK_EQ(fake_reg(REG_SNS_D), 51);
    CHECK_EQ(phy.cca_correction, -70);
    fresh();
    cedar_rom33_set_noise_floor(&phy, -384);
    CHECK_EQ(fake_count(), 4);
}

/* State exchange for the new items; copy-back rule of spec/state.md */
static void test_hybrid_runtime(void)
{
    uint8_t cal[196], ref[196];
    uint8_t opt = 0x9c, meas[2] = { 0x34, 0x12 }, alt = 0x9c;
    uint8_t lr = 0x9c, keep = 0x9c, hold = 0x9c, cca = 0xba;
    uint8_t ver[40];
    struct cedar_orig_map map;

    memset(&map, 0, sizeof(map));
    for (size_t i = 0; i < sizeof(cal); i++)
        cal[i] = (uint8_t)(0x40 + i);
    cal[78] = 0x80; cal[79] = 0xfe;                 /* nf = -384 */
    cal[178] = 0x7a; cal[179] = 0xfe;               /* est = -390 */
    memcpy(ref, cal, sizeof(cal));
    memset(ver, 'v', sizeof(ver));
    map.cal_block = cal;
    map.init_option = &opt;
    map.last_noise_meas = meas;
    map.alt_noise_mapping = &alt;
    map.long_range = &lr;
    map.keep_hw_switch_off = &keep;
    map.hold_wifi_channel = &hold;
    map.cca_correction = &cca;
    map.version_str = ver;

    /* nothing run: everything goes back untouched */
    fresh();
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.cal.rx_noise, -384);
    CHECK_EQ(phy.cal.noise_est, -390);
    CHECK_EQ(phy.last_noise_meas, 0x1234);
    CHECK_EQ(phy.cca_correction, -70);
    cedar_hybrid_export(&phy, &map);
    cedar_hybrid_export_runtime(&phy, &map);
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(opt, 0x9c);
    CHECK_EQ(alt, 0x9c);
    CHECK_EQ(lr, 0x9c);
    CHECK_EQ(keep, 0x9c);
    CHECK_EQ(hold, 0x9c);
    CHECK_EQ(meas[1], 0x12);
    CHECK_EQ(ver[0], 'v');
    CHECK_EQ(ver[39], 'v');

    /* each entry point's writes come back; flags as 1 or 0.  The
     * alternate mapping is on (flag non-zero): est = -390 with a
     * reading of -390 stays and becomes the noise floor. */
    fresh();
    cedar_hybrid_import(&phy, &map);
    fake_set_reg(REG_NFM, 634);
    cedar_noise_check_loop(&phy, 1, 0);
    cedar_phy_init_param_set(&phy, 1);
    cedar_phy_disable_low_rate(&phy);
    cedar_phy_force_wifi_chan(&phy);
    cedar_set_rx_sense(&phy, -60);
    (void)cedar_get_phy_version_str(&phy);
    /* the channel-change export leaves these items alone */
    cedar_hybrid_export(&phy, &map);
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(opt, 0x9c);
    CHECK_EQ(keep, 0x9c);
    CHECK_EQ(cca, 0xba);
    cedar_hybrid_export_runtime(&phy, &map);
    ref[78] = 0x7a;
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(opt, 1);
    CHECK_EQ(alt, 0x9c);
    CHECK_EQ(lr, 0);
    CHECK_EQ(keep, 1);
    CHECK_EQ(hold, 1);
    CHECK_EQ(cca, 0xc4);
    CHECK_EQ(meas[0], 0x7a);
    CHECK_EQ(meas[1], 0xfe);
    CHECK_EQ(strcmp((const char *)ver, "4863,a3a4459,Oct 28 2025,14:30:06"),
             0);

    fresh();
    cedar_hybrid_import(&phy, &map);
    cedar_phy_unforce_wifi_chan(&phy);
    cedar_hybrid_export_runtime(&phy, &map);
    CHECK_EQ(keep, 0);
    CHECK_EQ(hold, 0);
}

int main(void)
{
    test_read_noisefloor();
    test_noise_check();
    test_watchdog();
    test_antenna();
    test_force_wifi_chan();
    test_unforce_wifi_chan();
    test_fetx_delay();
    test_disable_low_rate();
    test_options();
    test_version();
    test_most_tpw();
    test_rx_sense();
    test_hybrid_runtime();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
