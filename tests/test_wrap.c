/*
 * Host tests of the hybrid wrappers and hooks of the ESP32 target
 * layer (target/esp32/cedar_wrap_esp32.c), against the fake HAL and a
 * stand-in for the shim.
 *
 * The stand-in plays the original library: a set of variables reached
 * through the map, and calibration routines that work on those
 * variables only.  Expected behaviour is that of spec/hybrid_link.md
 * "Entry points taken over in M3", parts (a), (b), (d) and (e).
 *
 * Built four ways: every calibration routed to the stand-in; all but
 * the synthesiser, the RC measurement, the comparison and the export
 * routed; the default, in which every calibration is ours, running
 * against a model of the radio, and the stand-in is never reached;
 * and the default with only the RX IQ step, inside our RX DC
 * calibration, routed.
 */
#include <stdio.h>
#include <string.h>
#include "cedar_phy.h"
#include "cedar_hybrid.h"
#include "cedar_shim.h"
#include "cedar_wrap_stats.h"
#include "fake_hal.h"
#include "radio_model.h"

/* The transmitter and receiver calibrations run either all behind
 * their hooks (the stand-in shim below plays them) or all in our
 * code, against the radio model; in the latter case the RX IQ step
 * may be the one thing routed out.  The Makefile builds each. */
#ifdef CEDAR_USE_HOOK_TX_DC
#define TX_HOOKED 1
#else
#define TX_HOOKED 0
#endif
#if !TX_HOOKED && defined(CEDAR_USE_HOOK_RX_IQ)
#define RXIQ_ONLY 1
#else
#define RXIQ_ONLY 0
#endif

int __wrap_register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data,
                               int cal_mode);
void __wrap_phy_wakeup_init(void);
void __wrap_phy_close_rf(void);
void __wrap_chip_v7_set_chan_nomac(uint8_t channel, uint8_t bw_cfg);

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

#define FLAGS_STORED 0x00dfff38u

/* ---- the "original": its variables ---- */

static struct {
    uint8_t cal[196];
    uint8_t board[94];
    uint8_t rf_dc[136];
    uint8_t bb_dc[16];
    uint8_t initialised, keep_off, reentry;
    uint8_t cur_gain[4];
    uint8_t chan_src_map[11];
    uint8_t ref_temp, temp2;
    uint8_t pwdet_offset[2];
    uint8_t last_noise[2];
    uint8_t att0;               /* search start of the TX calibrations */
    uint8_t bt_pa[2];           /* Bluetooth PA code */
} orig;

static struct cedar_orig_map the_map;

const struct cedar_orig_map *cedar_shim_orig_map(void)
{
    the_map.cal_block = orig.cal;
    the_map.board_block = orig.board;
    the_map.rf_dc = orig.rf_dc;
    the_map.bb_dc = orig.bb_dc;
    the_map.initialised = &orig.initialised;
    the_map.keep_hw_switch_off = &orig.keep_off;
    the_map.reentry = &orig.reentry;
    the_map.cur_gain = orig.cur_gain;
    the_map.chan_src_map = orig.chan_src_map;
    the_map.ref_temp_code = &orig.ref_temp;
    the_map.temp_code_at_init = &orig.temp2;
    the_map.pwdet_offset = orig.pwdet_offset;
    the_map.last_noise_meas = orig.last_noise;
    the_map.tone_atten_start = &orig.att0;
    the_map.bt_pa_code = orig.bt_pa;
    return &the_map;
}

static uint32_t orig_flags(void)
{
    return (uint32_t)orig.cal[0] | (uint32_t)orig.cal[1] << 8
           | (uint32_t)orig.cal[2] << 16 | (uint32_t)orig.cal[3] << 24;
}

static void orig_set_flag(unsigned bit)
{
    orig.cal[bit / 8] |= (uint8_t)(1u << (bit % 8));
}

/* ---- the "original": its routines, as the shim forwards them ---- */

enum {
    S_INSTALL, S_SYNTH, S_RC, S_TX_DC, S_TX_CAP, S_SUPPLY, S_TX_IQ,
    S_TX_POWER, S_BT_DC, S_BT_IQ, S_BT_POWER, S_RX_DC, S_COMPARE, S_EXPORT,
    S_RX_IQ,
};

