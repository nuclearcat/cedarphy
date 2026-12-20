/*
 * Host tests of the channel-change path against the fake HAL.
 *
 * Every expected value here is derived by hand from the specs under
 * spec/; the section is named beside each check.  Where a result
 * depends on a ROM black box, the fake's stand-in is stated.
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

#define REG_FSW   0x3ff4e0c4u
#define REG_BBSEL 0x3ff5d008u

static struct cedar_phy phy;

static void fresh(void)
{
    fake_reset();
    cedar_phy_reset(&phy);
}

/* Check that call i is a register write of value to addr. */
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

/* spec/channel_change.md section 2, all registers initially 0 */
static void test_agc(void)
{
    fresh();
    cedar_agc_disable();
    CHECK_EQ(fake_count(), 8);
    check_read(0, 0x3ff5c01c);
    check_write(1, 0x3ff5c01c, 0x007f0000);
    check_read(2, 0x3ff5c038);
    check_write(3, 0x3ff5c038, 1u << 26);
    check_read(4, 0x3ff5c030);
    check_write(5, 0x3ff5c030, 0);
    check_read(6, 0x3ff5c080);
    check_write(7, 0x3ff5c080, 1);

    fake_reset();
    fake_set_reg(0x3ff5c01c, 0xffffffff);
    fake_set_reg(0x3ff5c080, 0xffffffff);
    cedar_agc_enable();
    CHECK_EQ(fake_count(), 8);
    check_write(1, 0x3ff5c080, 0xfffffffe);
    check_write(3, 0x3ff5c030, 1u << 4);
    check_write(5, 0x3ff5c01c, 0xff0cffff);
    check_write(7, 0x3ff5c038, 1u << 26);
}

/* spec/channel_change.md section 7.4 */
static void test_interp(void)
{
    int8_t d[4] = { 0, 10, 20, 42 };
    int8_t neg[4] = { 0, -7, -7, -30 };

    CHECK_EQ(cedar_rom90_chan_interp(d, 1), 0);
    CHECK_EQ(cedar_rom90_chan_interp(d, 3), 4);     /* 10*2/5 */
    CHECK_EQ(cedar_rom90_chan_interp(d, 6), 10);
    CHECK_EQ(cedar_rom90_chan_interp(d, 7), 12);    /* 10 + 10*1/5 */
    CHECK_EQ(cedar_rom90_chan_interp(d, 11), 20);
    CHECK_EQ(cedar_rom90_chan_interp(d, 12), 25);   /* 20 + 22*1*5/22 */
    CHECK_EQ(cedar_rom90_chan_interp(d, 13), 30);
    CHECK_EQ(cedar_rom90_chan_interp(d, 14), 42);
    CHECK_EQ(cedar_rom90_chan_interp(neg, 2), -1);  /* -7*1/5 truncates */
    CHECK_EQ(cedar_rom90_chan_interp(neg, 12), -12); /* -7 + -23*5/22 */
}

/* spec/spur.md "Harmonic offset" */
static void test_harmonic(void)
{
    /* 26 MHz source: 93 * 26 = 2418, 92 * 26 = 2392 */
    CHECK_EQ(cedar_spur_harmonic_offset(2412, 10, 26, 1), 60);
    CHECK_EQ(cedar_spur_harmonic_offset(2422, 10, 26, 1), -40);
    /* 40 MHz source: 2400 and 2440 are both 10 MHz or more away */
    CHECK_EQ(cedar_spur_harmonic_offset(2412, 10, 40, 1), 0);
    /* ... but 2400 is inside a 40 MHz channel */
    CHECK_EQ(cedar_spur_harmonic_offset(2412, 20, 40, 1), -120);
    /* harmonic exactly at the centre gives 0 */
    CHECK_EQ(cedar_spur_harmonic_offset(2440, 10, 40, 1), 0);
    /* 80/3 MHz as 800/30: p = 72360 needs more than 16 bits;
     * lo = 72000, below = 24120 - 24000 = 120 */
    CHECK_EQ(cedar_spur_harmonic_offset(2412, 20, 800, 30), -120);
    /* 80/3 MHz: p = 7236, lo = 7200, below = 24120 - 24000 = 120;
     * above = 72800/3 - 24120 = 146 (truncated) */
    CHECK_EQ(cedar_spur_harmonic_offset(2412, 10, 80, 3), 0);
    CHECK_EQ(cedar_spur_harmonic_offset(2412, 20, 80, 3), -120);
}

/* spec/spur.md "Procedure" */
static void test_spur(void)
{
    fresh();
    phy.board.spur[0].num = 26;
    phy.board.spur[0].den = 1;
    phy.board.spur[0].en = (1u << 14) | 1u;         /* channel 1 only */
    phy.board.spur[1] = phy.board.spur[0];
    phy.board.spur[1].en = (1u << 14) | 2u;         /* channel 2 only */
    fake_set_reg(0x3ff5d014, 0xffffffff);
    fake_set_reg(0x3ff5d018, 0xffffffff);
    fake_set_reg(0x3ff5d01c, 0xffffffff);
    fake_set_reg(0x3ff5d020, 0xffffffff);
    fake_set_reg(0x3ff5cc48, 20u << 24);

    cedar_rom25_spur_coef_cfg(&phy, 1, 2412, 0);

    CHECK_EQ(fake_count_op(OP_XTAL), 0);
    CHECK_EQ(fake_reg(0x3ff5d014), 0xffffdfff);
    CHECK_EQ(fake_count_op(OP_ROM24), 1);
    CHECK_EQ(fake_at(2)->op, OP_ROM24);
    CHECK_EQ(fake_at(2)->a[0], 1);
    CHECK_EQ(fake_at(2)->a[1], 614);                /* 60*1024/100 */
    CHECK_EQ(fake_reg(0x3ff5d018), 0xffffffff);     /* left to ROM */
    CHECK_EQ(fake_reg(0x3ff5d01c), 0xffffdfff);     /* wrong channel */
    CHECK_EQ(fake_reg(0x3ff5d020), 0xffffdfff);     /* empty source */
    /* (80 << 20) / 2412 = 34778 */
    CHECK_EQ(fake_reg(0x3ff5cc48), (20u << 24) | 34778u);
}

/* spec/synthesiser.md section 3; fake entry 11 clamps */
static void test_rx_cap_codes(void)
{
    uint8_t lna, vga;

    fresh();
    cedar_synth_rx_cap_codes(100, &lna, &vga);
    CHECK_EQ(lna, 9);       /* 2060 / 227 */
    CHECK_EQ(vga, 11);      /* 2329 / 207 */
    CHECK_EQ(fake_count(), 2);
    CHECK_EQ(fake_at(0)->op, OP_ROM11);
    CHECK_EQ(fake_at(0)->a[0], 9);
    CHECK_EQ(fake_at(0)->a[1], 15);
    CHECK_EQ(fake_at(0)->a[2], 0);
    cedar_synth_rx_cap_codes(0, &lna, &vga);
    CHECK_EQ((int32_t)fake_at(2)->a[0], -1);    /* -340/227 truncates */
    CHECK_EQ(lna, 0);
    CHECK_EQ(vga, 0);
    cedar_synth_rx_cap_codes(255, &lna, &vga);
    CHECK_EQ(fake_at(4)->a[0], 25);
    CHECK_EQ(fake_at(5)->a[0], 28);
    CHECK_EQ(lna, 15);
    CHECK_EQ(vga, 15);
}

