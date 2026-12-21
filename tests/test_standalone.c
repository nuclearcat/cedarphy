/*
 * Host tests of what a build without the reference library adds: the
 * six table-only entries, the install of the ROM table, and the seven
 * small entry points.
 *
 * Every expected value is derived by hand from spec/standalone.md; the
 * section is named beside each test.
 */
#include <stdio.h>
#include <string.h>
#include "cedar_phy.h"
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

#define REG_TONE1 0x3ff460b8u
#define REG_BBCFG 0x3ff00024u
#define REG_MACBW 0x60033c6cu
#define REG_NF    0x3ff5c018u
#define REG_NFM   0x3ff5c050u
#define REG_NARM  0x3ff5d050u
#define REG_TIMER 0x60033c00u
#define REG_BBSEL 0x3ff5d008u
#define REG_LR_A  0x3ff5c860u
#define REG_LR_B  0x3ff5c87cu
#define REG_CSI   0x3ff5cd0cu
#define REG_NRX   0x3ff5cc0cu
#define REG_FLT_A 0x3ff5cd04u
#define REG_FLT_B 0x3ff5cd08u
#define REG_MERGE 0x3ff5c074u
#define REG_ANT   0x3ff5c11cu
#define REG_ANT_A 0x3ff45104u
#define REG_ANT_B 0x3ff45108u

static struct cedar_phy phy;

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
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
    const struct fake_call *c = fake_at(i + 1);

    check_read(i, addr);
    CHECK_EQ(c->op, OP_WRITE);
    CHECK_EQ(c->a[0], addr);
    CHECK_EQ(c->a[1], value);
}

/* ------------------------------------------------------------------ */
/* Section 2.3: the six entries                                        */
/* ------------------------------------------------------------------ */

/* The fake's entry 17 stores step, enable (from bit 18) and the
 * negated attenuation (from bit 10) in the tone registers. */
static void test_entry18(void)
{
    /* 40 MHz generator: step = f * 32 / 5 in 10 bits */
    fresh();
    cedar_rom18_start_tx_tone(1, 5, 8, 0, -3, 0);
    check_read(0, REG_TONE1);
    CHECK_EQ(fake_count_op(OP_READ), 1);
    CHECK_EQ(fake_reg(REG_TONE1), 32u | 1u << 18 | 0xf8u << 10);
    /* -96 / 5 = -19 toward zero, kept to 10 bits */
    CHECK_EQ(fake_reg(REG_TONE1 + 4), 0x3edu);

    /* 160 MHz generator: step = f * 128 / 5 in 12 bits; the fake puts
     * a quarter of it in the register */
    fresh();
    fake_set_reg(REG_TONE1, 1u << 29);
    cedar_rom18_start_tx_tone(1, 5, 0, 1, 10, 4);
    CHECK_EQ(fake_reg(REG_TONE1), 1u << 29 | 32u | 1u << 18);
    CHECK_EQ(fake_reg(REG_TONE1 + 4), 64u | 1u << 18 | 0xfcu << 10);

    /* the enables are passed on as bytes, not as flags */
    fresh();
    cedar_rom18_start_tx_tone(0x102, 0, 0, 0x100, 0, 0);
    CHECK_EQ(fake_reg(REG_TONE1), 2u << 18);
    CHECK_EQ(fake_reg(REG_TONE1 + 4), 0);
}

static void test_entry20_23(void)
{
    fresh();
    cedar_rom20_bb_bss_bw_40_en(0);
    CHECK_EQ(fake_count(), 0);
    fake_set_reg(REG_BBCFG, 0xffffffff);
    cedar_rom20_bb_bss_bw_40_en(2);
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_BBCFG, 0xfffffff7);

    fresh();
    cedar_rom23_bb_tx_ht20_cen(1);
    CHECK_EQ(fake_count(), 2);
    check_update(0, REG_MACBW, 1u << 27);
    cedar_rom23_bb_tx_ht20_cen(2);      /* bit 0 only */
    CHECK_EQ(fake_reg(REG_MACBW), 0);
    cedar_rom23_bb_tx_ht20_cen(3);
    CHECK_EQ(fake_reg(REG_MACBW), 1u << 27);
}