#define MAX_SHIM 32
static struct {
    int id;
    int arg;                    /* the argument, where there is one */
    uint8_t initialised, keep_off, reentry;
    uint32_t flags;             /* the original's flags word on entry */
    uint8_t tx_cap0, att0;      /* two of its variables on entry */
} shim_log[MAX_SHIM];
static int n_shim;
static int compare_count;
static uint8_t tx_cap_result;   /* what the TX capacitor tuning finds */
static int seen_ref_byte84 = -1; /* from the reference copy, while it lives */
static uint8_t *seen_cal_data;
static int nest_close_in = -1;  /* enter the close wrapper inside this one */
static size_t nest_crit_enters;
static uint32_t nest_flags_after;

static void shim_called(int id, int arg)
{
    if (n_shim < MAX_SHIM) {
        shim_log[n_shim].id = id;
        shim_log[n_shim].arg = arg;
        shim_log[n_shim].initialised = orig.initialised;
        shim_log[n_shim].keep_off = orig.keep_off;
        shim_log[n_shim].reentry = orig.reentry;
        shim_log[n_shim].flags = orig_flags();
        shim_log[n_shim].tx_cap0 = orig.cal[64];
        shim_log[n_shim].att0 = orig.att0;
    }
    n_shim++;
    if (id == nest_close_in) {
        size_t before = fake_count_op(OP_CRIT_ENTER);

        __wrap_phy_close_rf();
        nest_crit_enters = fake_count_op(OP_CRIT_ENTER) - before;
        nest_flags_after = orig_flags();
    }
}

/* A routine that tests its own flag: works only while it is clear. */
static void self_gated(int id, int arg, unsigned bit)
{
    shim_called(id, arg);
    orig_set_flag(bit);
}

void cedar_shim_rom_table_install(void)
{
    shim_called(S_INSTALL, 0);
}

void cedar_shim_synth_calibrate_all(void)
{
    self_gated(S_SYNTH, 0, 4);
}

void cedar_shim_rc_filter(void)
{
    self_gated(S_RC, 0, 23);
    orig.cal[84] = 55;
    orig.cal[88] = 98;
    orig.cal[89] = 98;
}

void cedar_shim_tx_dc_cal(void)
{
    shim_called(S_TX_DC, 0);
}

void cedar_shim_tx_cap_tune(void)
{
    self_gated(S_TX_CAP, 0, 18);
    orig.cal[64] = tx_cap_result;
}

void cedar_shim_supply_temp_ref(int arg)
{
    self_gated(S_SUPPLY, arg, 22);
    orig.cal[192] = 0xa5;       /* a byte our state has no field for */
}

void cedar_shim_tx_iq_cal(void)
{
    self_gated(S_TX_IQ, 0, 14);
}

void cedar_shim_tx_power_cal(int arg)
{
    self_gated(S_TX_POWER, arg, 20);
    /* the chosen operating point: saved pair and current pair */
    orig.cal[188] = 0x6f;
    orig.cal[189] = 0;
    orig.cal[190] = 0x20;
    orig.cal[191] = 0x01;
    memcpy(orig.cur_gain, orig.cal + 188, 4);
}

void cedar_shim_bt_tx_dc_cal(void)
{
    self_gated(S_BT_DC, 0, 12);
}

void cedar_shim_bt_tx_iq_cal(void)
{
    self_gated(S_BT_IQ, 0, 11);
}

void cedar_shim_bt_tx_power_cal(void)
{
    self_gated(S_BT_POWER, 0, 15);
}

void cedar_shim_rx_dc_cal(bool bt, const uint8_t *rf, uint8_t n_rf)
{
    shim_called(S_RX_DC, (bt ? 0x10000 : 0) | rf[n_rf - 1] << 8 | n_rf);
    if (!bt) {
        orig_set_flag(10);
        orig.rf_dc[4 * 30] = 0x77;      /* a result in the DC words */
    }
}

/* The four words, from the loopback word it finds; no flag. */
void cedar_shim_rx_iq_cal(void)
{
    shim_called(S_RX_IQ, orig.cal[76] | orig.cal[77] << 8);
    for (unsigned i = 0; i < 4; i++) {
        orig.cal[56 + 2 * i] = (uint8_t)(0x41 + i);
        orig.cal[57 + 2 * i] = 0x01;
    }
}

int cedar_shim_cal_compare(const uint8_t *ref)
{
    shim_called(S_COMPARE, 0);
    seen_ref_byte84 = ref[84];
    return compare_count;
}

void cedar_shim_cal_export(uint8_t *cal_data)
{
    shim_called(S_EXPORT, 0);
    seen_cal_data = cal_data;
    memcpy(cal_data + 1036, orig.cal, sizeof(orig.cal));
}

/* ---- helpers ---- */