/* spec/synthesiser.md section 2 */
static void test_load_channel(void)
{
    fresh();
    fake_set_mem(36, 0x44332164);   /* code 12, word 0: B[16] = 100 */
    fake_set_mem(37, 0x88776655);
    fake_set_mem(38, 0xccbbaa99);
    phy.chan_src_map[0] = 16;
    phy.chan_src_map[1] = 27;
    phy.chan_src_map[2] = 15;       /* keeps its value */
    phy.chan_src_map[3] = 31;       /* wraps: byte 3 of the third word */
    phy.chan_src_map[4] = 24;       /* byte 0 of the third word */
    phy.chan_src_map[5] = 21;       /* byte 1 of the second word */
    phy.chan_src_map[10] = 20;      /* overwritten by step 4 anyway */
    phy.chan_data[2] = 0x5a;
    phy.chan_data[9] = 0xa5;
    phy.chan_data[10] = 0x77;
    phy.chan_data[11] = 0xee;       /* beyond D[0..10]: not written */

    cedar_synth_load_channel(&phy, 12);

    CHECK_EQ(phy.chan_data[0], 0x64);
    CHECK_EQ(phy.chan_data[1], 0xcc);
    CHECK_EQ(phy.chan_data[2], 0x5a);
    CHECK_EQ(phy.chan_data[9], 0xa9);
    CHECK_EQ(phy.chan_data[10], 0xab);  /* high nibble from D[9] */
    CHECK_EQ(fake_reg(0x3ff4e130), 0xcc5acc64);
    CHECK_EQ(fake_reg(0x3ff4e134), 0x00006699);
    CHECK_EQ(fake_reg(0x3ff4e138), 0x00aba900);
    /* 3 x (address RMW + MRD read), 2 x entry 11, 11 x RMW */
    CHECK_EQ(fake_count(), 9 + 2 + 22);
    check_write(1, REG_FSW, 36);
    check_read(2, 0x3ff4e0c0);
    check_write(7, REG_FSW, 38);
}

/* spec/synthesiser.md section 4 */
static void test_cap_correct(void)
{
    uint8_t cap = 0;

    fresh();
    fake_set_mem(36, 0x10abcd20);
    CHECK_EQ(cedar_synth_cap_correct(12, true, &cap), 0);  /* not valid */
    CHECK_EQ(fake_count(), 1);

    fake_set_i2c(0x62, 0, 0x80);
    CHECK_EQ(cedar_synth_cap_correct(12, true, &cap), 0);  /* no flags */
    CHECK_EQ(fake_mem(36), 0x10abcd20);

    fake_set_i2c(0x62, 5, 0x01);
    CHECK_EQ(cedar_synth_cap_correct(12, true, &cap), 1);
    CHECK_EQ(cap, 0x21);
    CHECK_EQ(fake_mem(36), 0x11abcd21);
    CHECK_EQ(fake_reg(0x3ff4e130), 0x2100);
    /* the two calls above: 1 and 2 I2C reads.  This one: 2 I2C reads,
     * select (2), MRD read, MWR write, two strobes (4), CHD0 (2) */
    CHECK_EQ(fake_count(), 3 + 2 + 2 + 1 + 1 + 4 + 2);
    check_write(6, REG_FSW, 36);
    check_read(7, 0x3ff4e0c0);
    check_write(8, 0x3ff4e148, 0x11abcd21);
    check_write(10, REG_FSW, 36 | (1u << 9));
    check_write(12, REG_FSW, 36);

    fake_set_i2c(0x62, 5, 0x03);            /* bit 1 has priority */
    fake_set_reg(0x3ff4e130, 0);
    CHECK_EQ(cedar_synth_cap_correct(12, false, &cap), -1);
    CHECK_EQ(cap, 0x20);
    CHECK_EQ(fake_mem(36), 0x10abcd20);
    CHECK_EQ(fake_reg(0x3ff4e130), 0);      /* not a Wi-Fi channel */

    fake_set_mem(36, 0x00000000);           /* wraps mod 256 */
    CHECK_EQ(cedar_synth_cap_correct(12, false, &cap), -1);
    CHECK_EQ(fake_mem(36), 0xff0000ff);
}

/* spec/synthesiser.md section 5 */
static void test_freq_correct(void)
{
    fresh();
    fake_set_mem(37, 0xab000010);           /* channel 1, word 1 */
    fake_set_mem(253, 0x00fffffe);          /* channel 14, word 1 */
    fake_set_mem(1, 0x00000100);            /* code 0: not Wi-Fi */
    phy.wifi_channels_only = true;

    cedar_synth_freq_correct(&phy, 4, 0);   /* (9*4)>>2 = 9 */
    CHECK_EQ(phy.freq_corr_applied, 9);
    CHECK_EQ(fake_mem(37), 0xab000019);
    CHECK_EQ(fake_mem(253), 0x01000007);    /* carry not masked */
    CHECK_EQ(fake_mem(1), 0x00000100);
    /* 14 entries x (select 2, MRD read 1, MWR write 1, strobes 4) */
    CHECK_EQ(fake_count(), 14 * 8);

    fake_reset();
    fake_set_mem(1, 0x00000100);
    cedar_synth_freq_correct(&phy, 4, 0);   /* already applied */
    CHECK_EQ(fake_count(), 0);

    phy.wifi_channels_only = false;
    cedar_synth_freq_correct(&phy, 4, 1);   /* (27*4)>>3 = 13 */
    CHECK_EQ(phy.freq_corr_applied, 13);
    CHECK_EQ(fake_mem(1), 0x00000104);
    CHECK_EQ(fake_count(), 85 * 8);

    cedar_synth_freq_correct(&phy, -1, 0);  /* (-9)>>2 = -3 */
    CHECK_EQ(phy.freq_corr_applied, -3);
    CHECK_EQ(fake_mem(1), 0x000000f4);      /* 0x104 - 16 */
}

/* spec/channel_change.md section 6 */
static void test_hw_switch(void)
{
    fresh();
    cedar_hw_freq_switch_off();
    check_read(0, 0x3ff4e168);
    check_write(2, REG_FSW, 1u << 25);
    check_write(4, REG_FSW, 1u << 25);
    CHECK_EQ(fake_at(5)->op, OP_DELAY);
    CHECK_EQ(fake_at(5)->a[0], 2);
    CHECK_EQ(fake_count(), 6);

    fake_reset();
    fake_set_reg(REG_FSW, 1u << 25);
    cedar_hw_freq_switch_on(&phy);
    check_write(1, REG_FSW, 0);
    check_write(3, 0x3ff5c07c, 0x009c0000);
    CHECK_EQ(fake_count(), 4);

    fake_reset();
    fake_set_reg(REG_FSW, 1u << 25);
    phy.keep_hw_switch_off = true;
    cedar_hw_freq_switch_on(&phy);
    CHECK_EQ(fake_count(), 2);
    CHECK_EQ(fake_reg(REG_FSW), 1u << 25);
}

/* spec/channel_change.md section 4: channel code and frequency */
static void test_retune(void)
{
    static const struct { int8_t ch; uint8_t code; uint16_t f; } t[] = {
        { 1, 12, 2412 }, { 13, 72, 2472 }, { 14, 84, 2484 },
    };

    for (unsigned i = 0; i < 3; i++) {
        /* hardware-driven retune */
        fresh();
        phy.cal.done_flags = CEDAR_CAL_FLAG_SYNTH_DATA;
        fake_set_reg(REG_BBSEL, 1u << 29);
        CHECK_EQ(cedar_synth_retune(&phy, t[i].ch, 0, 0), t[i].f);
        CHECK_EQ(fake_reg(REG_FSW) & 0xff, 2u * t[i].code);
        check_read(0, REG_BBSEL);
        check_read(1, 0x3ff4e168);
        check_write(3, REG_FSW, 3u * t[i].code);
        CHECK_EQ(phy.sw_retune_active, 0);

        /* software retune; I2C reg 0 bit 7 clear: one lock pass */
        fresh();
        phy.cal.done_flags = CEDAR_CAL_FLAG_SYNTH_DATA;
        fake_set_reg(REG_FSW, 0x00a50000);  /* [19:16]=5, [23:20]=10 */
        CHECK_EQ(cedar_synth_retune(&phy, t[i].ch, 0, 0), t[i].f);
        /* fields restored, mode 0, code left in [7:0], switching on */
        CHECK_EQ(fake_reg(REG_FSW) & 0x1bff01ff, 0x00a50000 | 2u * t[i].code);
        CHECK_EQ(fake_reg(0x3ff5c07c), 0x009c0000);
        CHECK_EQ(fake_count_op(OP_I2C_READ_MASK), 1);
        CHECK_EQ(fake_count_op(OP_DELAY), 3);   /* 2 (off), 2, 40 */
    }

    /* invalid channel: one log call, channel 1 values */
    fresh();
    phy.cal.done_flags = CEDAR_CAL_FLAG_SYNTH_DATA;
    fake_set_reg(REG_BBSEL, 1u << 29);
    CHECK_EQ(cedar_synth_retune(&phy, 15, 0, 0), 2412);
    CHECK_EQ(fake_at(0)->op, OP_LOG);
    CHECK_EQ(fake_reg(REG_FSW) & 0xff, 24);

    /* flag bit 4 clear: ROM entry 61 and nothing else */
    fresh();
    CHECK_EQ(cedar_synth_retune(&phy, 6, 1, -3), 0x6161);
    CHECK_EQ(fake_count(), 1);
    CHECK_EQ(fake_at(0)->op, OP_ROM61);
    CHECK_EQ(fake_at(0)->a[0], 6);
    CHECK_EQ(fake_at(0)->a[1], 1);
    CHECK_EQ((int32_t)fake_at(0)->a[2], -3);
}

