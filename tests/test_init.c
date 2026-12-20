/*
 * Host tests of initialisation against the fake HAL.
 *
 * Every expected value here is derived by hand from spec/init_*.md and
 * spec/cal_data.md; the section is named beside each test.  The fake
 * models the internal I2C accessors (ROM-table entries 38, 40, 41, 42)
 * as a register array with one logged call each, not as traffic on
 * the I2C masters.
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

#include "cedar_hooks.h"

#define REG_BBCFG   0x3ff00024u
#define REG_CRST    0x3ff000d0u
#define REG_ANA     0x3ff48030u
#define REG_SYSCLK  0x3ff66000u
#define REG_MC      0x3ff45034u
#define REG_MD      0x3ff45038u
#define REG_PF      0x3ff46094u
#define REG_TRX     0x3ff460a0u
#define REG_I2CM(h) (0x3ff4e000u + 4u * (h))
#define REG_ANACFG  0x3ff4e044u
#define REG_FSW     0x3ff4e0c4u
#define REG_FST     0x3ff4e168u
#define REG_TIMER   0x60033c00u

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


/* spec/init_defaults.md sections 2.1, 2.2 */
static void test_i2c_low_level(void)
{
    /* write, initialised flag set: read, write, read */
    fresh();
    phy.initialised = true;
    cedar_rom39_chip_i2c_write_reg(&phy, 0x62, 1, 5, 0xa7);
    CHECK_EQ(fake_count(), 5);
    CHECK_EQ(fake_at(0)->op, OP_CRIT_ENTER);
    check_read(1, REG_I2CM(1));
    check_write(2, REG_I2CM(1), 0x01a70562);
    check_read(3, REG_I2CM(1));
    CHECK_EQ(fake_at(4)->op, OP_CRIT_EXIT);

    /* not initialised, host 1: "off" (6 calls), FSW bit 8 once more
     * (2), the access (3), "on" (4) */
    fresh();
    cedar_rom39_chip_i2c_write_reg(&phy, 0x62, 1, 5, 0xa7);
    CHECK_EQ(fake_count(), 1 + 6 + 2 + 3 + 4 + 1);
    check_read(1, REG_FST);
    check_update(7, REG_FSW, 1u << 25);
    check_write(10, REG_I2CM(1), 0x01a70562);
    /* host 2 is not shared with the sequencer */
    fresh();
    cedar_rom39_chip_i2c_write_reg(&phy, 0x6b, 2, 3, 1);
    CHECK_EQ(fake_count(), 5);
    check_write(2, REG_I2CM(2), 0x0101036b);

    /* read: 8 accesses.  Block 0x66 has select bit 0x20000. */
    fresh();
    phy.initialised = true;
    fake_set_reg(REG_ANACFG, 0xffffffff);
    /* the fake's command word simply holds what was stored, so the
     * data byte read back is the 0 of the read command */
    CHECK_EQ(cedar_rom37_chip_i2c_read_reg(&phy, 0x66, 4, 9), 0);
    CHECK_EQ(fake_count(), 10);
    check_update(1, REG_ANACFG, 0xfffff0ff);
    check_update(3, REG_ANACFG, 0xfffdf0ff);
    check_read(5, REG_I2CM(4));
    check_write(6, REG_I2CM(4), 0x00000966);
    check_read(7, REG_I2CM(4));
    check_read(8, REG_I2CM(4));
    /* a block without a select bit: the second update changes nothing */
    fresh();
    phy.initialised = true;
    (void)cedar_rom37_chip_i2c_read_reg(&phy, 0x70, 3, 0);
    check_update(1, REG_ANACFG, 0x0003f000);
    check_update(3, REG_ANACFG, 0x0003f000);
    /* block 0x6d: I2C_APLL_M */
    fresh();
    phy.initialised = true;
    (void)cedar_rom37_chip_i2c_read_reg(&phy, 0x6d, 3, 0);
    check_update(3, REG_ANACFG, 0x0003b000);
}