static uint8_t init_data[128];
static uint8_t cal_data[1904];

static void power_on(void)
{
    fake_reset();
    fake_set_i2c(0x62, 7, 0x80);
    memset(&orig, 0, sizeof(orig));
    orig.cur_gain[0] = 0x5f;            /* link-time values */
    orig.cur_gain[2] = 0x20;
    orig.cur_gain[3] = 0x01;
    orig.att0 = 60;
    orig.bt_pa[0] = 0x7a;
    if (!TX_HOOKED) {
        radio_model_install();
        radio_model_typical(16 * 30);
        fake_set_temp_sens(120);
    }
    n_shim = 0;
    compare_count = 0;
    tx_cap_result = 0;
    seen_ref_byte84 = -1;
    seen_cal_data = NULL;
    nest_close_in = -1;
    nest_crit_enters = 0;
}

static void make_cal_data(uint32_t flags)
{
    memset(init_data, 0, sizeof(init_data));
    init_data[0] = 3;
    if (!TX_HOOKED) {
        /* power targets for our calibration, 19.5 down to 13 dBm */
        static const uint8_t targets[6] = { 78, 76, 72, 66, 60, 52 };

        memcpy(init_data + 44, targets, 6);
    }
    memset(cal_data, 0, sizeof(cal_data));
    cal_data[1036] = (uint8_t)flags;
    cal_data[1037] = (uint8_t)(flags >> 8);
    cal_data[1038] = (uint8_t)(flags >> 16);
    cal_data[1039] = (uint8_t)(flags >> 24);
    cal_data[1036 + 81] = 6;
    cal_data[1036 + 84] = 55;
    cal_data[1036 + 88] = 98;
    cal_data[1036 + 89] = 98;
    cal_data[1036 + 137] = 0x74;        /* no field in our state */
    cal_data[1036 + 188] = 0x6f;
    cal_data[1036 + 190] = 0x20;
    cal_data[1036 + 191] = 0x01;
    (void)cedar_cal_data_check(false, cal_data, init_data);
}

/* The counters run from program start; tests look at what one call
 * added. */
static struct cedar_wrap_stats mark;

static void stats_mark(void)
{
    mark = *cedar_wrap_stats();
}

#define ADDED(field) (cedar_wrap_stats()->field - mark.field)

static unsigned hooks_added(void)
{
    unsigned n = 0;

    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++)
        n += ADDED(hook_calls[i]);
    return n;
}

static void test_stats_names(void)
{
    CHECK_EQ(CEDAR_HOOK_COUNT, 14);
    CHECK_EQ(CEDAR_HOOK_CAL_EXPORT, 12);
    CHECK_EQ(strcmp(cedar_wrap_hook_name(CEDAR_HOOK_RX_IQ_CAL), "rx_iq"), 0);
    CHECK_EQ(strcmp(cedar_wrap_hook_name(CEDAR_HOOK_SYNTH_CALIBRATE_ALL),
                    "synth_cal"), 0);
    CHECK_EQ(strcmp(cedar_wrap_hook_name(CEDAR_HOOK_RX_DC_CAL), "rx_dc"), 0);
    CHECK_EQ(strcmp(cedar_wrap_hook_name(CEDAR_HOOK_CAL_EXPORT), "export"),
             0);
    CHECK_EQ(strcmp(cedar_wrap_hook_name(CEDAR_HOOK_COUNT), "?"), 0);
    CHECK_EQ(strcmp(cedar_wrap_hook_name(1000), "?"), 0);
    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++)
        CHECK_EQ(cedar_wrap_hook_name(i)[0] != '?', 1);
}