/* spec/channel_change.md section 5 step 10: lock loop termination */
static void test_lock_loop(void)
{
    /* "too low" stays set: the capacitor steps up on all 12 passes */
    fresh();
    fake_set_i2c(0x62, 0, 0x80);
    fake_set_i2c(0x62, 5, 0x01);
    fake_set_mem(36, 0x10000010);
    cedar_synth_sw_retune(&phy, 12, 0, 0);
    CHECK_EQ(fake_mem(36), 0x1c00001c);
    CHECK_EQ(fake_count_op(OP_DELAY), 1 + 2 * 12);
    CHECK_EQ(phy.sw_retune_active, false);

    /* step 10.2: "done" only on the third read after start, so the
     * wait reads FSW three times (first, second, first) */
    fresh();
    fake_set_fsw_done_after(3);
    cedar_synth_sw_retune(&phy, 12, 0, 0);
    {
        size_t i = 0, delays = 0;

        for (; i < fake_count(); i++)
            if (fake_at(i)->op == OP_DELAY && ++delays == 2)
                break;
        check_write(i - 1, REG_FSW, (2u << 27) | (1u << 25) | (1u << 8) | 24);
        check_read(i + 1, REG_FSW);
        check_read(i + 2, REG_FSW);
        check_read(i + 3, REG_FSW);
        check_read(i + 4, REG_FSW);         /* of the bit 8 <- 0 update */
        CHECK_EQ(fake_at(i + 5)->op, OP_WRITE);
        CHECK_EQ(fake_at(i + 6)->op, OP_DELAY);
        CHECK_EQ(fake_at(i + 6)->a[0], 40);
    }
    /* step 2: the first two calls are the two saving reads of FSW,
     * then the wait of section 6 reads FST */
    check_read(0, REG_FSW);
    check_read(1, REG_FSW);
    check_read(2, 0x3ff4e168);

    /* hold Wi-Fi channel: hardware switching stays off */
    fresh();
    phy.hold_wifi_channel = true;
    cedar_synth_sw_retune(&phy, 12, 0, 0);
    CHECK_EQ(fake_reg(REG_FSW) & (1u << 25), 1u << 25);
    CHECK_EQ(fake_reg(0x3ff5c07c), 0);
}

/* spec/bandwidth.md */
static void test_bandwidth(void)
{
    static const uint8_t reg20[6] = { 3, 4, 10, 1, 2, 9 };
    static const uint8_t val20[6] = { 38, 40, 16, 0xbc, 0xbc, 0x71 };
    static const uint8_t val40[6] = { 59, 60, 16, 0xbd, 0xc2, 0x31 };
    size_t n = 0;

    fresh();
    phy.cal.filter_cap[0] = 40;
    phy.cal.filter_cap[1] = 50;
    phy.cal.filter_cap[2] = 60;
    phy.cal.filter_cap[3] = 70;
    phy.cal.ht40 = 1;
    fake_set_reg(0x3ff00024, 0xffffffff);
    fake_set_reg(0x3ff5c450, 0xffffffff);

    cedar_bw_apply(&phy, 0);
    CHECK_EQ(phy.cal.ht40, 0);
    CHECK_EQ(fake_reg(0x3ff00024), 0xfffffff3);
    CHECK_EQ(fake_reg(0x3ff5c450), 0xfffffff3);
    CHECK_EQ(fake_reg(0x3ff5d030), 100);
    CHECK_EQ(fake_reg(0x3ff450f0), 100);
    CHECK_EQ(fake_reg(0x3ff5d000), 30u << 23);
    CHECK_EQ(fake_reg(0x3ff5103c), 980u << 11);
    for (size_t i = 0; i < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

        if (c->op != OP_I2C_WRITE)
            continue;
        CHECK_EQ(c->a[0], 0x67);
        CHECK_EQ(c->a[1], 1);
        CHECK_EQ(c->a[2], reg20[n]);
        CHECK_EQ(c->a[3], val20[n]);
        n++;
    }
    CHECK_EQ(n, 6);
    /* 1 RMW + 6 I2C + 3 RMW + read + RMW + 1 RMW */
    CHECK_EQ(fake_count(), 2 + 6 + 6 + 1 + 2 + 2);

    fake_reset();
    fake_set_reg(0x3ff450d0, 1u << 30);
    n = 0;
    cedar_bw_apply(&phy, 3);
    CHECK_EQ(phy.cal.ht40, 1);
    CHECK_EQ(fake_reg(0x3ff00024), 1u << 2);
    CHECK_EQ(fake_reg(0x60033c6c), 0);
    CHECK_EQ(fake_reg(0x3ff5cc0c), 1);
    CHECK_EQ(fake_reg(0x3ff5c450), 3u << 2);
    CHECK_EQ(fake_reg(0x3ff5d030), 135);
    CHECK_EQ(fake_reg(0x3ff450f0), 240);
    CHECK_EQ(fake_reg(0x3ff5d000), 20u << 23);
    CHECK_EQ(fake_reg(0x3ff5103c), 1020u << 11);
    for (size_t i = 0; i < fake_count(); i++) {
        const struct fake_call *c = fake_at(i);

        if (c->op != OP_I2C_WRITE)
            continue;
        CHECK_EQ(c->a[2], reg20[n]);
        CHECK_EQ(c->a[3], val40[n]);
        n++;
    }
    CHECK_EQ(n, 6);

    /* configuration 1: 20-in-40 select on, 20 MHz filter */
    fake_reset();
    cedar_bw_apply(&phy, 1);
    CHECK_EQ(phy.cal.ht40, 1);
    CHECK_EQ(fake_reg(0x60033c6c), 1u << 27);
    CHECK_EQ(fake_reg(0x3ff5d000), (20u << 23) | (1u << 6));
    CHECK_EQ(fake_i2c(0x67, 9), 0x71);
    CHECK_EQ(fake_reg(0x3ff5cc0c), 0);
}