/* sections 2.4, 2.5 */
static void test_i2c_burst_and_reset(void)
{
    static const uint8_t block[3] = { 0x63, 0x6b, 0x62 };
    static const uint8_t host[3] = { 0, 2, 1 };
    static const uint8_t reg[3] = { 1, 3, 3 };
    static const uint8_t data[3] = { 0xf3, 0xa8, 0x77 };

    fresh();
    cedar_i2c_burst_write(3, block, host, reg, data);
    CHECK_EQ(fake_count(), 6);
    check_write(0, REG_I2CM(0), 0x01f30163);
    check_write(1, REG_I2CM(2), 0x01a8036b);
    check_write(2, REG_I2CM(1), 0x01770362);
    check_read(3, REG_I2CM(0));
    check_read(4, REG_I2CM(2));
    check_read(5, REG_I2CM(1));
    fake_reset();
    cedar_i2c_burst_write(0, block, host, reg, data);
    CHECK_EQ(fake_count(), 0);

    /* no master busy: a plain load and a read for each */
    fresh();
    cedar_i2c_master_reset();
    CHECK_EQ(fake_count(), 10);
    for (unsigned h = 0; h < 5; h++) {
        CHECK_EQ(fake_at(2 * h)->op, OP_READ_RAW);
        CHECK_EQ(fake_at(2 * h)->a[0], REG_TIMER);
        check_read(2 * h + 1, REG_I2CM(h));
    }
}

/* sections 3.1, 3.2, 3.4, 4 */
static void test_pbus(void)
{
    fresh();
    fake_set_reg(0x3ff4609c, 0xffffffff);
    cedar_rom43_pbus_force_mode(true);
    CHECK_EQ(fake_count(), 4);
    check_update(0, 0x3ff4609c, 0xf7ffffff);
    check_update(2, REG_PF, 1);

    /* off, baseband gated: three accesses and no pulse */
    cedar_rom43_pbus_force_mode(false);
    CHECK_EQ(fake_count(), 9);
    check_update(4, REG_PF, 0);
    check_read(8, REG_BBCFG);
    /* off, baseband enabled: forced gain index 0x32 pulsed for 2 us */
    fake_reset();
    fake_set_reg(REG_BBCFG, 2);
    cedar_rom43_pbus_force_mode(false);
    CHECK_EQ(fake_count(), 5 + 1 + 6 + 1);
    CHECK_EQ(fake_at(5)->op, OP_DELAY);
    CHECK_EQ(fake_at(5)->a[0], 1);
    check_update(6, 0x3ff5c02c, 0x32000000);
    check_update(8, 0x3ff5c02c, 0x32800000);
    CHECK_EQ(fake_at(10)->a[0], 2);
    check_update(11, 0x3ff5c02c, 0x32000000);

    /* entry 48: entry 43, one read, no print when the bit is set */
    fake_reset();
    cedar_rom48_pbus_debugmode();
    CHECK_EQ(fake_count(), 5);
    CHECK_EQ(fake_count_op(OP_PRINTF), 0);

    /* entry 46: (5, 1, 0x15f): [5:2] = 5, [14:6] = 0x15f, [16:15] = 1,
     * strobe; bit 0 and [31:17] kept */
    fake_reset();
    fake_set_reg(REG_PF, 0xfffe0001);
    cedar_rom46_pbus_force_test(5, 1, 0x15f);
    CHECK_EQ(fake_count(), 5);
    check_update(0, REG_PF, 0xfffe0001u | (5u << 2) | (0x15fu << 6)
                            | (1u << 15) | 2u);
    check_read(2, REG_TRX);
    check_update(3, REG_PF, 0xfffe0001u | (5u << 2) | (0x15fu << 6)
                            | (1u << 15));

    /* clock gates */
    fake_reset();
    cedar_rom15_set_txclk_en(true);
    check_update(0, REG_TRX, 3u << 16);
    cedar_rom16_set_rxclk_en(true);
    check_update(2, REG_TRX, (3u << 16) | (3u << 14));
    cedar_rom15_set_txclk_en(false);
    CHECK_EQ(fake_reg(REG_TRX), 3u << 14);

    /* TX/RX force */
    fake_reset();
    cedar_txrx_force(true);
    CHECK_EQ(fake_count(), 9);
    check_update(0, REG_TRX, 2u << 12);
    CHECK_EQ(fake_at(2)->op, OP_DELAY);
    check_update(3, REG_TRX, (2u << 12) | (2u << 10));
    check_update(6, REG_TRX, (2u << 12) | (2u << 10) | (2u << 8));
    cedar_txrx_force(false);
    CHECK_EQ(fake_count(), 15);
    check_update(9, REG_TRX, (2u << 12) | (2u << 8));
    check_update(11, REG_TRX, 2u << 12);
    check_update(13, REG_TRX, 0);

    /* entry 54 with bit 8 of the PA code: 2 + 4 words + 1, a plain
     * load, one more word, 2 more: 10 forced words */
    fake_reset();
    fake_set_reg(0x600060a8, 0x7c);
    cedar_rom54_pbus_xpd_tx_on(0x15f, 0x120);
    CHECK_EQ(fake_count(), 10 * 5 + 1);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 1);
    cedar_rom54_pbus_xpd_tx_on(0x5f, 0x120);
    CHECK_EQ(fake_count(), 10 * 5 + 1 + 9 * 5);
}

