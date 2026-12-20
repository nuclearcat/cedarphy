/*
 * Host test of the whole init sequence with every calibration this
 * code has running in it (the default build), against the radio model:
 * a first boot without stored data, then boots from what it stored,
 * in each calibration mode.  No calibration goes to a hook.
 */
#include <stdio.h>
#include <string.h>

#include "cedar_phy.h"
#include "cedar_hooks.h"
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

#define REG_DCC     0x3ff4e04cu
#define REG_BKO     0x3ff460f8u
#define REG_MWR     0x3ff4e148u
#define REG_EST     0x3ff4607cu
#define SAVED       1036

#define FLAGS_FULL  0x00dfff38u  /* after a calibrating init */

static struct cedar_phy phy;
static uint8_t init_data[128];
static uint8_t cal_data[1904];
static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };
/* The RF gain settings of the two RX gain tables as init uses them. */
static const uint8_t wifi_rf[9] = {
    0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x48, 0x50
};
static const uint8_t bt_rf[9] = {
    0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x50, 0x54
};

/* Power-up: registers and state gone, the radio the same. */
static void boot(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
    fake_set_i2c(0x62, 7, 0x80);
    fake_set_i2c(0x62, 5, 140);
    fake_set_i2c(0x6a, 5, 22);
    radio_model_reinstall();
    fake_set_temp_sens(120);
}

static size_t count_hook(uint32_t id)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_HOOK && fake_at(i)->a[0] == id;
    return n;
}

static size_t count_rom(uint32_t id)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_ROM && fake_at(i)->a[0] == id;
    return n;
}

static size_t count_writes(uint32_t addr)
{
    size_t n = 0;

    for (size_t i = 0; i < fake_count(); i++)
        n += fake_at(i)->op == OP_WRITE && fake_at(i)->a[0] == addr;
    return n;
}

static int field(uint16_t word, int gain)
{
    return gain ? rm_sext(word >> 6, 5) : rm_sext(word, 6);
}

static unsigned get16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

/* A DC word against the pair the model wants, within tol. */
static void check_dc_word(uint32_t word, int want_hi, int want_lo, int tol)
{
    int hi = (int)(word >> 16), lo = (int)(word & 0xffff);

    CHECK_EQ(hi >= want_hi - tol && hi <= want_hi + tol, 1);
    CHECK_EQ(lo >= want_lo - tol && lo <= want_lo + tol, 1);
}

/* The receiver: every DC word nulls the offset the model has for its
 * gain setting, and the I/Q words are the model's best corrections
 * for each stage count. */
static void check_rx_results(void)
{
    for (unsigned i = 0; i < 9; i++) {
        int bt = bt_rf[i] >> 3 & 15, wifi = wifi_rf[i] >> 3 & 15;

        check_dc_word(phy.rf_dc[i], 0x0f0 + bt + 3, 0x10c - bt + 3, 1);
        check_dc_word(phy.rf_dc[9 + i], 0x0f0 + wifi, 0x10c - wifi, 1);
    }
    CHECK_EQ(phy.rf_dc[18], 0);
    CHECK_EQ(phy.rf_dc[19], 0);
    for (unsigned i = 0; i < 4; i++)
        check_dc_word(phy.bb_dc[i], 0x104, 0x0f9, 3);
    for (unsigned i = 0; i < 14; i++)
        check_dc_word(phy.rf_dc[20 + i], 0x0f0 + 10, 0x10c - 10, 1);
    for (unsigned i = 0; i < 4; i++) {
        CHECK_EQ(field(phy.cal.rx_iq[i], 1), 5 + (int)i);
        CHECK_EQ(field(phy.cal.rx_iq[i], 0), -7 - (int)i);
    }
}