/* (a), (b), (d): init from stored data */
static void test_init_none(void)
{
#if TX_HOOKED
    static const int want[4] = {
        S_TX_CAP, S_SUPPLY, S_TX_IQ, S_BT_POWER
    };
    const int n_want = 4;
#else
    /* ours test their flags themselves: the original is not needed */
    static const int want[1] = { -1 };
    const int n_want = 0;
#endif

    power_on();
    make_cal_data(FLAGS_STORED);
    stats_mark();
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 1), 0);

    /* statistics: one init, mode none, the four hooks once each */
    CHECK_EQ(ADDED(init_calls), 1);
    CHECK_EQ(ADDED(wake_calls), 0);
    CHECK_EQ(ADDED(close_calls), 0);
    CHECK_EQ(ADDED(nested_calls), 0);
    CHECK_EQ(cedar_wrap_stats()->last_init_mode, 1);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, 0);
    CHECK_EQ(hooks_added(), (unsigned)n_want);
    CHECK_EQ(ADDED(hook_calls[CEDAR_HOOK_TX_CAP_TUNE]), TX_HOOKED);
    CHECK_EQ(ADDED(hook_calls[CEDAR_HOOK_SUPPLY_TEMP_REF]), TX_HOOKED);
    CHECK_EQ(ADDED(hook_calls[CEDAR_HOOK_TX_IQ_CAL]), TX_HOOKED);
    CHECK_EQ(ADDED(hook_calls[CEDAR_HOOK_BT_TX_POWER_CAL]), TX_HOOKED);
    CHECK_EQ(ADDED(hook_calls[CEDAR_HOOK_SYNTH_CALIBRATE_ALL]), 0);

    /* only the four routines that are always called.  (The table
     * install goes through the hardware layer, which here is the
     * fake's and does not forward to the shim.) */
    CHECK_EQ(n_shim, n_want);
    CHECK_EQ(fake_at(1)->op, OP_ROM);
    CHECK_EQ(fake_at(1)->a[0], FAKE_ROM_TABLE_INSTALL);
    for (int i = 0; i < n_want && i < n_shim; i++) {
        CHECK_EQ(shim_log[i].id, want[i]);
        /* (b): the two bytes are 1 whenever the original runs */
        CHECK_EQ(shim_log[i].initialised, 1);
        CHECK_EQ(shim_log[i].keep_off, 1);
        CHECK_EQ(shim_log[i].reentry, 0);
    }
    /* (d) step 1: the original sees our flags word, here as it is
     * after step B1 (stored word, volatile bits cleared, bits 3, 13
     * and 16 set again) */
    if (TX_HOOKED) {
        CHECK_EQ(shim_log[0].flags & 0x00dffd18u, 0x00dffd18u);
        CHECK_EQ(shim_log[0].flags, 0x00dffd18);
        CHECK_EQ(shim_log[1].arg, 0);
    }
    /* no critical section around init */
    CHECK_EQ(fake_at(0)->op, OP_READ_RAW);

    /* (a) step 4: everything init writes, the three bytes included */
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 0);
    CHECK_EQ(orig.reentry, 1);
    CHECK_EQ(orig_flags(), FLAGS_STORED);
    CHECK_EQ(orig.cal[81], 11);
    CHECK_EQ(orig.cal[84], 55);
    CHECK_EQ(orig.cal[137], 0x74);
    CHECK_EQ(orig.cal[176], 72);
    CHECK_EQ(orig.board[0], 3);
    CHECK_EQ((int8_t)orig.board[8], -30);
    CHECK_EQ(orig.cur_gain[0], 0x6f);
    CHECK_EQ(orig.pwdet_offset[0], 0x20);
    CHECK_EQ(orig.pwdet_offset[1], 0x01);
    CHECK_EQ(orig.ref_temp, orig.temp2);
    CHECK_EQ(orig.chan_src_map[0] | orig.chan_src_map[1]
             | orig.chan_src_map[2] | orig.chan_src_map[10] ? 1 : 0, 1);
}