/* section 5: 27 accesses counting the five delays */
static void test_reset(void)
{
    fresh();
    fake_set_reg(REG_ANA, 0xffffffff);
    fake_set_reg(REG_BBCFG, 0xffffffff);
    cedar_rf_digital_reset();
    CHECK_EQ(fake_count(), 27);
    CHECK_EQ(fake_count_op(OP_DELAY), 5);
    check_update(8, REG_BBCFG, 0xfffffffd);
    check_update(10, REG_CRST, 3);
    check_update(13, REG_CRST, 0);
    check_update(15, REG_ANA, 0x27ffffff);
    CHECK_EQ(fake_reg(REG_TRX), (2u << 12) | (2u << 10) | (2u << 8));
}

/* sections 6.2 to 6.6 */
static void test_rf_defaults(void)
{
    /* power-up on wake: one I2C write, ANA, SYSCLK */
    fresh();
    cedar_rf_power_up(true);
    CHECK_EQ(fake_count(), 5);
    CHECK_EQ(fake_at(0)->op, OP_I2C_WRITE);
    CHECK_EQ(fake_at(0)->a[0], 0x66);
    CHECK_EQ(fake_at(0)->a[1], 4);
    CHECK_EQ(fake_at(0)->a[2], 12);
    CHECK_EQ(fake_at(0)->a[3], 0);
    check_update(1, REG_ANA, 0xf8000000);
    check_update(3, REG_SYSCLK, 1u << 10);
    /* at init: plus seven front-end and six sequencer defaults */
    fake_reset();
    cedar_rf_power_up(false);
    CHECK_EQ(fake_count(), 5 + 14 + 12);
    check_update(5, REG_TRX, 1u << 24);
    check_update(7, 0x3ff45114, 1u << 9);
    check_update(9, 0x3ff450dc, 3u << 30);
    check_update(11, 0x3ff450d8, 1u << 25);
    check_update(13, 0x3ff460b8, 1u << 29);
    check_update(15, 0x3ff4609c, 1u << 14);
    check_update(17, 0x3ff4604c, 0xc8u << 8);
    /* FSW: 2 << 16, 4 << 20, bits 24 and 30, 11 << 10 */
    CHECK_EQ(fake_reg(REG_FSW), 0x41422c00);

    fake_reset();
    fake_set_reg(REG_FSW, 0xffffffff);
    cedar_seq_defaults();
    CHECK_EQ(fake_count(), 12);
    CHECK_EQ(fake_reg(REG_FSW), 0xdf42afff);

    /* I2C defaults: three reads, 23 command words in eight batches
     * (23 writes, 23 reads), seven filter writes */
    fresh();
    fake_set_i2c(0x66, 10, 0xff);
    fake_set_i2c(0x66, 11, 0xff);
    fake_set_i2c(0x66, 9, 0xff);
    phy.cal.bt_filter_cap[0] = 0x40;
    phy.cal.bt_filter_cap[1] = 0x01;
    cedar_i2c_defaults(&phy);
    CHECK_EQ(fake_count(), 1 + 3 + 46 + 7 + 1);
    CHECK_EQ(fake_at(1)->a[2], 10);
    CHECK_EQ(fake_at(2)->a[2], 11);
    CHECK_EQ(fake_at(3)->a[2], 9);
    check_write(4, REG_I2CM(0), 0x01f30163);
    check_write(5, REG_I2CM(2), 0x01a8036b);
    check_write(6, REG_I2CM(1), 0x01770362);
    check_read(7, REG_I2CM(0));
    check_write(10, REG_I2CM(1), 0x01000862);
    check_write(12, REG_I2CM(4), 0x01df0a66);   /* (0xff & 0xcf) | 0x10 */
    check_write(18, REG_I2CM(4), 0x01fe0b66);
    check_write(22, REG_I2CM(1), 0x01070962);   /* batch 4: two words */
    check_write(23, REG_I2CM(2), 0x01b8066b);
    check_read(24, REG_I2CM(1));
    check_write(42, REG_I2CM(1), 0x01610b67);   /* batch 8 */
    check_write(44, REG_I2CM(2), 0x0126006a);   /* bias value 38 */
    check_write(45, REG_I2CM(4), 0x01f40966);   /* (0xff & 0xf0) | 4 */
    CHECK_EQ(fake_i2c(0x67, 7), 0x3e);
    CHECK_EQ(fake_i2c(0x67, 8), 0x40);
    CHECK_EQ(fake_i2c(0x67, 5), 0xff);          /* 1 - 2 wraps */
    CHECK_EQ(fake_i2c(0x67, 6), 0x01);
    CHECK_EQ(fake_i2c(0x67, 15), 0xea);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 0);
    /* 26 MHz crystal: three masked writes more */
    fresh();
    phy.board.xtal_sel = 1;
    cedar_i2c_defaults(&phy);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE_MASK), 3);
    CHECK_EQ(fake_i2c(0x66, 2), 0x80);
    CHECK_EQ(fake_i2c(0x66, 5), 0x40);
}