static void check_results(void)
{
    static const uint16_t wifi_gain[5] = { 0x100, 0x20, 0xa0, 0x120, 0x30 };

    /* synthesiser records and filter codes */
    CHECK_EQ(fake_mem(0) & 0xff, 140);
    CHECK_EQ(phy.cal.rc_raw, 22);
    CHECK_EQ(phy.cal.filter_cap[0], 55);
    /* DC words at the comparators' flip points */
    for (unsigned i = 0; i < 5; i++) {
        det.pbus[1][2] = wifi_gain[i];
        for (unsigned k = 0; k < 4; k++) {
            int want = radio_dc_hidden(2 + (k & 1), 1 + (k >> 1));

            CHECK_EQ(phy.cal.tx_dc[i][k] >= want
                     && phy.cal.tx_dc[i][k] <= want + 1, 1);
        }
    }
    det.pbus[1][2] = 0x30;
    CHECK_EQ(phy.cal.bt_tx_dc[2][0] >= radio_dc_hidden(2, 1)
             && phy.cal.bt_tx_dc[2][0] <= radio_dc_hidden(2, 1) + 1, 1);
    /* output network at the model's best codes, all four groups */
    for (unsigned g = 0; g < 4; g++) {
        CHECK_EQ(phy.cal.tx_cap[3 * g], 9);
        CHECK_EQ(phy.cal.tx_cap[3 * g + 1], 5);
        CHECK_EQ(phy.cal.tx_cap[3 * g + 2], 2);
    }
    /* supply reference, and the targets taken into the calibration */
    CHECK_EQ(phy.cal.cal_temp_code, 120);
    CHECK_EQ(phy.cal.supply_reading, 3300);
    CHECK_EQ(memcmp(phy.cal.level_target, targets, 6), 0);
    /* power: a linear PA, so next to no backoff, and attenuations
     * that rise by the differences of the targets */
    for (unsigned j = 0; j < 4; j++) {
        CHECK_EQ(phy.cal.backoff_anchor[j] >= 0
                 && phy.cal.backoff_anchor[j] <= 1, 1);
        for (unsigned k = 0; k < 5; k++) {
            int rise = phy.cal.tx_atten[j][k + 1] - phy.cal.tx_atten[j][k];
            int want = targets[k] - targets[k + 1];

            CHECK_EQ(rise >= want - 2 && rise <= want + 2, 1);
        }
    }
    CHECK_EQ(phy.cal.cal_pa_code, phy.cur_pa_code);
    CHECK_EQ(phy.cal.cal_bb_gain, 0x120);
    /* I/Q corrections: the model's best values, per path */
    CHECK_EQ(field(phy.cal.tx_iq[0], 1) >= -5 && field(phy.cal.tx_iq[0], 1) <= -3, 1);
    CHECK_EQ(field(phy.cal.tx_iq[0], 0) >= 5 && field(phy.cal.tx_iq[0], 0) <= 7, 1);
    CHECK_EQ(field(phy.cal.tx_iq[1], 0) >= 7 && field(phy.cal.tx_iq[1], 0) <= 9, 1);
    CHECK_EQ(field(phy.cal.loopback_iq, 0) >= 3
             && field(phy.cal.loopback_iq, 0) <= 5, 1);
    for (unsigned i = 0; i < 3; i++)
        CHECK_EQ(field(phy.cal.bt_tx_iq[i], 1) >= -2
                 && field(phy.cal.bt_tx_iq[i], 1) <= 0, 1);
    /* Bluetooth power: the model's transmitter is the same on every
     * channel */
    CHECK_EQ(phy.cal.bt_bb_gain, 0x20);
    for (unsigned i = 1; i < 5; i++)
        CHECK_EQ(phy.cal.bt_atten_diff[i] >= -1
                 && phy.cal.bt_atten_diff[i] <= 1, 1);
    check_rx_results();
}

static void test_first_boot(void)
{
    size_t dc = 0, cap = 0, temp = 0, bko = 0, iq = 0, bt15 = 0, rx = 0;

    memset(init_data, 0, sizeof(init_data));
    memcpy(init_data + 44, targets, 6);
    memset(cal_data, 0, sizeof(cal_data));
    fake_reset();
    radio_model_install();
    radio_model_typical(16 * 30);
    boot();

    /* no stored data (the checksum of an empty block is wrong): a
     * full calibration whatever the mode; "store this" */
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 1);
    CHECK_EQ(phy.cal.done_flags, FLAGS_FULL);
    /* every calibration ran here: no hook was reached */
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
    CHECK_EQ(count_hook(15) + count_hook(8) + count_hook(17)
             + count_hook(10), 0);
    /* the RX I/Q step ran once, four words */
    CHECK_EQ(count_rom(89), 4);
    /* the level the Bluetooth ladder is built from was measured, and
     * the PA code is a table code */
    CHECK_EQ((int8_t)phy.cal.bt_tx_atten != 0, 1);
    CHECK_EQ(phy.bt_pa_code != 0, 1);
    /* the order of the steps, by what only each of them touches */
    for (size_t i = 0; i < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

        if (!dc && c->op == OP_WRITE && c->a[0] == REG_DCC)
            dc = i;
        if (!cap && c->op == OP_I2C_WRITE_MASK && c->a[0] == 0x6b
            && c->a[2] == 1)
            cap = i;
        if (!temp && c->op == OP_ROM && c->a[0] == FAKE_TEMP_SENS_READ)
            temp = i;
        if (!bko && c->op == OP_WRITE && c->a[0] == REG_BKO)
            bko = i;
        if (!iq && c->op == OP_WRITE && c->a[0] == 0x600050dcu)
            iq = i;
        /* the Bluetooth power calibration is the only one with a
         * tone step of 32, a quarter of that in the tone mode in
         * force by then; the estimator belongs to the RX
         * calibrations */
        if (!bt15 && c->op == OP_WRITE && c->a[0] == 0x600060b8u
            && (c->a[1] & 0x200403ffu) == (1u << 29 | 1u << 18 | 8u))
            bt15 = i;
        if (!rx && c->op == OP_WRITE && c->a[0] == REG_EST)
            rx = i;
    }
    CHECK_EQ(dc > 0 && dc < cap, 1);
    CHECK_EQ(cap < temp, 1);
    CHECK_EQ(temp < bko, 1);
    CHECK_EQ(bko < iq, 1);
    CHECK_EQ(iq < bt15, 1);
    CHECK_EQ(bt15 < rx, 1);
    check_results();
}