static void test_entry31(void)
{
    fresh();
    fake_set_reg(REG_NFM, 0xfffffc00u | 640);
    fake_set_reg(REG_NARM, 0x10);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -384);
    CHECK_EQ(fake_count(), 3);
    check_read(0, REG_NFM);
    check_update(1, REG_NARM, 0x11);

    /* the limits: -392 and -352 are kept, beyond them clamped */
    fake_set_reg(REG_NFM, 1024 - 392);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -392);
    fake_set_reg(REG_NFM, 1024 - 393);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -392);
    fake_set_reg(REG_NFM, 0);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -392);
    fake_set_reg(REG_NFM, 1024 - 353);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -353);
    fake_set_reg(REG_NFM, 1024 - 352);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -352);
    fake_set_reg(REG_NFM, 1023);
    CHECK_EQ(cedar_rom31_phy_get_noisefloor(), -352);
}

static void test_entry32(void)
{
    /* done at the first look */
    fresh();
    fake_set_reg(REG_NF, 1u << 24 | 1u << 23 | 0x55);
    fake_set_reg(REG_NFM, 640);
    fake_set_timer(1000, 6000);
    CHECK_EQ(cedar_rom32_check_noise_floor(), -384);
    CHECK_EQ(fake_count(), 11);
    check_update(0, REG_NF, 1u << 24 | 0x55);
    check_update(2, REG_NF, 1u << 25 | 1u << 24 | 0x55);
    check_update(4, REG_NF, 1u << 24 | 0x55);
    check_update(6, REG_NF, 1u << 24 | 1u << 23 | 0x55);
    CHECK_EQ(fake_at(8)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(8)->a[0], REG_TIMER);
    check_read(9, REG_NF);
    check_read(10, REG_NFM);
    CHECK_EQ(fake_reg(REG_NARM), 0);

    /* never done: 6 ms is in time, 12 ms is late, and after that the
     * done bit is looked at once more; the reading comes back with its
     * sign turned */
    fresh();
    fake_set_reg(REG_NFM, 640);
    fake_set_timer(0xfffff000u, 6000);  /* the counter wraps */
    CHECK_EQ(cedar_rom32_check_noise_floor(), 384);
    CHECK_EQ(fake_count(), 15);
    check_read(9, REG_NF);
    CHECK_EQ(fake_at(10)->op, OP_READ_RAW);
    check_read(11, REG_NF);
    CHECK_EQ(fake_at(12)->op, OP_READ_RAW);
    check_read(13, REG_NF);
    check_read(14, REG_NFM);

    /* exactly 10000 us is still in time */
    fresh();
    fake_set_reg(REG_NFM, 1023);
    fake_set_timer(0, 10000);
    CHECK_EQ(cedar_rom32_check_noise_floor(), 352);
    CHECK_EQ(fake_count(), 15);
}

static void test_entry100(void)
{
    static const uint8_t want[9] = { 5, 14, 10, 8, 7, 6, 5, 5, 5 };

    fresh();
    for (unsigned i = 0; i < 9; i++)
        CHECK_EQ(cedar_rom100_get_rf_gain_qdb((uint8_t)i), want[i]);
    CHECK_EQ(cedar_rom100_get_rf_gain_qdb(255), 5);
    CHECK_EQ(fake_count(), 0);
}

/* ------------------------------------------------------------------ */
/* Sections 2.1 and 2.5: the install                                   */
/* ------------------------------------------------------------------ */

static void untouched(void)
{
}