/* section 7: field values of 7.3 */
static void test_seq_program(void)
{
    static const uint8_t map[11] = { 15, 16, 17, 0, 22, 20, 21, 1, 2, 24, 25 };

    fresh();
    fake_set_i2c(0x62, 0, 0x50);    /* bit 7 set by step 1: c8 = 0xb0 */
    cedar_seq_program(&phy);
    /* two I2C calls, then 2 + 1 + 22 + 22 + 88 + 16 = 151 accesses */
    CHECK_EQ(fake_count(), 2 + 151);
    CHECK_EQ(fake_i2c(0x62, 0), 0xd0);
    CHECK_EQ(fake_reg(REG_FSW), 11u << 10);
    CHECK_EQ(fake_reg(0x3ff4e164), 1);
    CHECK_EQ(fake_reg(0x3ff4e100), 0x00000110);
    CHECK_EQ(fake_reg(0x3ff4e104), 0x001);
    CHECK_EQ(fake_reg(0x3ff4e0d8), 0x01620063);
    CHECK_EQ(fake_reg(0x3ff4e0dc), 0x00630262);
    CHECK_EQ(fake_reg(0x3ff4e0e0), 0x05630363);
    CHECK_EQ(fake_reg(0x3ff4e0e4), 0x00630463);
    CHECK_EQ(fake_reg(0x3ff4e0e8), 0x04640062);
    CHECK_EQ(fake_reg(0x3ff4e0ec), 0x0764);
    CHECK_EQ(fake_reg(0x3ff4e128), 0x676);
    CHECK_EQ(fake_reg(0x3ff4e12c), 0x676);
    CHECK_EQ(fake_reg(0x3ff4e0d0), 0x1546010f);
    CHECK_EQ(fake_reg(0x3ff4e11c), 0x1546010f);
    CHECK_EQ(fake_reg(0x3ff4e0d4), 0x982);
    CHECK_EQ(fake_reg(0x3ff4e120), 0x982);
    CHECK_EQ(fake_reg(0x3ff4e0c8), 0x00b01707);
    CHECK_EQ(fake_reg(0x3ff4e118), 0);
    CHECK_EQ(memcmp(phy.chan_src_map, map, 11), 0);
    CHECK_EQ(phy.chan_data[0], 0);
    CHECK_EQ(phy.chan_data[3], 0x07);
    CHECK_EQ(phy.chan_data[7], 0x17);
    CHECK_EQ(phy.chan_data[8], 0xb0);
    /* the first constant writes: 0x3ff4e118 [31:24] twice */
    check_update(2 + 135, 0x3ff4e118, 0);
    check_update(2 + 137, 0x3ff4e118, 0);
}