/* spec/channel_change.md sections 7.1, 7.2, 7.3, 8 */
static void test_small_settings(void)
{
    uint8_t caps[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

    fresh();
    cedar_rom33_set_noise_floor(&phy, -400);        /* clamps to -392 */
    CHECK_EQ(fake_count(), 4);
    check_write(1, 0x3ff5c018, 0x278u << 5);
    check_write(3, 0x3ff5c018, (0x278u << 5) | 0x10);
    cedar_rom33_set_noise_floor(&phy, 0);           /* clamps to -352 */
    CHECK_EQ(fake_reg(0x3ff5c018), (0x2a0u << 5) | 0x10);
    cedar_rom33_set_noise_floor(&phy, -370);
    CHECK_EQ(fake_reg(0x3ff5c018), (0x28eu << 5) | 0x10);

    fresh();
    phy.board.rx_comp[0] = -4;
    phy.board.rx_comp[1] = 3;
    phy.board.bt_rx_offset[0] = 24;
    phy.board.bt_rx_offset[1] = 24;
    phy.cal.channel = 1;
    cedar_rx_gain_compensate(&phy, 0);
    CHECK_EQ(fake_reg(0x3ff5c02c), 0xfc);
    CHECK_EQ(fake_reg(0x3ff5c0a0), 0xfc000000);
    CHECK_EQ(fake_reg(0x3ff5c0d0), 2u << 9);        /* 24 - 4 - 18 */
    phy.cal.channel = 8;
    cedar_rx_gain_compensate(&phy, 1);
    CHECK_EQ(fake_reg(0x3ff5c02c), 4);
    CHECK_EQ(fake_reg(0x3ff5c0d0), 10u << 9);       /* 24 + 4 - 18 */

    fresh();
    cedar_rom91_set_txcap_reg(caps, 6);             /* group 1: 3, 4, 5 */
    CHECK_EQ(fake_count(), 2);
    CHECK_EQ(fake_at(0)->op, OP_I2C_WRITE);
    CHECK_EQ(fake_at(0)->a[0], 0x6b);
    CHECK_EQ(fake_at(0)->a[1], 2);
    CHECK_EQ(fake_at(0)->a[2], 1);
    CHECK_EQ(fake_at(0)->a[3], 0x63);
    CHECK_EQ(fake_at(1)->a[2], 2);
    CHECK_EQ(fake_at(1)->a[3], 0x54);
    cedar_rom91_set_txcap_reg(caps, 14);            /* group 3: 9, 10, 11 */
    CHECK_EQ(fake_at(2)->a[3], 0x69);
    CHECK_EQ(fake_at(3)->a[3], 0xba);
    cedar_rom91_set_txcap_reg(caps, 3);             /* group 0 */
    CHECK_EQ(fake_at(4)->a[3], 0x60);

    fresh();
    fake_set_reg(0x3ff00024, 0x0c);
    cedar_bb_reset();
    CHECK_EQ(fake_count(), 5);
    check_write(1, 0x3ff00024, 0x0d);
    CHECK_EQ(fake_at(2)->op, OP_DELAY);
    CHECK_EQ(fake_at(2)->a[0], 1);
    check_write(4, 0x3ff00024, 0x0c);
}

/* spec/tx_power.md section 8 */
static void test_gain_mem(void)
{
    fresh();
    fake_set_reg(0x3ff45034, 0xfffc0000);
    cedar_rom13_write_gain_mem(0x11111111, 0x22222222, 110);
    CHECK_EQ(fake_count(), 8);
    check_write(0, 0x3ff45038, 0x22222222);
    check_write(2, 0x3ff45034, 0xfffc0000 | 0x16ef0);
    check_write(3, 0x3ff45038, 0x11111111);
    check_write(5, 0x3ff45034, 0xfffc0000 | 0x16e0f);
    check_write(7, 0x3ff45034, 0xfffc0000 | 0x06e0f);

    CHECK_EQ(cedar_rom67_txbbgain_to_index(0x20), 1);
    CHECK_EQ(cedar_rom67_txbbgain_to_index(0xa0), 2);
    CHECK_EQ(cedar_rom67_txbbgain_to_index(0x120), 3);
    CHECK_EQ(cedar_rom67_txbbgain_to_index(0x30), 4);
    CHECK_EQ(cedar_rom67_txbbgain_to_index(0), 0);
    CHECK_EQ(cedar_rom67_txbbgain_to_index(0x121), 0);

    /* index 3 row {1, 2, 0x40, 4}, IQ word 0 = 1:
     * A = 1<<12 | 2<<3 | 0x40>>6 | 1<<21 = 0x00201011
     * B = 4<<17 | 0x40<<26 (= 0) | 0x5f<<10 | (0x120>>6 & 0xff = 4)
     *     | (0x120 & 0x3f = 0x20)<<3 = 0x80000 | 0x17c00 | 4 | 0x100 */
    fresh();
    phy.cal.tx_dc[3][0] = 1;
    phy.cal.tx_dc[3][1] = 2;
    phy.cal.tx_dc[3][2] = 0x40;
    phy.cal.tx_dc[3][3] = 4;
    phy.cal.tx_iq[0] = 1;
    phy.cal.tx_iq[1] = 0x7ff;
    cedar_tx_gain_mem_write(&phy, 0x5f, 0x120);
    CHECK_EQ(fake_count(), 2 + 8 * 8);
    check_write(1, 0x3ff46000, 110u << 18);
    check_write(2, 0x3ff45038, 0x00097d04);
    check_write(5, 0x3ff45038, 0x00201011);
    check_write(2 + 7 * 8 + 2, 0x3ff45034, (117u << 8) + 0x100f0);
}

/* spec/tx_power.md section 9; reference is PA code 0x5f (gain 0) */
static void test_analog_select(void)
{
    uint16_t pa = 0x5f, bb = 0;

    CHECK_EQ(cedar_tx_analog_gain_select(0, &pa, &bb, true, 0), 0);
    CHECK_EQ(pa, 0x5f);         /* first below 0 is entry 3; select 2 */
    CHECK_EQ(bb, 0x120);

    pa = 0x5f;
    CHECK_EQ(cedar_tx_analog_gain_select(20, &pa, &bb, true, 0), 10);
    CHECK_EQ(pa, 0x7f);         /* entry 0 already below: select 0 */

    pa = 0x5f;
    bb = 0x55;
    CHECK_EQ(cedar_tx_analog_gain_select(-200, &pa, &bb, false, 0), -151);
    CHECK_EQ(pa, 0x00);         /* none below: entry 15 */
    CHECK_EQ(bb, 0x55);         /* untouched outside Wi-Fi mode */

    pa = 0x5f;
    CHECK_EQ(cedar_tx_analog_gain_select(-158, &pa, &bb, true, 0), -151);

    pa = 0x7f;                  /* reference 10: rel = gain - 10 */
    CHECK_EQ(cedar_tx_analog_gain_select(-10, &pa, &bb, true, 0), -10);
    CHECK_EQ(pa, 0x5f);
}

static void default_tx_setup(void)
{
    static const uint8_t targets[6] = { 78, 72, 66, 60, 56, 52 };
    static const uint8_t rates[8] = { 0, 1, 1, 2, 2, 3, 4, 5 };

    memcpy(phy.cal.level_target, targets, 6);
    memcpy(phy.board.rate_level, rates, 8);
    phy.cal.cal_pa_code = 0x5f;
    phy.cal.cal_bb_gain = 0x120;
    phy.cal.channel = 1;
}

/* spec/tx_power.md sections 2, 3, 5, 6.  Fake entry 99 with backoff 0
 * copies the calibrated targets, so T = {78, 72, 66, 60, 56, 52}. */
static void test_max_power(void)
{
    fresh();
    default_tx_setup();
    cedar_set_max_tx_power(&phy, 78);
    CHECK_EQ(phy.max_power, 78);
    CHECK_EQ(phy.floor_level, 0);
    CHECK_EQ(phy.effective_max_power, 78);
    CHECK_EQ(phy.tracking_disabled, false);
    CHECK_EQ(phy.cur_pa_code, 0x5f);
    CHECK_EQ(phy.limit_changed, true);
    CHECK_EQ(fake_count_op(OP_ROM99), 2);   /* section 5 and section 3 */
    CHECK_EQ(phy.class_level[7], 5);
    CHECK_EQ(phy.class_level[15], 5);
    CHECK_EQ(phy.class_level[16], 0);
    CHECK_EQ(phy.class_power[0], 78);
    CHECK_EQ(phy.class_power[5], 60);
    CHECK_EQ(phy.slot_gain[7], 6);          /* GT[0] + 6, attenuation 0 */
    /* section 6: q=0 holds IDX[5]=3 low, IDX[3]=2 high */
    CHECK_EQ(fake_reg(0x3ff4504c), 0x22223333);
    CHECK_EQ(fake_reg(0x3ff45050), 0x00001111);  /* IDX[1]=1, IDX[0]=0 */
    CHECK_EQ(fake_reg(0x3ff45054), 0x22224444);  /* IDX[6]=4, IDX[4]=2 */
    CHECK_EQ(fake_reg(0x3ff45058), 0x00001111);  /* IDX[2]=1, IDX[0]=0 */
    CHECK_EQ(fake_reg(0x3ff4505c), 0x11110000);  /* IDX 0,8 / 1,9 */
    CHECK_EQ(fake_reg(0x3ff45060), 0x22221111);
    CHECK_EQ(fake_reg(0x3ff45064), 0x33332222);
    CHECK_EQ(fake_reg(0x3ff45068), 0x55554444);
    /* section 7: base 0, x = 20, entry 0 selected (rel 10), delta -10;
     * DG = GT - 10 */
    CHECK_EQ(fake_reg(0x3ff46004), 0xf6f6f6f6);
    CHECK_EQ(fake_reg(0x3ff46008), 0xfcf6f6f6);
    CHECK_EQ(fake_reg(0x3ff460a0), 0);

    /* section 1 step 3: offset 2 and backoff low byte 5 (the high
     * byte is ignored) move every level by -3:
     * T = {75, 69, 63, 57, 53, 49} */
    fresh();
    default_tx_setup();
    phy.vdd_offset = 2;
    phy.user_backoff = 0x0105;
    cedar_set_max_tx_power(&phy, 78);
    CHECK_EQ(phy.floor_level, 0);
    CHECK_EQ(phy.effective_max_power, 75);
    CHECK_EQ(phy.class_power[0], 75);
    CHECK_EQ(phy.class_power[5], 57);
    CHECK_EQ(phy.class_power[7], 49);
    cedar_set_max_tx_power(&phy, 50);       /* below T[4] = 53 */
    CHECK_EQ(phy.floor_level, 5);
    CHECK_EQ(phy.tracking_disabled, 0);
    CHECK_EQ(phy.effective_max_power, 49);
    cedar_set_max_tx_power(&phy, 48);       /* below T[5] = 49, diff 1 */
    CHECK_EQ(phy.tracking_disabled, 1);
    CHECK_EQ(phy.effective_max_power, 41);

    fresh();
    default_tx_setup();
    cedar_set_max_tx_power(&phy, 60);
    CHECK_EQ(phy.floor_level, 3);
    CHECK_EQ(phy.effective_max_power, 60);
    CHECK_EQ(phy.class_level[0], 3);
    CHECK_EQ(phy.class_level[7], 5);
    CHECK_EQ(phy.class_level[16], 3);
    CHECK_EQ(phy.class_power[0], 60);

    fresh();
    default_tx_setup();
    cedar_set_max_tx_power(&phy, 59);       /* below T[3] */
    CHECK_EQ(phy.floor_level, 4);
    CHECK_EQ(phy.effective_max_power, 56);

    fresh();
    default_tx_setup();
    cedar_set_max_tx_power(&phy, 48);       /* diff 4: first row */
    CHECK_EQ(phy.floor_level, 5);
    CHECK_EQ(phy.tracking_disabled, true);
    CHECK_EQ(phy.cur_pa_code, 0x5e);
    CHECK_EQ(phy.effective_max_power, 44);

    fresh();
    default_tx_setup();
    cedar_set_max_tx_power(&phy, 8);        /* diff 44: "< 45" row */
    CHECK_EQ(phy.cur_pa_code, 0x55);
    CHECK_EQ(phy.effective_max_power, 8);

    fresh();
    default_tx_setup();
    cedar_set_max_tx_power(&phy, -40);      /* diff 92: last row */
    CHECK_EQ(phy.cur_pa_code, 0x50);
    CHECK_EQ(phy.effective_max_power, -40);

    /* gain forced: slot selection written, gain registers untouched */
    fresh();
    default_tx_setup();
    phy.gain_forced = true;
    cedar_tx_digital_gain(&phy, 1);
    CHECK_EQ(fake_reg(0x3ff4504c), 0x22223333);
    CHECK_EQ(fake_reg(0x3ff46004), 0);
    CHECK_EQ(fake_count_op(OP_ROM11), 8);
    CHECK_EQ(fake_count_op(OP_DELAY), 0);

    /* long range */
    fresh();
    default_tx_setup();
    phy.long_range = true;
    cedar_tx_digital_gain(&phy, 1);
    CHECK_EQ(fake_reg(0x3ff4504c), 0x77773333);
    CHECK_EQ(fake_reg(0x3ff45050), 0x00007777);
}

/* spec/tx_power.md section 4 */
static void test_limits(void)
{
    /* mode 2, channel 1: a[1] = 0x32 -> L0 = 2, L1 = 3, L2 = 0 */
    fresh();
    default_tx_setup();
    phy.board.limit_mode = 2;
    phy.board.limit_20_first[0] = 0x32;
    cedar_tx_digital_gain(&phy, 1);
    CHECK_EQ(phy.class_level[0], 2);
    CHECK_EQ(phy.class_power[0], 66);
    CHECK_EQ(phy.class_level[5], 3);        /* already lower power */
    CHECK_EQ(phy.class_level[8], 0);        /* L2 = 0: unchanged */
    CHECK_EQ(phy.class_level[15], 6);       /* 5 becomes 6 for i >= 8 */
    CHECK_EQ(phy.class_level[16], 3);
    CHECK_EQ(phy.class_power[16], 60);
    CHECK_EQ(phy.slot_gain[7], 6);

    /* mode 3, channel 6: c[6] = 7 -> L0 = 7 (2 dB under level 5),
     * a[6] = 99 -> L1 capped at 25, n = 3 -> L2 = w[3] = 4 */
    fresh();
    default_tx_setup();
    phy.board.limit_mode = 3;
    phy.board.limit_20_second[5] = 7;
    phy.board.limit_20_first[5] = 99;
    phy.board.limit_40_first[3] = 4;
    cedar_tx_digital_gain(&phy, 6);
    CHECK_EQ(phy.class_level[0], 5);
    CHECK_EQ(phy.class_power[0], 44);       /* 52 - 8 */
    CHECK_EQ(phy.slot_gain[5], -8);
    CHECK_EQ(phy.class_level[8], 4);
    CHECK_EQ(phy.class_power[8], 56);
    CHECK_EQ(phy.class_level[15], 6);
    CHECK_EQ(phy.slot_gain[6], 0);          /* copy made before limits */
    CHECK_EQ(phy.class_power[16], (uint8_t)(52 - 80));
    CHECK_EQ(phy.slot_gain[7], 6 - 80);

    /* mode 2, centre channel 3 with configuration 2: L0, L1 from
     * channel 1, L2 from nibble 0 of w */
    fresh();
    default_tx_setup();
    phy.board.limit_mode = 2;
    phy.cal.bw_cfg = 2;
    phy.board.limit_20_first[0] = 0x12;
    phy.board.limit_20_first[2] = 0x55;
    phy.board.limit_40_first[0] = 0x43;
    cedar_tx_digital_gain(&phy, 3);
    CHECK_EQ(phy.class_level[0], 2);
    CHECK_EQ(phy.class_level[16], 1);
    CHECK_EQ(phy.class_level[8], 3);
}

/* spec/rx_gain.md "Rewrite on channel change" */
static void test_rx_gain(void)
{
    fresh();
    phy.cal.rx_gain_max = 25;               /* 26 entries, first = 2 */
    phy.cal.channel = 6;
    phy.rf_dc[25] = 0x00120034;             /* CH[6] */
    phy.bb_dc[0] = 0x00560078;
    phy.bb_dc[3] = 0x80000001;
    phy.cal.rx_iq[0] = 0xf923;              /* low 11 bits: 0x123 */
    phy.cal.rx_iq[3] = 0x7ff;

    cedar_rx_gain_rewrite_top(&phy);

    CHECK_EQ(fake_count(), 24 * 8);
    /* entry 2: e = 0, code = 0x5c00, bh = 0x56, bl = 0x78, c = 0 */
    check_write(0, 0x3ff45038, 0x0d0f048c);
    check_write(2, 0x3ff45034, (2u << 8) + 0x100f0);
    check_write(3, 0x3ff45038, 0xb800122b);
    /* entry 25: e = 23, q = 3, r = 5, code = (13*8+5) | 0x5c00 =
     * 0x5c6d; bits [7:3] = 01101 -> c = 3; bh = 0x8000, bl = 1.
     * A = 0x5c6d<<17 + 0x12<<8 + 0x4000 = 0xb8da0000 + 0x1200 + 0x4000
     * B = 0x34<<22 + (0x8000<<31 = 0) + 1<<13 + 0x7ff<<2 */
    check_write(23 * 8, 0x3ff45038, 0x0d000000 + 0x2000 + 0x1ffc);
    check_write(23 * 8 + 3, 0x3ff45038, 0xb8da5200);
    check_write(23 * 8 + 2, 0x3ff45034, (25u << 8) + 0x100f0);
}

/* spec/channel_change.md section 9 */
static void test_ch14_filter(void)
{
    fresh();
    default_tx_setup();
    phy.cal.filter_cap[0] = 40;
    phy.cal.filter_cap[2] = 60;
    fake_set_i2c(0x67, 3, 0x80);
    cedar_ch14_filter(&phy, true);
    CHECK_EQ(fake_reg(0x3ff5c400), 1u << 13);
    CHECK_EQ(fake_i2c(0x67, 3), 0x80 | 76);
    CHECK_EQ(fake_i2c(0x67, 4), 78);
    CHECK_EQ(phy.max_power, 48);
    CHECK_EQ(fake_at(2)->op, OP_I2C_WRITE_MASK);
    CHECK_EQ(fake_at(2)->a[3], 6);
    CHECK_EQ(fake_at(2)->a[4], 0);

    cedar_ch14_filter(&phy, false);
    CHECK_EQ(fake_reg(0x3ff5c400), 3u << 13);
    CHECK_EQ(fake_i2c(0x67, 3), 0x80 | 38);
    CHECK_EQ(fake_i2c(0x67, 4), 40);
    CHECK_EQ(phy.max_power, 78);

    phy.cal.ht40 = 1;
    cedar_ch14_filter(&phy, false);
    CHECK_EQ(fake_i2c(0x67, 3), 0x80 | 59);
    CHECK_EQ(fake_i2c(0x67, 4), 60);
}

/* spec/init_data.md, with the documented defaults */
static void test_init_data(void)
{
    uint8_t p[CEDAR_INIT_DATA_LEN];
    static const uint8_t spur2[5] = { 0x01, 0x90, 0x03, 0xc0, 0x05 };

    memset(p, 0, sizeof(p));
    p[0] = 3;
    p[1] = 3;
    p[32] = (uint8_t)-4; p[33] = (uint8_t)-4; p[34] = (uint8_t)-2;
    p[35] = p[36] = p[37] = (uint8_t)-16;
    p[41] = p[42] = p[43] = 24;
    p[44] = 78; p[49] = 52;
    p[50] = 0; p[57] = 5;
    p[61] = 2;
    p[62] = 0x11; p[75] = 0x22;
    p[76] = 0x33; p[80] = 0x44;
    p[82] = 0x55; p[85] = 0x66;
    memcpy(&p[95], spur2, 5);
    p[105] = 1; p[106] = (uint8_t)-7;
    p[107] = 0x77; p[120] = 0x88;

    fresh();
    fake_set_xtal(26);
    cedar_parse_init_data(&phy, p);
    CHECK_EQ(fake_count(), 1);
    CHECK_EQ(fake_at(0)->op, OP_XTAL);
    CHECK_EQ(phy.board.version, 3);
    CHECK_EQ(phy.board.xtal_sel, 1);
    CHECK_EQ(phy.board.rx_comp[2], -2);
    CHECK_EQ(phy.board.rx_comp_second[0], -20);
    CHECK_EQ(phy.board.rx_comp_second[2], -18);
    CHECK_EQ(phy.board.rx_comp_third[1], -30);
    CHECK_EQ(phy.board.bt_rx_offset[2], 24);
    CHECK_EQ(phy.board.target_power[0], 78);
    CHECK_EQ(phy.board.target_power[5], 52);
    CHECK_EQ(phy.board.rate_level[7], 5);
    CHECK_EQ(phy.board.limit_mode, 2);
    CHECK_EQ(phy.board.limit_20_first[0], 0x11);
    CHECK_EQ(phy.board.limit_20_first[13], 0x22);
    CHECK_EQ(phy.board.limit_40_first[0], 0x33);
    CHECK_EQ(phy.board.limit_40_first[4], 0x44);
    CHECK_EQ(phy.board.limit_40_second[0], 0x55);
    CHECK_EQ(phy.board.limit_40_second[3], 0x66);
    CHECK_EQ(phy.board.limit_20_second[0], 0x77);
    CHECK_EQ(phy.board.limit_20_second[13], 0x88);
    CHECK_EQ(phy.board.spur[0].num, 0);
    CHECK_EQ(phy.board.spur[1].num, 400);
    CHECK_EQ(phy.board.spur[1].den, 3);
    CHECK_EQ(phy.board.spur[1].en, 0x4005);     /* top bit dropped */
    CHECK_EQ(phy.board.force_freq_offset_en, 1);
    CHECK_EQ(phy.board.force_freq_offset, -7);

    fake_reset();
    fake_set_xtal(24);
    cedar_parse_init_data(&phy, p);
    CHECK_EQ(phy.board.xtal_sel, 2);
    fake_set_xtal(40);
    cedar_parse_init_data(&phy, p);
    CHECK_EQ(phy.board.xtal_sel, 0);
    fake_reset();
    p[1] = 2;
    cedar_parse_init_data(&phy, p);
    CHECK_EQ(phy.board.xtal_sel, 2);
    CHECK_EQ(fake_count(), 0);
}

/* The last eight calls are the AGC enable sequence. */
static void check_ends_with_agc_enable(void)
{
    size_t n = fake_count();

    CHECK_EQ(fake_at(n - 8)->a[0], 0x3ff5c080);
    CHECK_EQ(fake_at(n - 6)->a[0], 0x3ff5c030);
    CHECK_EQ(fake_at(n - 4)->a[0], 0x3ff5c01c);
    CHECK_EQ(fake_at(n - 1)->op, OP_WRITE);
    CHECK_EQ(fake_at(n - 1)->a[0], 0x3ff5c038);
    CHECK_EQ((fake_reg(0x3ff5c01c) >> 16) & 0xff, 0x0c);
    CHECK_EQ(fake_reg(0x3ff5c080) & 1, 0);
}

/* spec/channel_change.md section 1, end to end */
static void test_set_channel(void)
{
    size_t i, enter = 0, leave = 0;

    fresh();
    default_tx_setup();
    phy.cal.done_flags = CEDAR_CAL_FLAG_SYNTH_DATA;
    phy.cal.rx_gain_max = 25;
    phy.cal.rx_noise = -380;
    phy.cal.bw_cfg = 0;
    phy.ch14_filter_en = true;

    cedar_set_channel(&phy, 6, 2);

    CHECK_EQ(phy.cal.channel, 6);
    CHECK_EQ(phy.cal.bw_cfg, 2);
    CHECK_EQ(phy.cal.ht40, 1);
    CHECK_EQ(phy.skip_power_detect_once, true);
    CHECK_EQ(fake_at(0)->op, OP_READ_RAW);
    CHECK_EQ(fake_at(0)->a[0], 0x60033c00);
    CHECK_EQ(fake_count_op(OP_READ_RAW), 1);
    /* AGC disable comes next, before the critical section */
    check_read(1, 0x3ff5c01c);
    CHECK_EQ(fake_at(9)->op, OP_CRIT_ENTER);
    check_read(10, REG_BBSEL);
    for (i = 0; i < fake_count(); i++) {
        if (fake_at(i)->op == OP_CRIT_ENTER)
            enter = i;
        if (fake_at(i)->op == OP_CRIT_EXIT) {
            leave = i;
            CHECK_EQ(fake_at(i)->a[0], 0xc0de0001);
        }
    }
    CHECK_EQ(fake_count_op(OP_CRIT_ENTER), 1);
    CHECK_EQ(fake_count_op(OP_CRIT_EXIT), 1);
    CHECK_EQ(enter < leave, 1);
    CHECK_EQ(fake_reg(REG_FSW) & 0xff, 2 * 37);     /* channel 6 */
    CHECK_EQ(fake_reg(0x3ff5c400), 3u << 13);       /* ch-14 filter off */
    CHECK_EQ(fake_reg(0x3ff00024) & 1, 0);          /* reset released */
    CHECK_EQ(fake_reg(0x3ff5c018), ((uint32_t)(-380 & 0x3ff) << 5) | 0x10);
    check_ends_with_agc_enable();

    /* same configuration again: bandwidth is not re-applied */
    fake_reset();
    cedar_set_channel(&phy, 6, 2);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 2);       /* TX capacitors only */

    /* "keep" re-applies the current configuration */
    fake_reset();
    cedar_set_channel(&phy, 6, 4);
    CHECK_EQ(phy.cal.bw_cfg, 2);
    CHECK_EQ(fake_count_op(OP_I2C_WRITE), 6 + 2);

    /* channel 14, hardware retune, filter on */
    fake_reset();
    fake_set_reg(REG_BBSEL, 1u << 29);
    cedar_set_channel(&phy, 14, 0);
    CHECK_EQ(phy.cal.channel, 14);
    CHECK_EQ(phy.cal.bw_cfg, 0);
    CHECK_EQ(fake_reg(REG_FSW) & 0xff, 168);
    CHECK_EQ(fake_reg(0x3ff5c400), 1u << 13);
    CHECK_EQ(phy.max_power, 48);
    check_ends_with_agc_enable();

    /* re-enable after sleep: no RX gain rewrite, no digital gain */
    fake_reset();
    phy.ch14_filter_en = false;
    phy.initialised = true;
    phy.reentry = true;
    cedar_set_channel(&phy, 1, 0);
    CHECK_EQ(fake_count_op(OP_ROM99), 0);
    CHECK_EQ(fake_reg(0x3ff45038), 0);
    check_ends_with_agc_enable();

    /* calibration flag clear: ROM retune, its frequency reaches the
     * spur configuration ((80 << 0) / 0x6161 = 0) */
    fresh();
    default_tx_setup();
    cedar_set_channel(&phy, 1, 0);
    CHECK_EQ(fake_count_op(OP_ROM61), 1);
    check_ends_with_agc_enable();
}