/* (a): wake and close after that init; a second init call */
static void test_wake_close(void)
{
    size_t n;

    power_on();
    make_cal_data(FLAGS_STORED);
    (void)__wrap_register_chipv7_phy(init_data, cal_data, 1);

    /* close: inside the wrapper's critical section, the entry point's
     * own nested in it; run-time group exported */
    fake_reset();
    n_shim = 0;
    orig.last_noise[0] = 0xee;
    orig.last_noise[1] = 0xee;
    stats_mark();
    __wrap_phy_close_rf();
    CHECK_EQ(ADDED(close_calls), 1);
    CHECK_EQ(ADDED(init_calls) + ADDED(wake_calls) + ADDED(nested_calls), 0);
    CHECK_EQ(hooks_added(), 0);
    n = fake_count();
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(1)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(n - 1)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(n - 1)->a[0], 0xc0de0001);
    CHECK_EQ(fake_at(n - 2)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(n - 2)->a[0], 0xc0de0002);
    CHECK_EQ(fake_count_op(OP_CRIT_ENTER), 2);
    CHECK_EQ(fake_count_op(OP_XPD_SAR), 1);
    CHECK_EQ(n_shim, 0);
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 0);
    CHECK_EQ(orig.reentry, 1);
    CHECK_EQ(orig_flags(), FLAGS_STORED);

    /* wake: the same nesting; no export, so a variable of the original
     * that our state would write differently stays; the two bytes end
     * at 0 */
    fake_reset();
    fake_set_i2c(0x62, 7, 0x80);
    stats_mark();
    __wrap_phy_wakeup_init();
    CHECK_EQ(ADDED(wake_calls), 1);
    CHECK_EQ(ADDED(init_calls) + ADDED(close_calls) + ADDED(nested_calls), 0);
    CHECK_EQ(hooks_added(), 0);
    n = fake_count();
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(1)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_at(n - 1)->op, OP_CRIT_EXIT);
    CHECK_EQ(fake_at(n - 2)->op, OP_CRIT_EXIT);
    /* the wrapper's, the entry point's, and the one the I2C defaults
     * take */
    CHECK_EQ(fake_count_op(OP_CRIT_ENTER), 3);
    CHECK_EQ(n_shim, 0);
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 0);
    CHECK_EQ(orig.reentry, 1);
    CHECK_EQ(orig.cal[81], 11);
    /* the wake ran: register init wrote the AGC default */
    CHECK_EQ(fake_reg(0x3ff5c030u) & 0xffu, 0xd5);

    /* a second init call is the wake path with the init export */
    fake_reset();
    fake_set_i2c(0x62, 7, 0x80);
    stats_mark();
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 2), 0);
    /* counted as an init call with its mode, although it only wakes */
    CHECK_EQ(ADDED(init_calls), 1);
    CHECK_EQ(ADDED(wake_calls), 0);
    CHECK_EQ(cedar_wrap_stats()->last_init_mode, 2);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, 0);
    CHECK_EQ(hooks_added(), 0);
    CHECK_EQ(n_shim, 0);
    CHECK_EQ(fake_at(0)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(1)->op, OP_CRIT_ENTER);
    CHECK_EQ(fake_count_op(OP_CRIT_ENTER), 2);  /* no wrapper's */
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 0);
    CHECK_EQ(orig.reentry, 1);
    CHECK_EQ(orig_flags(), FLAGS_STORED);

    /* null init data before any init: nothing runs, and the two bytes
     * go back as they were imported */
    power_on();
    orig.keep_off = 1;
    CHECK_EQ(__wrap_register_chipv7_phy(NULL, cal_data, 1), 0);
    CHECK_EQ(fake_count(), 1);
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 1);
    CHECK_EQ(orig.reentry, 0);
}

/* Which of the calibrations that exist in both forms this build
 * routes to the original (src/cedar_hooks.h). */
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
#define N_HOOKED (SYNTH_HOOKED + RC_HOOKED + COMPARE_HOOKED + EXPORT_HOOKED)

#if TX_HOOKED

/* (d), (f): a calibrating init; every calibration that is not ours
 * runs in the original, on the original's variables, and finds there
 * what ours produced before it */