/* sections 8, 9 */
static void test_pbus_mem(void)
{
    fresh();
    fake_set_reg(REG_MC, 0xffffffff);
    cedar_rom12_set_pbus_mem();
    CHECK_EQ(fake_count(), 214);
    check_update(0, 0x3ff46030, 0x0300);
    check_write(2, REG_MD, 0x000709ff);
    check_update(3, REG_MC, 0xfffe00ff);        /* 0x200 + 0 */
    check_update(5, REG_MC, 0xfffc00ff);
    check_write(7, REG_MD, 0x001713ff);
    check_update(8, REG_MC, 0xfffe01ff);
    CHECK_EQ(fake_reg(0x3ff46030), 0x06040300);
    CHECK_EQ(fake_reg(0x3ff46034), 0x0e0c0b07);
    CHECK_EQ(fake_reg(0x3ff46038), 0x1211100f);
    CHECK_EQ(fake_reg(0x3ff4603c), 0x19171613);
    CHECK_EQ(fake_reg(0x3ff46040), 0x211f1e1a);
    CHECK_EQ(fake_reg(0x3ff46044), 0x25242322);
    CHECK_EQ(fake_reg(REG_MD), 0x005401ff);     /* the last word */
    CHECK_EQ(fake_reg(REG_MC), 0xfffc25ff);     /* address 37, strobes off */

    /* analogue gain words: 85 accesses with the baseband gated */
    fresh();
    cedar_pbus_default_words();
    CHECK_EQ(fake_count(), 85);
    CHECK_EQ(fake_reg(REG_PF) & 1u, 0);
}

/* section 6: the RF half, flags as after a restore in mode none */
static void test_rf_half(void)
{
    fresh();
    phy.initialised = true;
    phy.cal.done_flags = 1u << 4;
    fake_set_i2c(0x62, 0, 0x30);
    fake_set_i2c(0x62, 1, 0x80);
    fake_set_i2c(0x62, 2, 0x08);
    fake_set_i2c(0x62, 3, 0x71);
    fake_set_reg(0x60033d38, 0xffff1234);
    cedar_init_rf_half(&phy);
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
    CHECK_EQ(count_reads(REG_BBCFG), 1);    /* leaving forced mode */
    CHECK_EQ(phy.bias_value, 38);
    CHECK_EQ(phy.cal.done_flags, (1u << 4) | (1u << 13));
    CHECK_EQ(fake_reg(0x60033d38), 0x0c801234);
    CHECK_EQ(fake_i2c(0x6a, 2), 0x68);
    CHECK_EQ(fake_i2c(0x6a, 0), 38);
    CHECK_EQ(fake_reg(REG_FSW) & 0x7c00u, 11u << 10);
    CHECK_EQ(fake_reg(0x3ff4e0c8) & 0xffffffu, 0xb01707);

    /* probe fails; synthesiser never calibrated: the calibration
     * runs; sequencer already programmed: only the defaults */
    fresh();
    phy.initialised = true;
    phy.cal.done_flags = 1u << 13;
    fake_set_i2c(0x62, 7, 0x80);        /* every search finishes at once */
    cedar_init_rf_half(&phy);
    CHECK_EQ(phy.bias_value, 0x2a);
    CHECK_EQ(fake_i2c(0x6a, 0), 0x2a);
#ifdef CEDAR_USE_HOOK_SYNTH_CAL
    CHECK_EQ(fake_count_op(OP_HOOK), 1);
#else
    CHECK_EQ(fake_count_op(OP_HOOK), 0);
    {
        size_t words = 0;

        for (size_t i = 0; i < fake_count(); i++)
            words += fake_at(i)->op == OP_WRITE
                     && fake_at(i)->a[0] == 0x3ff4e148u;
        CHECK_EQ(words, 85 * 3);
    }
#endif
    CHECK_EQ(phy.cal.done_flags, (1u << 4) | (1u << 13));
    CHECK_EQ(fake_reg(0x3ff4e164), 0);
}

int main(void)
{
    test_i2c_low_level();
    test_i2c_burst_and_reset();
    test_pbus();
    test_reset();
    test_rf_defaults();
    test_seq_program();
    test_pbus_mem();
    test_rf_half();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
