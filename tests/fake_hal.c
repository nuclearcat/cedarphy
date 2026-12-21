/*
 * Host model of the HAL.  Behaviour modelled, all of it taken from the
 * specs' descriptions of the hardware:
 *  - registers hold what was written; unknown registers read 0;
 *  - frequency memory (spec/synthesiser.md section 1): MRD reads the
 *    word at FSW[7:0]; a write that sets FSW bit 9 stores MWR there;
 *  - FSW reads back "done" (bit 31) while "start" (bit 8) is set, so
 *    that the lock loop terminates; a test can delay "done" by a
 *    number of reads;
 *  - internal I2C blocks are byte arrays.
 * ROM entries are stand-ins: entry 11 clamps (the behaviour the specs
 * assume), entry 99 subtracts the backoff, at most 24, from each
 * input, entry 61 returns a marker value.  Entries 17, 19, 52, 77 and
 * 94 follow spec/cal_tx_power.md section 1; the two detector ones
 * reach entry 76 as the table would, in the portable code.  Entries
 * 10, 69, 74 and 80 follow spec/cal_tx_dc_iq.md; 69 reaches entries 68
 * and 70 in the portable code likewise.  Entries 8, 50 and 85 to 89
 * follow spec/init_defaults.md 3.8 and spec/cal_rx.md section 4; 89
 * reaches the estimator, entries 81 and 82, in the portable code.  A
 * peripheral register is one
 * register under its 0x3ff4xxxx and its 0x6000xxxx address.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cedar_hal.h"
#include "cedar_phy.h"
#include "cedar_hooks.h"
#include "fake_hal.h"

#define MAX_CALLS 65536
#define MAX_REGS  1024

#define REG_FSW 0x3ff4e0c4u
#define REG_MRD 0x3ff4e0c0u
#define REG_MWR 0x3ff4e148u
#define REG_TIMER 0x60033c00u

static struct fake_call calls[MAX_CALLS];
static size_t n_calls;
static struct { uint32_t addr, value; } regs[MAX_REGS];
static size_t n_regs;
static uint32_t freq_mem[256];
static uint8_t i2c_regs[256][256];
static int xtal_mhz = 40;
static unsigned crit_depth;
static unsigned fsw_done_after;
static unsigned fsw_reads_since_start;
static uint32_t timer_now, timer_step;
static char last_print[256];
static int compare_result;
static uint32_t temp_sens_value;
static uint32_t (*read_hook)(uint32_t addr, uint32_t value);
static void (*write_hook)(uint32_t addr, uint32_t value);

static void record(enum fake_op op, uint32_t a0, uint32_t a1, uint32_t a2,
                   uint32_t a3, uint32_t a4, uint32_t a5)
{
    if (n_calls >= MAX_CALLS) {
        fprintf(stderr, "fake_hal: call log full\n");
        abort();
    }
    calls[n_calls].op = op;
    calls[n_calls].a[0] = a0;
    calls[n_calls].a[1] = a1;
    calls[n_calls].a[2] = a2;
    calls[n_calls].a[3] = a3;
    calls[n_calls].a[4] = a4;
    calls[n_calls].a[5] = a5;
    n_calls++;
}

void fake_reset(void)
{
    n_calls = 0;
    n_regs = 0;
    memset(freq_mem, 0, sizeof(freq_mem));
    memset(i2c_regs, 0, sizeof(i2c_regs));
    xtal_mhz = 40;
    crit_depth = 0;
    fsw_done_after = 0;
    fsw_reads_since_start = 0;
    timer_now = 0;
    timer_step = 0;
    last_print[0] = 0;
    compare_result = 0;
    temp_sens_value = 0;
    read_hook = NULL;
    write_hook = NULL;
}

void fake_set_write_hook(void (*fn)(uint32_t addr, uint32_t value))
{
    write_hook = fn;
}

void fake_set_temp_sens(uint32_t value)
{
    temp_sens_value = value;
}

void fake_set_read_hook(uint32_t (*fn)(uint32_t addr, uint32_t value))
{
    read_hook = fn;
}

size_t fake_count(void)
{
    return n_calls;
}

const struct fake_call *fake_at(size_t index)
{
    if (index >= n_calls) {
        fprintf(stderr, "fake_hal: call %zu out of range\n", index);
        abort();
    }
    return &calls[index];
}

size_t fake_count_op(enum fake_op op)
{
    size_t n = 0;

    for (size_t i = 0; i < n_calls; i++)
        n += calls[i].op == op;
    return n;
}

/* The peripherals appear twice in the address space: 0x6000xxxx is
 * the same register as 0x3ff4xxxx. */