static void test_init_full(void)
{
    static const int middle[10] = {
        S_TX_DC, S_TX_CAP, S_SUPPLY, S_TX_POWER,
        S_TX_IQ, S_BT_DC, S_BT_IQ, S_BT_POWER, S_RX_DC, S_RX_DC,
    };
    int want[14];
    int n_want = 0;
    int first;                  /* index of the TX DC calibration */

    if (SYNTH_HOOKED)
        want[n_want++] = S_SYNTH;
    if (RC_HOOKED)
        want[n_want++] = S_RC;
    first = n_want;
    for (int i = 0; i < 10; i++)
        want[n_want++] = middle[i];
    if (COMPARE_HOOKED)
        want[n_want++] = S_COMPARE;
    if (EXPORT_HOOKED)
        want[n_want++] = S_EXPORT;
    CHECK_EQ(n_want, 10 + N_HOOKED);

    power_on();
    make_cal_data(FLAGS_STORED);
    compare_count = 2;
    tx_cap_result = 9;          /* the stored block has 0 */
    stats_mark();
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 2), 1);

    /* statistics: every routed hook once, the RX DC one twice */
    CHECK_EQ(ADDED(init_calls), 1);
    CHECK_EQ(ADDED(nested_calls), 0);
    CHECK_EQ(cedar_wrap_stats()->last_init_mode, 2);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, 1);
    CHECK_EQ(hooks_added(), (unsigned)n_want);
    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++) {
        unsigned n = i == CEDAR_HOOK_RX_DC_CAL ? 2 : 1;

        if ((i == CEDAR_HOOK_SYNTH_CALIBRATE_ALL && !SYNTH_HOOKED)
            || (i == CEDAR_HOOK_RC_FILTER_MEASURE && !RC_HOOKED)
            || (i == CEDAR_HOOK_CAL_COMPARE && !COMPARE_HOOKED)
            || (i == CEDAR_HOOK_CAL_EXPORT && !EXPORT_HOOKED)
            /* inside the original's RX DC calibration here */
            || i == CEDAR_HOOK_RX_IQ_CAL)
            n = 0;
        CHECK_EQ(ADDED(hook_calls[i]), n);
    }

    CHECK_EQ(n_shim, n_want);
    for (int i = 0; i < n_want && i < n_shim; i++) {
        CHECK_EQ(shim_log[i].id, want[i]);
        CHECK_EQ(shim_log[i].initialised, 1);
        CHECK_EQ(shim_log[i].keep_off, 1);
        CHECK_EQ(shim_log[i].reentry, 0);
    }
    /* each routine finds the flags as the steps before it left them:
     * 0x8 entering the RF half; bits 4, 13 after it; 16 from B1; then
     * bit 23.  The first routine of the original that runs sees bits 4
     * and 23 whether the original set them or our calibrations did. */
    if (SYNTH_HOOKED)
        CHECK_EQ(shim_log[0].flags, 0x00000008);
    if (RC_HOOKED)
        CHECK_EQ(shim_log[SYNTH_HOOKED].flags, 0x00012018);
    CHECK_EQ(shim_log[first].flags, 0x00812018);
    CHECK_EQ(shim_log[first + 1].flags, 0x00892018); /* our code set 19 */
    CHECK_EQ(shim_log[first + 2].arg, 0);
    CHECK_EQ(shim_log[first + 3].arg, 1);
    /* RX DC: Bluetooth first, nine RF settings each, the top ones
     * 0x54 and 0x50; the tables exist by then (bit 9) */
    CHECK_EQ(shim_log[first + 8].arg, 0x10000 | 0x54 << 8 | 9);
    CHECK_EQ(shim_log[first + 9].arg, 0x50 << 8 | 9);
    CHECK_EQ(shim_log[first + 8].flags & 0x300, 0x200);
    CHECK_EQ(shim_log[first + 9].flags & 0x20300, 0x300);
    if (COMPARE_HOOKED) {
        /* the finished flags word, and the stored block */
        CHECK_EQ(shim_log[first + 10].flags, FLAGS_STORED);
        CHECK_EQ(seen_ref_byte84, 55);
    }
    if (EXPORT_HOOKED)
        CHECK_EQ(seen_cal_data == cal_data, 1);

    /* (d) step 3: results of the original came into our state and
     * went back with the final export instead of being overwritten */
    CHECK_EQ(orig_flags(), FLAGS_STORED);
    CHECK_EQ(orig.cur_gain[0], 0x6f);
    CHECK_EQ(orig.cal[188], 0x6f);
    /* the filter codes: the original's, or ours for a raw code of 0 */
    CHECK_EQ(orig.cal[84], RC_HOOKED ? 55 : 38);
    CHECK_EQ(orig.cal[192], 0xa5);
    CHECK_EQ(orig.rf_dc[4 * 30], 0x77);
    CHECK_EQ(orig.cal[81], 11);
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 0);
    CHECK_EQ(orig.reentry, 1);
    /* the filter set-up after the measurement used the new codes: ten
     * I2C writes of step B2 with register 8 <- the Bluetooth code
     * among them */
    {
        int found = 0;

        for (size_t i = 0; i < fake_count(); i++) {
            const struct fake_call *c = fake_at(i);

            found |= c->op == OP_I2C_WRITE && c->a[0] == 0x67
                     && c->a[2] == 8 && c->a[3] == (RC_HOOKED ? 98 : 68);
        }
        CHECK_EQ(found, 1);
    }
    /* the block is whole and stamped whoever exported it: the flags,
     * a result of the original, and a byte our state has no field for */
    CHECK_EQ(cedar_cal_data_check(true, cal_data, init_data), 0);
    CHECK_EQ(cal_data[1036 + 2], 0xdf);
    CHECK_EQ(cal_data[1036 + 64], 9);
    CHECK_EQ(cal_data[1036 + 192], 0xa5);
    if (!EXPORT_HOOKED)         /* the stand-in copies the block only */
        CHECK_EQ(cal_data[1232 + 4 * 30], 0x77);

    /* a compare that counts nothing: 0 */
    power_on();
    make_cal_data(FLAGS_STORED);
    stats_mark();
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 0), 0);
    CHECK_EQ(cedar_wrap_stats()->last_init_mode, 0);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, 0);
    CHECK_EQ(hooks_added(), (unsigned)n_want);
    CHECK_EQ(n_shim, n_want);
    CHECK_EQ(orig_flags(), FLAGS_STORED | 0x00200000);
}