/* spec/state.md */
static void test_hybrid(void)
{
    static uint8_t cal[CEDAR_ORIG_CAL_BLOCK_LEN];
    static uint8_t board[CEDAR_ORIG_BOARD_BLOCK_LEN];
    static uint8_t rf_dc[34 * 4], bb_dc[4 * 4];
    uint8_t n_bb = 20, rf = 0x4c, pmax = 70, cur_gain[4] = { 0x5f, 0, 0x20, 1 };
    uint8_t chan = 0, idx[17], gt[8], tp[17], corr[2] = { 0xfd, 0xff };
    uint8_t foff[2] = { 0xfe, 0xff }, s[11], d[20], skip = 0, reentry = 1;
    struct cedar_orig_map map;

    memset(&map, 0, sizeof(map));
    memset(cal, 0, sizeof(cal));
    memset(board, 0, sizeof(board));
    memset(rf_dc, 0, sizeof(rf_dc));
    memset(bb_dc, 0, sizeof(bb_dc));
    memset(idx, 1, sizeof(idx));
    memset(gt, 2, sizeof(gt));
    memset(tp, 3, sizeof(tp));
    memset(s, 16, sizeof(s));
    memset(d, 4, sizeof(d));
    (void)chan;

    cal[0] = 0x10;
    cal[4 + 6] = 0xfe; cal[4 + 7] = 0xff;      /* backoff anchor 3 = -2 */
    cal[12 + 2 * 13] = 0x34; cal[12 + 2 * 13 + 1] = 0x12; /* DC[3][1] */
    cal[54] = 0xcd; cal[55] = 0xab;            /* TX IQ [1] */
    cal[58] = 0x11;                            /* RX IQ [1] */
    cal[64 + 11] = 0x0b;
    cal[78] = 0x84; cal[79] = 0xfe;            /* -380 */
    cal[81] = 11; cal[82] = 1; cal[83] = 3;
    cal[84 + 3] = 70;
    cal[90 + 5] = 52;
    cal[96 + 6 * 2 + 4] = 0xf0;                /* attenuation [2][4] = -16 */
    cal[176] = 25;
    cal[182] = 0xff; cal[183] = 0xff;
    cal[184] = 0xfb;
    cal[188] = 0x5f; cal[190] = 0x20; cal[191] = 0x01;
    board[1] = 2;
    board[2 + 1] = 0xfc;
    board[11 + 2] = 24;
    board[66] = 26; board[68] = 1; board[70] = 0x01; board[71] = 0x40;
    board[14] = 78; board[19] = 52;
    board[20 + 7] = 5;
    board[28] = 1; board[29] = 2; board[30] = 4;
    board[31] = 3;
    board[32] = 0x21; board[45] = 0x22;
    board[46] = 0x31; board[50] = 0x32;
    board[51] = 9;
    board[52] = 0x41; board[55] = 0x42;
    board[78] = 1; board[79] = 0xf9;
    board[80] = 0x51; board[93] = 0x52;
    rf_dc[4 * 20 + 2] = 0x12;                  /* CH[1] = 0x00120000 */
    bb_dc[4 * 3] = 0x78;

    map.cal_block = cal;
    map.board_block = board;
    map.rf_dc = rf_dc;
    map.bb_dc = bb_dc;
    map.rx_bb_entries = &n_bb;
    map.rx_top_rf_gain = &rf;
    map.max_power = &pmax;
    map.cur_gain = cur_gain;
    map.class_level = idx;
    map.slot_gain = gt;
    map.class_power = tp;
    map.freq_corr_applied = corr;
    map.freq_offset = foff;
    map.chan_src_map = s;
    map.chan_data = d;
    map.skip_power_detect = &skip;
    map.reentry = &reentry;

    fresh();
    cedar_hybrid_import(&phy, &map);
    CHECK_EQ(phy.cal.done_flags, 0x10);
    CHECK_EQ(phy.cal.backoff_anchor[3], -2);
    CHECK_EQ(phy.cal.tx_dc[3][1], 0x1234);
    CHECK_EQ(phy.cal.tx_iq[1], 0xabcd);
    CHECK_EQ(phy.cal.rx_iq[1], 0x11);
    CHECK_EQ(phy.cal.tx_cap[11], 0x0b);
    CHECK_EQ(phy.cal.rx_noise, -380);
    CHECK_EQ(phy.cal.channel, 11);
    CHECK_EQ(phy.cal.ht40, 1);
    CHECK_EQ(phy.cal.bw_cfg, 3);
    CHECK_EQ(phy.cal.filter_cap[3], 70);
    CHECK_EQ(phy.cal.level_target[5], 52);
    CHECK_EQ(phy.cal.tx_atten[2][4], -16);
    CHECK_EQ(phy.cal.rx_gain_max, 25);
    CHECK_EQ(phy.cal.track_atten, -1);
    CHECK_EQ(phy.cal.track_power, -5);
    CHECK_EQ(phy.cal.cal_pa_code, 0x5f);
    CHECK_EQ(phy.cal.cal_bb_gain, 0x120);
    CHECK_EQ(phy.board.xtal_sel, 2);
    CHECK_EQ(phy.board.rx_comp[1], -4);
    CHECK_EQ(phy.board.bt_rx_offset[2], 24);
    CHECK_EQ(phy.board.spur[1].num, 26);
    CHECK_EQ(phy.board.spur[1].den, 1);
    CHECK_EQ(phy.board.spur[1].en, 0x4001);
    CHECK_EQ(phy.board.target_power[0], 78);
    CHECK_EQ(phy.board.target_power[5], 52);
    CHECK_EQ(phy.board.rate_level[7], 5);
    CHECK_EQ(phy.board.dsss_override_en, 1);
    CHECK_EQ(phy.board.dsss_override[0], 2);
    CHECK_EQ(phy.board.dsss_override[1], 4);
    CHECK_EQ(phy.board.limit_mode, 3);
    CHECK_EQ(phy.board.limit_20_first[0], 0x21);
    CHECK_EQ(phy.board.limit_20_first[13], 0x22);
    CHECK_EQ(phy.board.limit_40_first[0], 0x31);
    CHECK_EQ(phy.board.limit_40_first[4], 0x32);
    CHECK_EQ(phy.board.pwdet_option, 9);
    CHECK_EQ(phy.board.limit_40_second[0], 0x41);
    CHECK_EQ(phy.board.limit_40_second[3], 0x42);
    CHECK_EQ(phy.board.force_freq_offset_en, 1);
    CHECK_EQ(phy.board.force_freq_offset, -7);
    CHECK_EQ(phy.board.limit_20_second[0], 0x51);
    CHECK_EQ(phy.board.limit_20_second[13], 0x52);
    CHECK_EQ(phy.rf_dc[20], 0x00120000);
    CHECK_EQ(phy.bb_dc[3], 0x78);
    CHECK_EQ(phy.rx_bb_entries, 20);
    CHECK_EQ(phy.rx_top_rf_gain, 0x4c);
    CHECK_EQ(phy.max_power, 70);
    CHECK_EQ(phy.cur_pa_code, 0x5f);
    CHECK_EQ(phy.cur_bb_gain, 0x120);
    CHECK_EQ(phy.class_level[16], 1);
    CHECK_EQ(phy.slot_gain[7], 2);
    CHECK_EQ(phy.class_power[16], 3);
    CHECK_EQ(phy.freq_corr_applied, -3);
    CHECK_EQ(phy.freq_offset, -2);
    CHECK_EQ(phy.chan_src_map[10], 16);
    CHECK_EQ(phy.chan_data[19], 4);
    CHECK_EQ(phy.reentry, true);
    CHECK_EQ(phy.ch14_max_power, 48);       /* null pointer: untouched */

    phy.cal.channel = 3;
    phy.cal.ht40 = 0;
    phy.cal.bw_cfg = 0;
    phy.max_power = -4;
    phy.cur_pa_code = 0x7a;
    phy.class_level[16] = 6;
    phy.slot_gain[7] = -9;
    phy.class_power[0] = 77;
    phy.freq_corr_applied = 258;
    phy.chan_data[9] = 0xa9;
    phy.skip_power_detect_once = true;
    cedar_hybrid_export(&phy, &map);
    CHECK_EQ(cal[81], 3);
    CHECK_EQ(cal[82], 0);
    CHECK_EQ(cal[83], 0);
    CHECK_EQ(cal[0], 0x10);                 /* not ours to write */
    CHECK_EQ(pmax, 0xfc);
    CHECK_EQ(cur_gain[0], 0x7a);
    CHECK_EQ(cur_gain[3], 1);
    CHECK_EQ(idx[16], 6);
    CHECK_EQ(gt[7], 0xf7);
    CHECK_EQ(tp[0], 77);
    CHECK_EQ(corr[0], 2);
    CHECK_EQ(corr[1], 1);
    CHECK_EQ(d[9], 0xa9);
    CHECK_EQ(skip, 1);
    CHECK_EQ(foff[0], 0xfe);                /* read-only for us */
}