static uint32_t canonical(uint32_t addr)
{
    if (addr >= 0x60000000u && addr < 0x60040000u)
        return addr - 0x60000000u + 0x3ff40000u;
    return addr;
}

uint32_t fake_reg(uint32_t addr)
{
    addr = canonical(addr);
    for (size_t i = 0; i < n_regs; i++)
        if (regs[i].addr == addr)
            return regs[i].value;
    return 0;
}

void fake_set_reg(uint32_t addr, uint32_t value)
{
    addr = canonical(addr);
    for (size_t i = 0; i < n_regs; i++) {
        if (regs[i].addr == addr) {
            regs[i].value = value;
            return;
        }
    }
    if (n_regs >= MAX_REGS) {
        fprintf(stderr, "fake_hal: register map full\n");
        abort();
    }
    regs[n_regs].addr = addr;
    regs[n_regs].value = value;
    n_regs++;
}

uint32_t fake_mem(uint8_t addr)
{
    return freq_mem[addr];
}

void fake_set_mem(uint8_t addr, uint32_t value)
{
    freq_mem[addr] = value;
}

uint8_t fake_i2c(uint8_t block, uint8_t reg)
{
    return i2c_regs[block][reg];
}

void fake_set_i2c(uint8_t block, uint8_t reg, uint8_t value)
{
    i2c_regs[block][reg] = value;
}

void fake_set_xtal(int mhz)
{
    xtal_mhz = mhz;
}

void fake_set_timer(uint32_t start, uint32_t step)
{
    timer_now = start;
    timer_step = step;
}

void fake_set_fsw_done_after(unsigned n_reads)
{
    fsw_done_after = n_reads;
}

static uint32_t model_read_plain(uint32_t addr)
{
    uint32_t v = fake_reg(addr);

    if (addr == REG_MRD)
        return freq_mem[fake_reg(REG_FSW) & 0xffu];
    if (addr == REG_TIMER) {
        v = timer_now;
        timer_now += timer_step;
        return v;
    }
    if (addr == REG_FSW && (v & (1u << 8))) {
        fsw_reads_since_start++;
        if (fsw_reads_since_start >= fsw_done_after)
            v |= 1u << 31;
    }
    return v;
}

static uint32_t model_read(uint32_t addr)
{
    uint32_t v = model_read_plain(addr);

    return read_hook ? read_hook(canonical(addr), v) : v;
}

uint32_t cedar_hal_reg_read(uint32_t addr)
{
    record(OP_READ, addr, 0, 0, 0, 0, 0);
    return model_read(addr);
}

uint32_t cedar_hal_reg_read_raw(uint32_t addr)
{
    record(OP_READ_RAW, addr, 0, 0, 0, 0, 0);
    return model_read(addr);
}

void cedar_hal_reg_write(uint32_t addr, uint32_t value)
{
    record(OP_WRITE, addr, value, 0, 0, 0, 0);
    if (addr == REG_FSW && (value & (1u << 9))
        && !(fake_reg(REG_FSW) & (1u << 9)))
        freq_mem[value & 0xffu] = fake_reg(REG_MWR);
    if (addr == REG_FSW && (value & (1u << 8))
        && !(fake_reg(REG_FSW) & (1u << 8)))
        fsw_reads_since_start = 0;
    fake_set_reg(addr, value);
    if (write_hook)
        write_hook(canonical(addr), value);
}

void cedar_hal_delay_us(uint32_t us)
{
    record(OP_DELAY, us, 0, 0, 0, 0, 0);
}

uint8_t cedar_hal_i2c_read(uint8_t block, uint8_t host, uint8_t reg)
{
    record(OP_I2C_READ, block, host, reg, 0, 0, 0);
    return i2c_regs[block][reg];
}

void cedar_hal_i2c_write(uint8_t block, uint8_t host, uint8_t reg,
                         uint8_t data)
{
    record(OP_I2C_WRITE, block, host, reg, data, 0, 0);
    i2c_regs[block][reg] = data;
}

static uint8_t i2c_mask(uint8_t msb, uint8_t lsb)
{
    return (uint8_t)((0xffu >> (7u - msb)) & (0xffu << lsb));
}

uint8_t cedar_hal_i2c_read_mask(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t msb, uint8_t lsb)
{
    record(OP_I2C_READ_MASK, block, host, reg, msb, lsb, 0);
    return (uint8_t)((i2c_regs[block][reg] & i2c_mask(msb, lsb)) >> lsb);
}