#else /* !TX_HOOKED */

/* (d), (f) with every calibration running here.  Nothing of the
 * original is needed, unless the build routes the RX IQ step out:
 * then that one routine finds our results in its variables, and what
 * it produces ends up in the stored data beside ours. */
static void test_init_full(void)
{
    static uint8_t first[1904];

    power_on();
    make_cal_data(FLAGS_STORED);
    stats_mark();
    /* the stored block has no transmitter results: "store this" */
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 2), 1);

    CHECK_EQ(ADDED(init_calls), 1);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, 1);
    CHECK_EQ(hooks_added(), RXIQ_ONLY);
    for (unsigned i = 0; i < CEDAR_HOOK_COUNT; i++)
        CHECK_EQ(ADDED(hook_calls[i]),
                 i == CEDAR_HOOK_RX_IQ_CAL ? RXIQ_ONLY : 0);
    CHECK_EQ(n_shim, RXIQ_ONLY);
    if (RXIQ_ONLY) {
        CHECK_EQ(shim_log[0].id, S_RX_IQ);
        CHECK_EQ(shim_log[0].initialised, 1);
        CHECK_EQ(shim_log[0].keep_off, 1);
        CHECK_EQ(shim_log[0].reentry, 0);
        /* the original's routine finds the flags of everything ours
         * did before it (bits 4, 23, 19, 18, 22, 20, 14, 12, 11, 15,
         * 8) and not yet its own or the Wi-Fi RX DC one; the results;
         * the loopback word it works from; and the search start our
         * power calibration left */
        CHECK_EQ(shim_log[0].flags & 0x00dedd10u, 0x00dcd910u);
        CHECK_EQ(shim_log[0].tx_cap0, 9);
        CHECK_EQ(shim_log[0].att0, (uint8_t)(orig.cal[96 + 12 + 5] + 43));
        CHECK_EQ(shim_log[0].arg, orig.cal[76] | orig.cal[77] << 8);
        /* its four words, in the original's variables and stored */
        CHECK_EQ(orig.cal[56], 0x41);
        CHECK_EQ(orig.cal[62], 0x44);
        CHECK_EQ(orig.cal[63], 0x01);
        CHECK_EQ(cal_data[1036 + 58], 0x42);
    } else {
        /* ours: 5 and -7 of the model with no baseband stage */
        CHECK_EQ(orig.cal[56] | orig.cal[57] << 8, 5 << 6 | (-7 & 0x3f));
    }

    /* in the original's variables afterwards */
    CHECK_EQ(orig_flags(), FLAGS_STORED);
    CHECK_EQ(orig.cal[64], 9);
    CHECK_EQ(orig.cal[65], 5);
    CHECK_EQ(orig.cal[66], 2);
    CHECK_EQ(orig.cal[84], 38);                 /* RC code 0 */
    CHECK_EQ(orig.cal[90], 78);
    CHECK_EQ(orig.cal[192], 120);               /* temperature code */
    CHECK_EQ(orig.cal[194] | orig.cal[195] << 8, 3300);
    CHECK_EQ(orig.cal[12] | orig.cal[13] << 8,
             orig.cal[12] | (orig.cal[13] & 1) << 8);
    CHECK_EQ((orig.cal[12] | orig.cal[13] << 8) > 0xe0, 1);
    CHECK_EQ(orig.cur_gain[0], orig.cal[188]);
    CHECK_EQ(orig.cur_gain[2], 0x20);
    CHECK_EQ(orig.cur_gain[3], 0x01);
    /* the RX DC words: Bluetooth, Wi-Fi, baseband, per channel; a
     * word has the bus 2 value in its high half */
    CHECK_EQ(orig.rf_dc[2] >= 0xf2 && orig.rf_dc[2] <= 0xf4, 1);
    CHECK_EQ(orig.rf_dc[4 * 9 + 2] >= 0xef && orig.rf_dc[4 * 9 + 2] <= 0xf1,
             1);
    CHECK_EQ(orig.rf_dc[4 * 30 + 2] >= 0xf9 && orig.rf_dc[4 * 30 + 2] <= 0xfb,
             1);
    CHECK_EQ(orig.rf_dc[4 * 30 + 3], 0);
    CHECK_EQ(orig.bb_dc[3], 0x01);
    CHECK_EQ(orig.bb_dc[2] >= 0x01 && orig.bb_dc[2] <= 0x07, 1);
    /* Bluetooth power: gain code 0x20 and a level */
    CHECK_EQ(orig.cal[144], 0x20);
    CHECK_EQ(orig.cal[138] != 0, 1);
    CHECK_EQ(orig.bt_pa[0] != 0, 1);
    CHECK_EQ(orig.cal[81], 11);
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.keep_off, 0);
    CHECK_EQ(orig.reentry, 1);
    /* the stored data: stamped, with the results */
    CHECK_EQ(cedar_cal_data_check(true, cal_data, init_data), 0);
    CHECK_EQ(cal_data[1036 + 2], 0xdf);
    CHECK_EQ(cal_data[1036 + 64], 9);
    CHECK_EQ(memcmp(cal_data + 1232, orig.rf_dc, 136), 0);
    CHECK_EQ(memcmp(cal_data + 1036, orig.cal, 196), 0);
    memcpy(first, cal_data, sizeof(first));

    /* the next boot recalibrates on the same radio: nothing moved
     * enough to store */
    power_on();
    memcpy(cal_data, first, sizeof(first));
    stats_mark();
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 0), 0);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, 0);
    CHECK_EQ(hooks_added(), RXIQ_ONLY);
    CHECK_EQ(n_shim, RXIQ_ONLY);
    CHECK_EQ(orig.cal[64], 9);
    CHECK_EQ(orig_flags(), FLAGS_STORED | 0x00200000);

    /* and on a radio whose PA has lost 3 dB: store */
    power_on();
    memcpy(cal_data, first, sizeof(first));
    det.top16 -= 16 * 3;
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, 0), 1);
}