static void test_install(void)
{
    /* The 47 replaced entries, in the order of the stores. */
    static const uint8_t ours[47] = {
        43, 56, 57, 59, 102, 90, 84, 70, 25, 12, 13, 20, 23, 28, 29, 3,
        1, 83, 105, 18, 76, 78, 81, 82, 32, 97, 31, 71, 33, 2, 0, 75,
        54, 92, 67, 68, 37, 39, 73, 91, 95, 48, 46, 15, 16, 60, 100
    };
    void (*table[108])(void);
    unsigned written = 0;

    fresh();
    for (unsigned i = 0; i < 108; i++)
        table[i] = untouched;
    cedar_rom_table_install(&phy, table + 1);
    CHECK_EQ(fake_count(), 0);

    /* nothing before or behind the table */
    CHECK_EQ(table[0] == untouched, 1);
    CHECK_EQ(table[107] == untouched, 1);
    for (unsigned i = 0; i < 106; i++) {
        bool is_ours = false;

        for (unsigned k = 0; k < 47; k++)
            is_ours |= ours[k] == i;
        written += table[1 + i] != untouched;
        if (is_ours != (table[1 + i] != untouched)) {
            CHECK_EQ(i, -1);
        }
        if (is_ours)
            CHECK_EQ(table[1 + i] != NULL, 1);
    }
    CHECK_EQ(written, 47);

    /* a few slots, called the way ROM code calls them */
    CHECK_EQ(table[1 + 100]
             == (void (*)(void))cedar_rom100_get_rf_gain_qdb, 1);
    CHECK_EQ(((uint8_t (*)(uint8_t))table[1 + 100])(1), 14);
    CHECK_EQ(table[1 + 31]
             == (void (*)(void))cedar_rom31_phy_get_noisefloor, 1);
    CHECK_EQ(table[1 + 32]
             == (void (*)(void))cedar_rom32_check_noise_floor, 1);
    CHECK_EQ(table[1 + 18] == (void (*)(void))cedar_rom18_start_tx_tone, 1);
    CHECK_EQ(table[1 + 20]
             == (void (*)(void))cedar_rom20_bb_bss_bw_40_en, 1);
    CHECK_EQ(table[1 + 23] == (void (*)(void))cedar_rom23_bb_tx_ht20_cen, 1);
    CHECK_EQ(table[1 + 60] == (void (*)(void))cedar_rom60_rfpll_set_freq, 1);

    /* The entries that need the state get that of the install.  Entry
     * 33 is the noise floor setter: what it does through the table is
     * what the direct call does. */
    {
        struct cedar_phy other;
        size_t n;
        uint32_t nf;

        ((void (*)(int16_t))table[1 + 33])(-380);
        n = fake_count();
        nf = fake_reg(REG_NF);
        CHECK_EQ(n > 0, 1);
        CHECK_EQ((nf >> 5) & 0x3ff, 1024 - 380);

        fake_reset();
        cedar_phy_reset(&other);
        cedar_rom33_set_noise_floor(&other, -380);
        CHECK_EQ(fake_count(), n);
        CHECK_EQ(fake_reg(REG_NF), nf);

        /* a second install moves them to the new state */
        other.cal.rx_noise = 0;
        cedar_rom_table_install(&other, table + 1);
        CHECK_EQ(fake_count(), n);
        CHECK_EQ(written, 47);
    }
}

/* ------------------------------------------------------------------ */
/* Section 1.4: the seven entry points                                 */
/* ------------------------------------------------------------------ */

static void test_wdt_status(void)
{
    fresh();
    fake_set_reg(REG_BBSEL, 0xa5a55a5a);
    CHECK_EQ(cedar_bb_wdt_get_status(&phy), 0xa5a55a5a);
    CHECK_EQ(fake_count(), 1);
    check_read(0, REG_BBSEL);
}

/* The call log of a channel change by frequency is that of the change
 * to the channel the frequency stands for. */
static void change_matches(unsigned freq, unsigned channel, int bw)
{
    static struct fake_call log[4096];
    size_t n;

    fresh();
    cedar_set_channel(&phy, (uint8_t)channel, (uint8_t)bw);
    n = fake_count();
    CHECK_EQ(n > 0 && n <= 4096, 1);
    if (n > 4096)
        return;
    for (size_t i = 0; i < n; i++)
        log[i] = *fake_at(i);

    fresh();
    CHECK_EQ(cedar_phy_change_channel_nomac(&phy, (uint16_t)freq, true, true,
                                            (int8_t)bw), 0);
    CHECK_EQ(fake_count(), n);
    if (fake_count() != n)
        return;
    for (size_t i = 0; i < n; i++) {
        if (memcmp(&log[i], fake_at(i), sizeof(log[i])) != 0) {
            CHECK_EQ(i, -1);
            break;
        }
    }
    CHECK_EQ(phy.cal.channel, channel);
}

static void test_change_channel(void)
{
    change_matches(2412, 1, 0);
    change_matches(2437, 6, 0);
    change_matches(2422, 3, 2);
    change_matches(2472, 13, 0);
    change_matches(2484, 14, 0);
    /* between channels: the division truncates */
    change_matches(2441, 6, 0);
}