void cedar_hal_i2c_write_mask(uint8_t block, uint8_t host, uint8_t reg,
                              uint8_t msb, uint8_t lsb, uint8_t data)
{
    uint8_t mask = i2c_mask(msb, lsb);

    record(OP_I2C_WRITE_MASK, block, host, reg, msb, lsb, data);
    i2c_regs[block][reg] = (uint8_t)((i2c_regs[block][reg] & ~mask)
                                     | ((data << lsb) & mask));
}

int32_t cedar_hal_rom11_get_data_sat(int32_t value, int32_t upper,
                                     int32_t lower)
{
    record(OP_ROM11, (uint32_t)value, (uint32_t)upper, (uint32_t)lower,
           0, 0, 0);
    if (value > upper)
        return upper;
    return value < lower ? lower : value;
}

void cedar_hal_rom24_spur_write_one_tone(uint8_t notch, int coef)
{
    record(OP_ROM24, notch, (uint32_t)coef, 0, 0, 0, 0);
}

uint16_t cedar_hal_rom61_set_channel_freq(int8_t channel, uint8_t xtal_sel,
                                          int16_t freq_offset)
{
    record(OP_ROM61, (uint32_t)channel, xtal_sel, (uint32_t)freq_offset,
           0, 0, 0);
    return 0x6161;
}

void cedar_hal_rom99_target_power_add_backoff(uint8_t *out, uint8_t *in,
                                              int16_t backoff)
{
    record(OP_ROM99, (uint32_t)backoff, 0, 0, 0, 0, 0);
    if (backoff > 24)
        backoff = 24;
    for (unsigned i = 0; i < 6; i++)
        out[i] = (uint8_t)(in[i] - backoff);
}

uint32_t cedar_hal_enter_critical(void)
{
    record(OP_CRIT_ENTER, 0, 0, 0, 0, 0, 0);
    crit_depth++;
    return 0xc0de0000u + crit_depth;
}

void cedar_hal_exit_critical(uint32_t level)
{
    record(OP_CRIT_EXIT, level, 0, 0, 0, 0, 0);
    crit_depth--;
}

int cedar_hal_rtc_get_xtal(void)
{
    record(OP_XTAL, 0, 0, 0, 0, 0, 0);
    return xtal_mhz;
}

void cedar_hal_log(const char *msg)
{
    (void)msg;
    record(OP_LOG, 0, 0, 0, 0, 0, 0);
}

void cedar_hal_printf(const char *fmt, ...)
{
    va_list args;

    record(OP_PRINTF, 0, 0, 0, 0, 0, 0);
    va_start(args, fmt);
    (void)vsnprintf(last_print, sizeof(last_print), fmt, args);
    va_end(args);
}

const char *fake_last_print(void)
{
    return last_print;
}

/* Recorded only: the register write of a firmware without its own
 * set_xpd_sar is not modelled. */