static void test_boots(void)
{
    static uint8_t first[1904];
    uint16_t pa;
    size_t n_none;

    /* a first boot with a steady supply reading */
    memset(init_data, 0, sizeof(init_data));
    memcpy(init_data + 44, targets, 6);
    memset(cal_data, 0, sizeof(cal_data));
    fake_reset();
    radio_model_install();
    radio_model_typical(16 * 30);
    boot();
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 2), 1);
    CHECK_EQ(phy.cal.done_flags, FLAGS_FULL);
    check_results();
    pa = phy.cur_pa_code;
    /* exported and stamped */
    CHECK_EQ(cedar_cal_data_check(true, cal_data, init_data), 0);
    CHECK_EQ(get16(cal_data + SAVED + 64) & 0xff, 9);
    CHECK_EQ(get16(cal_data + SAVED + 12), phy.cal.tx_dc[0][0]);
    CHECK_EQ(get16(cal_data + SAVED + 52), phy.cal.tx_iq[0]);
    CHECK_EQ(get16(cal_data + SAVED + 76), phy.cal.loopback_iq);
    CHECK_EQ(get16(cal_data + SAVED + 152), phy.cal.bt_tx_dc[0][0]);
    CHECK_EQ(get16(cal_data + SAVED + 188), pa);
    CHECK_EQ(cal_data[12], 140);
    memcpy(first, cal_data, sizeof(first));

    /* mode none from the stored data: nothing is calibrated, nothing
     * is to be stored, the state is that of the first boot */
    boot();
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 1), 0);
    n_none = fake_count();
    CHECK_EQ(count_writes(REG_DCC), 0);
    CHECK_EQ(count_writes(REG_BKO), 0);
    CHECK_EQ(count_writes(0x600050dcu), 0);
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
    CHECK_EQ(count_writes(REG_EST), 0);
    CHECK_EQ(count_rom(89), 0);
    CHECK_EQ(phy.cur_pa_code, pa);
    CHECK_EQ(phy.cal.tx_cap[0], 9);
    CHECK_EQ(memcmp(first, cal_data, sizeof(first)), 0);
    /* the frequency memory came from the stored records */
    CHECK_EQ(fake_mem(0) & 0xff, 140);
    CHECK_EQ(count_writes(REG_MWR), 85 * 3);

    /* partial, same radio: everything measured again lands within
     * the tolerance of the comparison: nothing to store */
    boot();
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 0), 0);
    CHECK_EQ(fake_count() > 4 * n_none, 1);
    CHECK_EQ(count_writes(REG_DCC) > 0, 1);
    CHECK_EQ(count_writes(REG_BKO), 3);
    CHECK_EQ(phy.cal.done_flags, FLAGS_FULL | 0x00200000);
    check_results();

    /* full, same radio: the same */
    memcpy(cal_data, first, sizeof(first));
    boot();
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 2), 0);

    /* partial with a PA that has lost 3 dB: the attenuations move by
     * 12 units, which is "store this" */
    memcpy(cal_data, first, sizeof(first));
    boot();
    det.top16 -= 16 * 3;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 0), 1);
    CHECK_EQ(cedar_cal_data_check(true, cal_data, init_data), 0);
    CHECK_EQ(memcmp(first + SAVED + 96, cal_data + SAVED + 96, 24) != 0, 1);
    det.top16 += 16 * 3;

    /* other DC flip points alone: also "store this" */
    memcpy(cal_data, first, sizeof(first));
    boot();
    det.dc_hidden[0][0] += 9;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 0), 1);
    det.dc_hidden[0][0] -= 9;

    /* a comparator and a detector that take their time change
     * nothing */
    memcpy(cal_data, first, sizeof(first));
    boot();
    det.busy = 40;
    det.dc_busy = 40;
    CHECK_EQ(cedar_register_chipv7_phy(&phy, init_data, cal_data, 0), 0);
}

int main(void)
{
    test_first_boot();
    test_boots();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