static void test_enable_low_rate(void)
{
    fresh();
    cedar_phy_enable_low_rate(&phy);
    CHECK_EQ(phy.long_range, 1);
    check_update(0, REG_LR_A, 1u << 10);
    check_update(2, REG_LR_A, 3u << 10);
    check_update(4, REG_LR_B, 1u << 11);
    CHECK_EQ(fake_count() > 6, 1);

    /* and the counterpart undoes it */
    {
        size_t n = fake_count();

        cedar_phy_disable_low_rate(&phy);
        CHECK_EQ(phy.long_range, 0);
        CHECK_EQ(fake_reg(REG_LR_A), 0);
        CHECK_EQ(fake_reg(REG_LR_B), 0);
        /* three updates and the eight slot registers */
        CHECK_EQ(fake_count() - n, 14);
    }
}

static void test_chan_dump_cfg(void)
{
    fresh();
    cedar_phy_chan_dump_cfg(&phy, true, 0xfa, true, true, true);
    CHECK_EQ(fake_count(), 10);
    check_update(0, REG_CSI, 0x08);
    check_update(2, REG_CSI, 0xa8);
    check_update(4, REG_CSI, 0xaa);
    check_update(6, REG_CSI, 0xab);
    check_update(8, REG_CSI, 0xaf);

    fake_reset();
    fake_set_reg(REG_CSI, 0xffffffff);
    cedar_phy_chan_dump_cfg(&phy, false, 5, false, true, false);
    CHECK_EQ(fake_reg(REG_CSI), 0xffffff51);
}

static void test_chan_filt_set(void)
{
    fresh();
    fake_set_reg(REG_NRX, 0xffffffff);
    fake_set_reg(REG_FLT_A, 0xffffffff);
    fake_set_reg(REG_FLT_B, 0xffffffff);
    fake_set_reg(REG_MERGE, 0xffffffff);
    cedar_phy_chan_filt_set(&phy, true, true);
    CHECK_EQ(fake_count(), 6);
    check_update(0, REG_NRX, 0xffdfffff);
    check_update(2, REG_NRX, 0xff9fffff);
    check_update(4, REG_MERGE, 0xffffdfff);
    CHECK_EQ(fake_reg(REG_FLT_A), 0xffffffff);

    fake_reset();
    fake_set_reg(REG_FLT_A, 0xffffffff);
    fake_set_reg(REG_FLT_B, 0xffffffff);
    cedar_phy_chan_filt_set(&phy, false, false);
    CHECK_EQ(fake_count(), 10);
    check_update(0, REG_NRX, 1u << 21);
    check_update(2, REG_NRX, 3u << 21);
    check_update(4, REG_FLT_B, 0xfffffff8);
    check_update(6, REG_FLT_A, 0xfffffff8);
    check_update(8, REG_MERGE, 1u << 13);
}

static void test_ant_wifi(void)
{
    fresh();
    cedar_ant_wifitx_cfg(&phy, 0xf5, 0xfa);
    CHECK_EQ(fake_count(), 4);
    check_update(0, REG_ANT_A, 0x5u << 8);
    check_update(2, REG_ANT_A, 0x5u << 8 | 0xau << 16);

    fake_reset();
    cedar_ant_wifirx_cfg(&phy, true, 0xf3, 0xfc);
    CHECK_EQ(fake_count(), 10);
    check_update(0, REG_ANT, 1u << 1);
    check_update(2, REG_ANT_A, 0x3u << 24);
    check_update(4, REG_ANT_B, 0x3u);
    check_update(6, REG_ANT_B, 0x3u | 0xcu << 8);
    check_update(8, REG_ANT_B, 0x3u | 0xcu << 8 | 0xcu << 16);

    fake_reset();
    fake_set_reg(REG_ANT, 0xffffffff);
    cedar_ant_wifirx_cfg(&phy, false, 0, 0);
    CHECK_EQ(fake_reg(REG_ANT), 0xfffffffd);
}

int main(void)
{
    test_entry18();
    test_entry20_23();
    test_entry31();
    test_entry32();
    test_entry100();
    test_install();
    test_wdt_status();
    test_change_channel();
    test_enable_low_rate();
    test_chan_dump_cfg();
    test_chan_filt_set();
    test_ant_wifi();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