void cedar_hal_set_xpd_sar(bool on)
{
    record(OP_XPD_SAR, on, 0, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------ */
/* ROM parallel bus helpers, modelled as spec/init_defaults.md section */
/* 3 describes them: sequences of the replaced entries.                */
/* ------------------------------------------------------------------ */

uint16_t cedar_hal_rom47_pbus_rd(uint8_t bus, uint8_t word)
{
    static const struct { uint8_t bus, word1; uint32_t addr; uint8_t shift; }
    where[] = {
        { 0, 1, 0x600060a8u, 9 }, { 0, 0, 0x600060a8u, 9 },
        { 1, 1, 0x600060a8u, 0 }, { 1, 0, 0x600060acu, 18 },
        { 2, 1, 0x600060acu, 9 }, { 2, 0, 0x600060acu, 0 },
        { 3, 1, 0x600060b0u, 18 }, { 3, 0, 0x600060b0u, 9 },
        { 4, 1, 0x600060b0u, 0 }, { 5, 1, 0x600060b4u, 0 },
    };

    for (size_t i = 0; i < sizeof(where) / sizeof(where[0]); i++)
        if (where[i].bus == bus && where[i].word1 == (word == 1))
            return (uint16_t)((cedar_hal_reg_read_raw(where[i].addr)
                               >> where[i].shift) & 0x1ffu);
    return 0;
}

void cedar_hal_rom49_pbus_workmode(void)
{
    cedar_rom43_pbus_force_mode(false);
}

void cedar_hal_rom51_pbus_xpd_rx_off(void)
{
    cedar_rom46_pbus_force_test(0, 1, 0);
    cedar_rom46_pbus_force_test(1, 1, 0);
    cedar_rom46_pbus_force_test(1, 2, 0);
}

void cedar_hal_rom53_pbus_xpd_tx_off(void)
{
    cedar_rom46_pbus_force_test(4, 1, 0);
    cedar_rom46_pbus_force_test(5, 1, 0);
    cedar_rom46_pbus_force_test(1, 1, 0);
    cedar_rom46_pbus_force_test(1, 2, 0);
    cedar_rom46_pbus_force_test(0, 1, 0);
}

void cedar_hal_rom52_pbus_xpd_rx_on(uint16_t bb)
{
    cedar_rom46_pbus_force_test(4, 1, 0);
    cedar_rom46_pbus_force_test(5, 1, 0);
    cedar_rom46_pbus_force_test(0, 1, 0x184);
    cedar_rom46_pbus_force_test(1, 1, 0x189);
    cedar_rom46_pbus_force_test(1, 2, bb);
}

void cedar_hal_rom55_pbus_set_dco(uint16_t *words)
{
    cedar_rom46_pbus_force_test(2, 1, words[0]);
    cedar_rom46_pbus_force_test(3, 1, words[1]);
    cedar_rom46_pbus_force_test(2, 2, words[2]);
    cedar_rom46_pbus_force_test(3, 2, words[3]);
}

void cedar_hal_rom50_pbus_set_rxgain(uint32_t code)
{
    uint16_t r = cedar_hal_rom47_pbus_rd(0, 1);
    uint32_t w2 = (code & 7u) << 6;

    for (unsigned bit = 3; bit <= 8; bit++)
        w2 |= ((code >> bit) & 1u) << (8 - bit);
    cedar_rom46_pbus_force_test(1, 2, (uint16_t)w2);
    cedar_rom46_pbus_force_test(0, 1,
                                (uint16_t)((r & 0x185u)
                                           | ((code >> 10) & 1u) << 1
                                           | ((code >> 11) & 15u) << 3));
}

void cedar_hal_rom8_set_loopback_gain(uint16_t pa, uint16_t chain_en,
                                      uint16_t bb)
{
    cedar_rom46_pbus_force_test(4, 1, 127);
    cedar_rom46_pbus_force_test(5, 1, pa);
    cedar_rom46_pbus_force_test(0, 1, chain_en);
    cedar_rom46_pbus_force_test(1, 1, 0x1f9);
    cedar_rom46_pbus_force_test(1, 2, bb);
}

/* ------------------------------------------------------------------ */
/* ROM routines of the baseband init, modelled step by step as         */
/* spec/init_baseband.md section 8 and spec/init_entry.md 4.3 give     */
/* them.  They address registers through the 0x6001xxxx view with      */
/* plain loads; the fake keeps that view as cells of its own.          */
/* ------------------------------------------------------------------ */

static void raw_field(uint32_t addr, unsigned msb, unsigned lsb, uint32_t v)
{
    uint32_t mask = (msb - lsb == 31 ? 0xffffffffu
                                     : ((1u << (msb - lsb + 1)) - 1u)) << lsb;

    cedar_hal_reg_write(addr, (cedar_hal_reg_read_raw(addr) & ~mask)
                              | ((v << lsb) & mask));
}

#define REG_TONE1 0x600060b8u
#define REG_TONE2 0x600060bcu
#define REG_TSTEP 0x600050a8u

void cedar_hal_rom17_start_tx_tone_step(uint8_t en1, int16_t step1,
                                        uint8_t att1, uint8_t en2,
                                        int16_t step2, uint8_t att2)
{
    uint32_t n1 = (uint8_t)(0u - att1), n2 = (uint8_t)(0u - att2);
    uint32_t s1, s2, v;

    if (cedar_hal_reg_read_raw(REG_TONE1) & (1u << 29)) {
        v = cedar_hal_reg_read_raw(REG_TSTEP);
        cedar_hal_reg_write(REG_TSTEP, (v & ~3u) | ((uint32_t)step1 & 3u));
        v = cedar_hal_reg_read_raw(REG_TSTEP);
        cedar_hal_reg_write(REG_TSTEP,
                            (v & ~0xcu) | (((uint32_t)step2 & 3u) << 2));
        s1 = (uint32_t)(step1 >= 0 ? step1 >> 2 : ~(~step1 >> 2))
             & 0x0fffffffu;
        s2 = (uint32_t)(step2 >= 0 ? step2 >> 2 : ~(~step2 >> 2))
             & 0x0fffffffu;
    } else {
        s1 = (uint32_t)(int32_t)step1 & 0x0fffffffu;
        s2 = (uint32_t)(int32_t)step2 & 0x0fffffffu;
    }
    v = cedar_hal_reg_read_raw(REG_TONE1);
    cedar_hal_reg_write(REG_TONE1, (v & 0xf0000000u) | s1
                                   | (uint32_t)en1 << 18 | n1 << 10);
    v = cedar_hal_reg_read_raw(REG_TONE2);
    cedar_hal_reg_write(REG_TONE2, (v & 0xf0000000u) | s2
                                   | (uint32_t)en2 << 18 | n2 << 10);
}

void cedar_hal_rom19_stop_tx_tone(int which)
{
    uint32_t addr = which == 1 ? REG_TONE1 : which == 2 ? REG_TONE2
                    : which == 3 ? 0x600060c4u : 0;

    if (addr)
        cedar_hal_reg_write(addr,
                            cedar_hal_reg_read_raw(addr) & ~(1u << 18));
}

void cedar_hal_rom10_loopback_mode_en(bool en)
{
    cedar_hal_i2c_write_mask(0x67, 1, 0, 6, 6, en);
    cedar_rom15_set_txclk_en(en);
    cedar_rom16_set_rxclk_en(en);
}

void cedar_hal_rom69_txdc_cal_init(uint16_t *table, uint16_t pa,
                                   uint16_t bb, bool flag)
{
    cedar_rom48_pbus_debugmode();
    cedar_rom54_pbus_xpd_tx_on(pa, bb);
    if (flag) {
        uint16_t r = cedar_hal_rom47_pbus_rd(1, 1);

        cedar_rom46_pbus_force_test(1, 1, (uint16_t)(r | 2u));
    }
    for (uint8_t i = 0; i < 5; i++) {
        cedar_rom46_pbus_force_test(1, 2, cedar_rom68_index_to_txbbgain(i));
        cedar_rom70_txdc_cal_v70(table + 4 * i);
    }
    cedar_hal_rom52_pbus_xpd_rx_on(0);
    cedar_hal_rom49_pbus_workmode();
}

int8_t cedar_hal_rom74_txiq_set_reg(int8_t value, bool gain)
{
    int lim = gain ? 15 : 31;
    uint8_t r = value > lim ? (uint8_t)lim
                : value < -lim ? (uint8_t)-lim : (uint8_t)value;
    uint32_t v = cedar_hal_reg_read_raw(0x600050dcu);

    if (gain)
        v = (v & ~0x1fu) | (r & 0x1fu);
    else
        v = (v & ~0x7e0u) | (uint32_t)(r & 0x3fu) << 5;
    cedar_hal_reg_write(0x600050dcu, v);
    return (int8_t)r;
}

int32_t cedar_hal_rom80_abs_temp(int32_t value)
{
    return value < 0 ? -value : value;
}

/* ROM entries 85 to 89, spec/cal_rx.md sections 4.2 to 4.6.  They
 * reach the estimator (entries 81 and 82) and the tone as the table
 * would. */
#define REG_IQC 0x600050dcu

static int8_t rom86_rxiq_set_reg(int8_t value, bool gain)
{
    int lim = gain ? 15 : 31;
    uint8_t r = value > lim ? (uint8_t)lim
                : value < -lim ? (uint8_t)-lim : (uint8_t)value;
    uint32_t v = cedar_hal_reg_read_raw(REG_IQC);

    if (gain)
        v = (v & ~(0x1fu << 16)) | (uint32_t)(r & 0x1fu) << 16;
    else
        v = (v & ~(0x3fu << 21)) | (uint32_t)(r & 0x3fu) << 21;
    cedar_hal_reg_write(REG_IQC, v);
    return (int8_t)r;
}

static int64_t wrap64(uint64_t v)
{
    return (int64_t)v;
}

static void rom85_rxiq_get_mis(uint8_t shift, int8_t *out, bool print)
{
    static const uint32_t addr[4] = {
        0x60006080u, 0x6000608cu, 0x60006088u, 0x60006084u
    };
    unsigned sh = (unsigned)(shift - 2) & 31u;
    int32_t w[4];
    int32_t sm, df, cs, ad;
    int64_t den, n1, n2, q1, q2;

    for (unsigned i = 0; i < 4; i++) {
        int32_t v = (int32_t)cedar_hal_reg_read_raw(addr[i]);

        w[i] = v >= 0 ? v >> sh : ~(~v >> sh);
    }
    /* A, D, X, B */
    sm = (int32_t)((uint32_t)w[0] + (uint32_t)w[1]);
    df = (int32_t)((uint32_t)w[3] - (uint32_t)w[2]);
    cs = (int32_t)((uint32_t)w[2] + (uint32_t)w[3]);
    ad = (int32_t)((uint32_t)w[0] - (uint32_t)w[1]);
    den = wrap64((uint64_t)((int64_t)sm * sm) + (uint64_t)((int64_t)df * df));
    n1 = wrap64((uint64_t)((int64_t)sm * ad) - (uint64_t)((int64_t)df * cs));
    n2 = wrap64((uint64_t)((int64_t)sm * cs) + (uint64_t)((int64_t)df * ad));
    if (den == 0)
        den = 1;
    q1 = wrap64((uint64_t)n1 << 9) / den;
    q2 = wrap64((uint64_t)n2 << 9) / den;
    out[0] = (int8_t)(((int8_t)(uint8_t)(uint64_t)q1 + 1) >> 1);
    out[1] = (int8_t)(((int8_t)(uint8_t)(uint64_t)q2 + 1) >> 1);
    if (print) {
        (void)cedar_hal_reg_read_raw(0x600060e4u);
        cedar_hal_printf("%d %d\n", out[0], out[1]);
    }
}

static void rom87_rxiq_cover_mg_mp(uint8_t shift, int8_t *g_out,
                                   int8_t *p_out, bool print)
{
    uint16_t len = (uint16_t)(1u << shift);
    uint8_t g = 0, p = 0;
    int v;

    for (int round = 0; round < 2; round++) {
        int8_t mis[2];
        uint8_t k = (uint8_t)((((int8_t)p * (int8_t)p + 128) >> 8) & 0xff);

        g = (uint8_t)rom86_rxiq_set_reg((int8_t)(uint8_t)(g - k), true);
        p = (uint8_t)rom86_rxiq_set_reg((int8_t)p, false);
        cedar_rom81_iq_est_enable(true, len);
        rom85_rxiq_get_mis(shift, mis, print);
        g = (uint8_t)(k + mis[0] + g);
        p = (uint8_t)(p - mis[1]);
        cedar_rom82_iq_est_disable();
    }
    v = (int8_t)g;
    v = v > 15 ? 15 : v < -15 ? -15 : v;
    g = (uint8_t)v;
    (void)rom86_rxiq_set_reg((int8_t)g, true);
    v = (int8_t)p;
    v = v > 31 ? 31 : v < -31 ? -31 : v;
    p = (uint8_t)v;
    (void)rom86_rxiq_set_reg((int8_t)p, false);
    *g_out = (int8_t)g;
    *p_out = (int8_t)p;
}

static void rom88_rfcal_rxiq(uint8_t shift, int16_t tone, uint8_t att,
                             int8_t *out, bool print)
{
    int8_t g, p;

    cedar_hal_reg_write(REG_IQC, cedar_hal_reg_read_raw(REG_IQC) | 1u << 27);
    cedar_hal_reg_write(REG_IQC,
                        cedar_hal_reg_read_raw(REG_IQC) & ~(1u << 28));
    cedar_hal_rom17_start_tx_tone_step(true, tone, att, false, 0, 0);
    rom87_rxiq_cover_mg_mp(shift, &g, &p, print);
    cedar_hal_rom19_stop_tx_tone(1);
    out[0] = g;
    out[1] = p;
}

uint16_t cedar_hal_rom89_get_rfcal_rxiq_data(int16_t tone, uint8_t atten,
                                             bool print)
{
    int16_t sg = 0, sp = 0;
    int8_t pg = 0, pp = 0;
    int rg = 0, rp = 0;

    record(OP_ROM, 89, (uint32_t)tone, atten, print, 0, 0);
    for (int n = 1; n <= 4; n++) {
        int8_t m[2];

        rom88_rfcal_rxiq(14, tone, atten, m, print);
        if (print)
            cedar_hal_printf("%d %d %d\n", n, m[0], m[1]);
        if (n >= 2 && abs(pg - m[0]) < 2 && abs(pp - m[1]) < 2) {
            rg = ((m[0] + pg + 1) >> 1) & 0xff;
            rp = ((m[1] + pp + 1) >> 1) & 0xff;
            break;
        }
        sg = (int16_t)(sg + m[0]);
        sp = (int16_t)(sp + m[1]);
        pg = m[0];
        pp = m[1];
        if (n == 4) {
            rg = ((sg + 2) >> 2) & 0xff;
            rp = ((sp + 2) >> 2) & 0xff;
        }
    }
    rg = (int8_t)rg;
    rp = (int8_t)rp;
    rg = rg > 15 ? 15 : rg < -15 ? -15 : rg;
    rp = rp > 31 ? 31 : rp < -31 ? -31 : rp;
    return (uint16_t)(((unsigned)rg & 0x1fu) << 6 | ((unsigned)rp & 0x3fu));
}

int16_t cedar_hal_rom77_txtone_linear_pwr(bool mean)
{
    int16_t acc = 0;

    for (int i = 0; i < 4; i++) {
        int16_t sig, ref;
        int16_t m = cedar_rom76_get_fm_sar_dout(&sig, &ref);

        if (ref == 0)
            ref = 1;
        acc = (int16_t)(uint16_t)((uint32_t)acc
                  + (uint32_t)(mean ? m : ((int32_t)sig << 10) / ref));
    }
    return acc;
}

int16_t cedar_hal_rom94_get_power_db(uint16_t offset)
{
    int16_t sig, ref;
    int16_t ls, lr;

    (void)cedar_rom76_get_fm_sar_dout(&sig, &ref);
    ls = cedar_rom93_linear_to_db(sig, 3);
    lr = cedar_rom93_linear_to_db(ref, 3);
    return (int16_t)(uint16_t)((uint32_t)offset + (uint32_t)ls
                               - (uint32_t)lr);
}

uint32_t cedar_hal_temp_sens_read(void)
{
    record(OP_ROM, FAKE_TEMP_SENS_READ, 0, 0, 0, 0, 0);
    return temp_sens_value;
}

void cedar_hal_rom30_noise_floor_auto_set(void)
{
    record(OP_ROM, 30, 0, 0, 0, 0, 0);
    raw_field(0x6001c018u, 23, 23, 1);
    raw_field(0x6001c018u, 28, 28, 1);
    raw_field(0x6001d044u, 0, 0, 1);
    raw_field(0x6001d050u, 0, 0, 1);
}

void cedar_hal_rom62_phy_freq_correct(bool en, int16_t offset)
{
    int k = (2 * offset) / 5;

    record(OP_ROM, 62, en, (uint32_t)offset, 0, 0, 0);
    if (!en) {
        raw_field(0x6001d030u, 9, 0, 0);
        raw_field(0x600050f0u, 8, 0, 0);
        raw_field(0x600050d0u, 30, 30, 1);
        raw_field(0x6001c850u, 14, 9, 31);
        raw_field(0x6001c850u, 8, 0, 0);
        raw_field(0x6001cc98u, 9, 0, 0);
        return;
    }
    raw_field(0x6001d030u, 9, 0, 250);
    raw_field(0x600050f0u, 8, 0, 250);
    raw_field(0x600050d0u, 30, 30, 0);
    raw_field(0x600050c4u, 19, 0, 1000000);
    cedar_hal_reg_write(0x600050c8u,
                        (cedar_hal_reg_read_raw(0x600050c8u) & 0xfff00000u)
                        | (uint32_t)(1000000 + k));
    raw_field(0x6001c850u, 14, 9, k > 100 ? 2 : k < -100 ? 61 : 31);
    raw_field(0x6001c850u, 8, 0, (uint32_t)k & 0x1ffu);
    raw_field(0x6001cc98u, 9, 0, (uint32_t)k & 0x3ffu);
}

/* Not recorded as a call of its own: its five writes are. */
void cedar_hal_rom58_write_rfpll_sdm(uint8_t *divider)
{
    cedar_hal_i2c_write(0x63, 0, 0, 7);
    cedar_hal_i2c_write(0x63, 0, 3, divider[0]);
    cedar_hal_i2c_write(0x63, 0, 4, divider[1]);
    cedar_hal_i2c_write(0x63, 0, 5, divider[2]);
    cedar_hal_i2c_write(0x63, 0, 0, 23);
}

void cedar_hal_rom63_set_rf_freq_offset(uint8_t xtal_sel, uint16_t freq_mhz,
                                        int16_t offset)
{
    uint8_t d[3];

    record(OP_ROM, 63, xtal_sel, freq_mhz, (uint32_t)offset, 0, 0);
    cedar_rom56_rfpll_reset();
    cedar_rom60_rfpll_set_freq(freq_mhz, xtal_sel, offset, d);
    cedar_hal_rom58_write_rfpll_sdm(d);
    cedar_rom57_restart_cal();
    cedar_rom59_wait_rfpll_cal_end();
}

/* A test of the code that owns the real install brings its own. */
#ifndef FAKE_NO_TABLE_INSTALL
void cedar_hal_rom_table_install(void)
{
    record(OP_ROM, FAKE_ROM_TABLE_INSTALL, 0, 0, 0, 0, 0);
}
#endif

/* ------------------------------------------------------------------ */
/* Hooks for the unspecified calibrations.  Each is recorded with the  */
/* number of the flag bit it stands for, and sets the flag its comment */
/* in cedar_hooks.h says it sets.  The ones that are always called     */
/* record in a[1] whether the flag was clear, i.e. whether a real one  */
/* would have worked.                                                  */
/* ------------------------------------------------------------------ */

void fake_set_compare_result(int n)
{
    compare_result = n;
}

/* A test that links the target's own hooks leaves these out. */
#ifndef FAKE_NO_HOOKS

static void hook_self_gated(struct cedar_phy *phy, unsigned bit, uint32_t arg)
{
    bool ran = !(phy->cal.done_flags & (1u << bit));

    record(OP_HOOK, bit, ran, arg, 0, 0, 0);
    phy->cal.done_flags |= 1u << bit;
}

void cedar_hook_synth_calibrate_all(struct cedar_phy *phy)
{
    record(OP_HOOK, 4, 0, 0, 0, 0, 0);
    phy->cal.done_flags |= 1u << 4;
}

void cedar_hook_rc_filter_measure(struct cedar_phy *phy)
{
    record(OP_HOOK, 23, 0, 0, 0, 0, 0);
    phy->cal.done_flags |= 1u << 23;
}

void cedar_hook_tx_dc_cal(struct cedar_phy *phy)
{
    (void)phy;
    record(OP_HOOK, 19, 0, 0, 0, 0, 0);
}

void cedar_hook_tx_cap_tune(struct cedar_phy *phy)
{
    hook_self_gated(phy, 18, 0);
}

void cedar_hook_supply_temp_ref(struct cedar_phy *phy, int arg)
{
    hook_self_gated(phy, 22, (uint32_t)arg);
}

void cedar_hook_tx_iq_cal(struct cedar_phy *phy)
{
    hook_self_gated(phy, 14, 0);
}

void cedar_hook_tx_power_cal(struct cedar_phy *phy, int arg)
{
    record(OP_HOOK, 20, 0, (uint32_t)arg, 0, 0, 0);
    phy->cal.done_flags |= 1u << 20;
}

void cedar_hook_bt_tx_dc_cal(struct cedar_phy *phy)
{
    record(OP_HOOK, 12, 0, 0, 0, 0, 0);
    phy->cal.done_flags |= 1u << 12;
}

void cedar_hook_bt_tx_iq_cal(struct cedar_phy *phy)
{
    record(OP_HOOK, 11, 0, 0, 0, 0, 0);
    phy->cal.done_flags |= 1u << 11;
}

void cedar_hook_bt_tx_power_cal(struct cedar_phy *phy)
{
    hook_self_gated(phy, 15, 0);
}

void cedar_hook_rx_dc_cal(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                          uint8_t n_total, const uint16_t *codes,
                          uint8_t n_rf)
{
    record(OP_HOOK, bt ? 8 : 17, rf[n_rf - 1], n_total, codes[n_total - 1],
           n_rf, 0);
    if (!bt)
        phy->cal.done_flags |= 1u << 10;
}

void cedar_hook_rx_iq_cal(struct cedar_phy *phy)
{
    (void)phy;
    record(OP_HOOK, 10, 0, 0, 0, 0, 0);
}

int cedar_hook_cal_compare(struct cedar_phy *phy, const uint8_t *ref)
{
    (void)phy;
    record(OP_HOOK, FAKE_HOOK_COMPARE, ref[0], 0, 0, 0, 0);
    return compare_result;
}

void cedar_hook_cal_export(struct cedar_phy *phy, uint8_t *cal_data)
{
    (void)phy;
    (void)cal_data;
    record(OP_HOOK, FAKE_HOOK_EXPORT, 0, 0, 0, 0, 0);
}

#endif /* FAKE_NO_HOOKS */