#endif /* TX_HOOKED */

/* (e) rule 3: one of the three entered from inside a hook runs on the
 * state as it is and touches nothing else; rules 1 and 2: an M1
 * wrapper entered there cannot disturb the init.  A build in which
 * no hook is reached has no place to nest in; it runs the plain init
 * and the checks of what follows it. */
static void test_nesting(void)
{
    const int mode = RXIQ_ONLY ? 2 : 1;
    const int reached = TX_HOOKED ? 4 : RXIQ_ONLY;

    power_on();
    make_cal_data(FLAGS_STORED);
    nest_close_in = TX_HOOKED ? S_TX_CAP : S_RX_IQ;
    stats_mark();
    CHECK_EQ(__wrap_register_chipv7_phy(init_data, cal_data, mode),
             RXIQ_ONLY);
    /* the nested close is counted as nested, not as a close */
    CHECK_EQ(ADDED(init_calls), 1);
    CHECK_EQ(ADDED(nested_calls), reached ? 1 : 0);
    CHECK_EQ(ADDED(close_calls), 0);
    CHECK_EQ(hooks_added(), (unsigned)reached);
    CHECK_EQ(cedar_wrap_stats()->last_init_mode, mode);
    CHECK_EQ(cedar_wrap_stats()->last_init_result, RXIQ_ONLY);
    if (reached) {
        /* only the entry point's own critical section, no wrapper's */
        CHECK_EQ(nest_crit_enters, 1);
    }
    if (TX_HOOKED) {
        /* nothing was written back by the nested wrapper */
        CHECK_EQ(nest_flags_after, 0x00dffd18 | 0x40000);
    }
    if (RXIQ_ONLY) {
        /* the same: the flags are those the routine was entered with,
         * bit 10 still clear */
        CHECK_EQ(nest_flags_after, shim_log[0].flags);
        CHECK_EQ(nest_flags_after & 0x400u, 0);
    }
    /* and the init went on to its normal end */
    CHECK_EQ(n_shim, reached);
    CHECK_EQ(orig_flags(), FLAGS_STORED);
    CHECK_EQ(orig.reentry, 1);
    CHECK_EQ(orig.initialised, 0);
    CHECK_EQ(orig.cal[81], 11);

    /* afterwards the guard is clear again: close takes its section */
    fake_reset();
    __wrap_phy_close_rf();
    CHECK_EQ(fake_count_op(OP_CRIT_ENTER), 2);

    /* the shared state of the M1 wrappers is another structure: a
     * channel change after init works on the exported state */
    fake_reset();
    __wrap_chip_v7_set_chan_nomac(3, 0);
    CHECK_EQ(orig.cal[81], 3);
    CHECK_EQ(orig_flags(), FLAGS_STORED);
}

int main(void)
{
    test_stats_names();
    test_init_none();
    test_wake_close();
    test_init_full();
    test_nesting();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