/* spec/state.md copy-back rule: untouched bytes go back as they were,
 * flags an entry point sets or clears go back as 1 or 0. */
static void test_hybrid_copy_back(void)
{
    static uint8_t cal[CEDAR_ORIG_CAL_BLOCK_LEN];
    static uint8_t ref[CEDAR_ORIG_CAL_BLOCK_LEN];
    uint8_t skip = 0x9c, limit = 0x9c, track = 0x9c, retune = 0x9c;
    uint8_t reentry = 0x9c, init = 0x9c, pmax = 78, eff = 0x33;
    uint8_t gain[4] = { 0x5f, 0, 0x20, 1 };
    struct cedar_orig_map map;

    memset(&map, 0, sizeof(map));
    for (size_t i = 0; i < sizeof(cal); i++)
        cal[i] = (uint8_t)(0x40 + i);
    cal[0] = 0x10; cal[1] = cal[2] = cal[3] = 0;   /* flags: bit 4 */
    cal[81] = 3;                                    /* channel */
    cal[82] = 0x9c;                                 /* 40 MHz flag */
    cal[83] = 2;                                    /* configuration */
    cal[176] = 40;                                  /* RX gain maximum */
    memset(&cal[4], 0, 8);                          /* backoff anchors */
    cal[90] = 78; cal[91] = 72; cal[92] = 66;       /* level targets */
    cal[93] = 60; cal[94] = 56; cal[95] = 52;
    memcpy(ref, cal, sizeof(cal));
    map.cal_block = cal;
    map.skip_power_detect = &skip;
    map.limit_changed = &limit;
    map.tracking_disabled = &track;
    map.sw_retune_active = &retune;
    map.reentry = &reentry;
    map.initialised = &init;
    map.max_power = &pmax;
    map.effective_max_power = &eff;
    map.cur_gain = gain;

    /* nothing run: everything goes back untouched */
    fresh();
    cedar_hybrid_import(&phy, &map);
    cedar_hybrid_export(&phy, &map);
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(skip, 0x9c);
    CHECK_EQ(limit, 0x9c);
    CHECK_EQ(track, 0x9c);
    CHECK_EQ(retune, 0x9c);

    /* channel 6, same configuration, hardware retune, re-enable path:
     * only the channel and the skip flag are written */
    fresh();
    fake_set_reg(REG_BBSEL, 1u << 29);
    cedar_hybrid_import(&phy, &map);
    cedar_set_channel(&phy, 6, 2);
    cedar_hybrid_export(&phy, &map);
    ref[81] = 6;
    CHECK_EQ(memcmp(cal, ref, sizeof(cal)), 0);
    CHECK_EQ(cal[82], 0x9c);
    CHECK_EQ(skip, 1);
    CHECK_EQ(limit, 0x9c);
    CHECK_EQ(track, 0x9c);
    CHECK_EQ(retune, 0x9c);
    CHECK_EQ(reentry, 0x9c);
    CHECK_EQ(eff, 0x33);
    CHECK_EQ(gain[3], 1);

    /* software retune clears its flag; a new configuration sets the
     * 40 MHz flag to 0; set-maximum-power writes its flags as 1 / 0 */
    fresh();
    cedar_hybrid_import(&phy, &map);
    cedar_set_channel(&phy, 6, 0);
    cedar_set_max_tx_power(&phy, 78);
    cedar_hybrid_export(&phy, &map);
    CHECK_EQ(cal[82], 0);
    CHECK_EQ(cal[83], 0);
    CHECK_EQ(retune, 0);
    CHECK_EQ(limit, 1);
    CHECK_EQ(track, 0);
    CHECK_EQ(init, 0x9c);
}

/* spec/tx_power.md section 6 "Fixed": eight writes in order */
static void test_slot_fixed(void)
{
    fresh();
    cedar_tx_slot_select_fixed();
    CHECK_EQ(fake_count(), 8);
    check_write(0, 0x3ff4506c, 0xfedcba98);
    check_write(1, 0x3ff45070, 0xffffffff);
    check_write(3, 0x3ff45078, 0xffffffff);
    check_write(4, 0x3ff4503c, 0x77777777);
    check_write(7, 0x3ff45048, 0x77777777);
}

int main(void)
{
    test_agc();
    test_interp();
    test_harmonic();
    test_spur();
    test_rx_cap_codes();
    test_load_channel();
    test_cap_correct();
    test_freq_correct();
    test_hw_switch();
    test_retune();
    test_lock_loop();
    test_bandwidth();
    test_small_settings();
    test_gain_mem();
    test_analog_select();
    test_max_power();
    test_limits();
    test_rx_gain();
    test_ch14_filter();
    test_init_data();
    test_set_channel();
    test_hybrid();
    test_hybrid_copy_back();
    test_slot_fixed();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
