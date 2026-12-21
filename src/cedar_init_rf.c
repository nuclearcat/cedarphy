/*
 * Initialisation, radio side: reset, supplies, the internal I2C bus,
 * the parallel bus, register defaults and the programming of the
 * hardware channel sequencer.
 *
 * Everything here runs on every boot, with or without stored
 * calibration data.  The order follows what the analogue blocks need:
 * reset and remove the supplies so that every block falls back to its
 * power-on registers, bring bias and supplies back, write the
 * defaults, park the parallel bus, then tell the hardware sequencer
 * which I2C writes make up a channel switch.
 *
 * Two buses reach the analogue blocks.  The internal I2C bus carries
 * register accesses through five masters, one command word each; the
 * hardware channel sequencer shares masters 0 and 1.  The parallel
 * bus carries 9-bit control words (chain enables, gains, DC
 * corrections), normally straight from the gain memory.
 *
 * Most of the default values are bias currents, gains and trims with
 * no public documentation; they are reproduced as numbers, and where a
 * comment says what one does, that is a reading of how it is used.
 *
 * spec/init_defaults.md; section numbers below refer to it.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"
#include "cedar_hal.h"
#include "cedar_hooks.h"

/* ------------------------------------------------------------------ */
/* Section 2: internal I2C access                                      */
/* ------------------------------------------------------------------ */

/* The hardware sequencer uses masters 0 and 1 for its own writes. */
#define FIRST_PRIVATE_HOST      2

/* Poll a master's command word until it is no longer busy: at least
 * one read, no limit, as in the reference. */
CEDAR_RAM_ALWAYS
static void i2c_wait_idle(uint32_t master)
{
    while (cedar_hal_reg_read(master) & CEDAR_I2C_CMD_BUSY)
        ;
}

/*
 * Keep the sequencer off a master it shares with us.  Not needed, and
 * not done, while initialisation or wake-up is in progress: those
 * park the sequencer for their whole duration.  Returns whether it
 * was paused.  The start bit is cleared once more after "off" has
 * just cleared it; the reference does the same.
 */
CEDAR_RAM_ALWAYS
static bool sequencer_pause(struct cedar_phy *phy, uint8_t host)
{
    if (host >= FIRST_PRIVATE_HOST || phy->initialised)
        return false;
    cedar_hw_freq_switch_off();
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    return true;
}

/* The flag is looked at again: the access may have been made from
 * inside a procedure that changed it. */
CEDAR_RAM_ALWAYS
static void sequencer_resume(struct cedar_phy *phy, uint8_t host)
{
    if (host < FIRST_PRIVATE_HOST && !phy->initialised)
        cedar_hw_freq_switch_on(phy);
}

/*
 * Write one register of an analogue block.
 *
 * ROM-table entry 39 (rom_chip_i2c_writeReg), replaced.  Section 2.1.
 */
CEDAR_RAM_ALWAYS
void cedar_rom39_chip_i2c_write_reg(struct cedar_phy *phy, uint8_t block,
                                    uint8_t host, uint8_t reg, uint8_t data)
{
    uint32_t key = cedar_hal_enter_critical();
    uint32_t master = CEDAR_REG_I2C_MASTER((uint32_t)host);

    (void)sequencer_pause(phy, host);
    i2c_wait_idle(master);
    cedar_hal_reg_write(master, block | CEDAR_I2C_CMD_WRITE
                                | (uint32_t)reg << 8 | (uint32_t)data << 16);
    i2c_wait_idle(master);
    sequencer_resume(phy, host);
    cedar_hal_exit_critical(key);
}

/* ANA_CONFIG_REG bit that gates the I2C slave of each block, 0x62 to
 * 0x6d; 0 for blocks that have none.  0x20000 and 0x4000 are the
 * public I2C_BBPLL_M and I2C_APLL_M. */
CEDAR_RAM_ALWAYS
static uint32_t i2c_slave_gate(uint8_t block)
{
    static const uint32_t gate[12] = {
        0x800, 0x200, 0x100, 0x10000, 0x20000, 0x400,
        0x8000, 0, 0x2000, 0x1000, 0, 0x4000,
    };

    if (block < 0x62 || block > 0x6d)
        return 0;
    return gate[block - 0x62];
}

/*
 * Read one register of an analogue block.
 *
 * Only the read opens the addressed block's slave gate.  The first
 * update already opens the four gates in [11:8] (the RF blocks the
 * sequencer must always reach) and closes the others; the second
 * opens the addressed one and so changes nothing for those four
 * blocks, but both are made.
 *
 * ROM-table entry 37 (rom_chip_i2c_readReg), replaced.  Section 2.2.
 */
CEDAR_RAM_ALWAYS
uint8_t cedar_rom37_chip_i2c_read_reg(struct cedar_phy *phy, uint8_t block,
                                      uint8_t host, uint8_t reg)
{
    uint32_t key = cedar_hal_enter_critical();
    uint32_t master = CEDAR_REG_I2C_MASTER((uint32_t)host);
    uint32_t v;

    (void)sequencer_pause(phy, host);
    v = cedar_hal_reg_read(CEDAR_REG_ANA_CONFIG);
    cedar_hal_reg_write(CEDAR_REG_ANA_CONFIG,
                        (v & 0xfffc00ffu) | 0x0003f000u);
    v = cedar_hal_reg_read(CEDAR_REG_ANA_CONFIG);
    cedar_hal_reg_write(CEDAR_REG_ANA_CONFIG, v & ~i2c_slave_gate(block));

    i2c_wait_idle(master);
    cedar_hal_reg_write(master, block | (uint32_t)reg << 8);
    i2c_wait_idle(master);
    v = cedar_reg_get_field(master, CEDAR_I2C_CMD_DATA);

    sequencer_resume(phy, host);
    cedar_hal_exit_critical(key);
    return (uint8_t)v;
}

/*
 * Start one write on each of several masters, then wait for all of
 * them: the masters work in parallel, which saves time when the
 * defaults are rewritten on every wake from sleep.  The hosts of one
 * call must all differ.  No critical section, no sequencer pause.
 *
 * Section 2.4.
 */
CEDAR_RAM_ALWAYS
void cedar_i2c_burst_write(uint8_t n, const uint8_t *block,
                           const uint8_t *host, const uint8_t *reg,
                           const uint8_t *data)
{
    for (unsigned i = 0; i < n; i++)
        cedar_hal_reg_write(CEDAR_REG_I2C_MASTER((uint32_t)host[i]),
                            block[i] | CEDAR_I2C_CMD_WRITE
                            | (uint32_t)data[i] << 16
                            | (uint32_t)reg[i] << 8);
    for (unsigned i = 0; i < n; i++)
        i2c_wait_idle(CEDAR_REG_I2C_MASTER((uint32_t)host[i]));
}

#define I2C_MASTERS             5
/* A master still busy this long after the check began is taken to be
 * stuck; the counter most likely counts microseconds. */
#define I2C_STUCK_AFTER         3u

/*
 * Abort transfers that a reset or sleep cut off: a master that stays
 * busy has its command word zeroed, and is then waited for without
 * limit.  The start time is taken once per master, with a plain load.
 *
 * Section 2.5.
 */
CEDAR_RAM_WAKE
void cedar_i2c_master_reset(void)
{
    for (uint32_t h = 0; h < I2C_MASTERS; h++) {
        uint32_t master = CEDAR_REG_I2C_MASTER(h);
        uint32_t start = cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER);
        bool stuck = false;

        while (cedar_hal_reg_read(master) & CEDAR_I2C_CMD_BUSY) {
            if (cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER) - start
                >= I2C_STUCK_AFTER) {
                stuck = true;
                break;
            }
        }
        if (stuck) {
            cedar_hal_printf("i2c master %d stuck, reset\n", (int)h);
            cedar_hal_reg_write(master, 0);
            i2c_wait_idle(master);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Section 3: parallel bus primitives                                  */
/* ------------------------------------------------------------------ */

/* Forced RX gain index pulsed when leaving forced mode. */
#define PBUS_RELOAD_GAIN_INDEX  0x32

/*
 * Forced mode on or off.
 *
 * Leaving forced mode while the baseband is enabled also pulses a
 * forced RX gain index for 2 us.  Most likely this makes the hardware
 * reload the bus from the gain memory, which it otherwise does only
 * when the gain index changes.  During init the baseband is still
 * gated, so the pulse does not happen there.
 *
 * ROM-table entry 43 (rom_pbus_force_mode), replaced.  Section 3.1.
 */
void cedar_rom43_pbus_force_mode(bool on)
{
    if (on) {
        cedar_reg_set_field(CEDAR_REG_FE_9C, CEDAR_FE_9C_BIT27, 0);
        cedar_reg_set_field(CEDAR_REG_PBUS_FORCE, CEDAR_PBUS_FORCE_MODE, 1);
        return;
    }
    cedar_reg_set_field(CEDAR_REG_PBUS_FORCE, CEDAR_PBUS_FORCE_MODE, 0);
    cedar_reg_set_field(CEDAR_REG_FE_9C, CEDAR_FE_9C_BIT27, 0);
    if (cedar_reg_get_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_ENABLE) == 0)
        return;
    cedar_hal_delay_us(1);
    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_OFDM, CEDAR_RX_FORCE_GAIN_INDEX,
                        PBUS_RELOAD_GAIN_INDEX);
    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_OFDM, CEDAR_RX_FORCE_GAIN_EN, 1);
    cedar_hal_delay_us(2);
    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_OFDM, CEDAR_RX_FORCE_GAIN_EN, 0);
}

/*
 * Enter forced mode, and say so if the mode bit did not take.
 *
 * ROM-table entry 48 (rom_pbus_debugmode), replaced.  Section 3.2.
 */
CEDAR_RAM_ALWAYS
void cedar_rom48_pbus_debugmode(void)
{
    cedar_rom43_pbus_force_mode(true);
    if (cedar_reg_get_field(CEDAR_REG_PBUS_FORCE, CEDAR_PBUS_FORCE_MODE)
        == 0)
        cedar_hal_printf("pbus: forced mode not entered\n");
}

/*
 * Force one word: bus 0..5, word 1 or 2, value 9 bits.  The word is
 * latched by a pulse on the strobe bit; the busy flag of that latch
 * is in the TX/RX force register and is waited for without limit.
 *
 * The three fields are packed before they are masked, so an argument
 * too wide for its field spills into the next one, as in the
 * reference.  Callers stay inside the ranges.
 *
 * ROM-table entry 46 (rom_pbus_force_test), replaced.  Section 3.4.
 */
CEDAR_RAM_ALWAYS
void cedar_rom46_pbus_force_test(uint8_t bus, uint8_t word, uint16_t value)
{
    uint32_t old = cedar_hal_reg_read(CEDAR_REG_PBUS_FORCE);
    uint32_t fields = (uint32_t)value << 6 | (uint32_t)bus << 2
                      | (uint32_t)word << 15;

    cedar_hal_reg_write(CEDAR_REG_PBUS_FORCE,
                        (old & 0xfffe0001u) | (fields & 0x1fffcu) | 2u);
    while (cedar_reg_get_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_PBUS_BUSY))
        ;
    cedar_reg_set_field(CEDAR_REG_PBUS_FORCE, CEDAR_PBUS_FORCE_STROBE, 0);
}

/* Bus words, as far as their use shows what they are. */
#define PBUS_ENABLES            0, 1    /* chain enables */
#define PBUS_ENABLES_2          1, 1    /* second enable word */
#define PBUS_BB_GAIN            1, 2    /* baseband gain */
#define PBUS_TX_DRIVER          4, 1    /* transmit driver setting */
#define PBUS_PA                 5, 1    /* PA code */
#define PBUS_DC_NEUTRAL         0x100   /* a DC correction word of 0 */
#define PBUS_RX_ON              0x184
#define PBUS_RX_ON_2            0x189
#define PBUS_TX_ON              1
#define PBUS_TX_ON_2            124
#define PBUS_TX_DRIVER_ON       127

/*
 * Transmit chain on, with a PA code and a baseband gain code.  Used by
 * the transmit calibrations.
 *
 * ROM-table entry 54 (rom_pbus_xpd_tx_on), replaced.  Section 3.9.
 */
void cedar_rom54_pbus_xpd_tx_on(uint16_t pa, uint16_t bb)
{
    uint16_t neutral[4] = {
        PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL,
    };

    cedar_rom46_pbus_force_test(PBUS_ENABLES, PBUS_TX_ON);
    cedar_rom46_pbus_force_test(PBUS_ENABLES_2, PBUS_TX_ON_2);
    cedar_hal_rom55_pbus_set_dco(neutral);
    cedar_rom46_pbus_force_test(PBUS_BB_GAIN, bb);
    if (pa & 0x100u) {
        uint16_t r = cedar_hal_rom47_pbus_rd(PBUS_ENABLES_2);

        cedar_rom46_pbus_force_test(PBUS_ENABLES_2, (uint16_t)(r | 2u));
    }
    cedar_rom46_pbus_force_test(PBUS_TX_DRIVER, PBUS_TX_DRIVER_ON);
    cedar_rom46_pbus_force_test(PBUS_PA, pa);
}

/* ------------------------------------------------------------------ */
/* Section 4: sample clock gates and the TX/RX force                   */
/* ------------------------------------------------------------------ */

/* ROM-table entries 15 and 16 (rom_set_txclk_en, rom_set_rxclk_en),
 * replaced: gate the transmit and receive sample clocks.  Used by the
 * calibrations.  Section 4.1. */
CEDAR_RAM_ALWAYS
void cedar_rom15_set_txclk_en(bool en)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_TX_CLK_EN,
                        en ? 3u : 0u);
}

CEDAR_RAM_ALWAYS
void cedar_rom16_set_rxclk_en(bool en)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_RX_CLK_EN,
                        en ? 3u : 0u);
}

#define FORCED_OFF              2u

/*
 * Hold transmitter and receiver off, or release them.  Three two-bit
 * fields, each most likely {force enable, forced value}.  The third
 * element (a guess: the PA or the antenna switch control) is forced
 * first and released last.  Forcing waits 1 us after each field;
 * releasing does not wait.
 *
 * Section 4.2.
 */
CEDAR_RAM_ALWAYS
void cedar_txrx_force(bool on)
{
    if (on) {
        cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_THIRD,
                            FORCED_OFF);
        cedar_hal_delay_us(1);
        cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_TX,
                            FORCED_OFF);
        cedar_hal_delay_us(1);
        cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_RX,
                            FORCED_OFF);
        cedar_hal_delay_us(1);
        return;
    }
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_TX, 0);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_RX, 0);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_THIRD, 0);
}

/* ------------------------------------------------------------------ */
/* Section 5: reset of the RF digital part                             */
/* ------------------------------------------------------------------ */

/*
 * Start from a known state: stop the receiver logic, gate the
 * baseband, pulse the baseband and front-end resets, take the supplies
 * of the analogue interfaces away so the analogue blocks fall back to
 * their power-on registers, and hold transmitter and receiver off
 * until the defaults are in place.
 *
 * Section 5.
 */
void cedar_rf_digital_reset(void)
{
    uint32_t v;

    cedar_agc_disable();
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_ENABLE, 0);
    cedar_reg_set_field(CEDAR_REG_CORE_RST, CEDAR_CORE_RST_BB_FE, 3);
    cedar_hal_delay_us(1);
    cedar_reg_set_field(CEDAR_REG_CORE_RST, CEDAR_CORE_RST_BB_FE, 0);
    v = cedar_hal_reg_read(CEDAR_REG_RTC_ANA_CONF);
    cedar_hal_reg_write(CEDAR_REG_RTC_ANA_CONF,
                        v & CEDAR_RTC_ANA_IF_POWER_OFF_MASK);
    cedar_hal_delay_us(1);
    cedar_txrx_force(true);
}

/* ------------------------------------------------------------------ */
/* Section 6: the RF half                                              */
/* ------------------------------------------------------------------ */

#define BIAS_REG_SETTING        0   /* a guess: a regulator setting for
                                       the synthesiser's supply */
#define BIAS_REG_2              2
#define BIAS_REG_2_VALUE        0x68
#define BIAS_AFTER_FAILED_PROBE 0x2a

/* Bias block first: everything else hangs off its references.
 * Section 6.1. */
static void bias_setup(const struct cedar_phy *phy)
{
    cedar_hal_i2c_write(CEDAR_I2C_BIAS, CEDAR_I2C_BIAS_HOST, BIAS_REG_2,
                        BIAS_REG_2_VALUE);
    cedar_hal_i2c_write(CEDAR_I2C_BIAS, CEDAR_I2C_BIAS_HOST,
                        BIAS_REG_SETTING, phy->bias_value);
}

/* Seven single-field defaults in the front-end blocks.  What any of
 * them does is not known; 200 in the last has the size of a delay or
 * a count.  Section 6.3. */
CEDAR_RAM_WAKE
static void front_end_defaults(void)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_BIT24, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_114, 9, 9, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, 31, 30, 3);
    cedar_reg_set_field(CEDAR_REG_FE2_D8, 25, 25, 1);
    cedar_reg_set_field(CEDAR_REG_FE_B8, CEDAR_FE_B8_BIT29, 1);
    cedar_reg_set_field(CEDAR_REG_FE_9C, CEDAR_FE_9C_BIT14, 1);
    cedar_reg_set_field(CEDAR_REG_FE_4C, CEDAR_FE_4C_VALUE, 0xc8);
}

#define SEQ_STEPS               11
#define SEQ_DEFAULT_TIMING_A    2
#define SEQ_DEFAULT_TIMING_B    4

/*
 * Defaults of the sequencer control word: the two timing fields that
 * a software retune zeroes and restores, three bits of unknown
 * purpose, and the number of steps.  Applied before and again after
 * the sequencer is programmed.
 *
 * Section 6.4.
 */
void cedar_seq_defaults(void)
{
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_A,
                        SEQ_DEFAULT_TIMING_A);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_B,
                        SEQ_DEFAULT_TIMING_B);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_BIT24, 1);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_BIT30, 1);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_BIT29, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_STEP_COUNT,
                        SEQ_STEPS);
}

#define BBPLL_REG_BBADC_CAL     12  /* I2C_BBPLL_BBADC_CAL_7_0 */

/*
 * Supplies of the analogue interfaces back on and the 320 MHz clock
 * enabled.  wake: called on wake-up, where the front-end and
 * sequencer registers have kept their contents and are left alone.
 *
 * Section 6.2.
 */
CEDAR_RAM_WAKE
void cedar_rf_power_up(bool wake)
{
    uint32_t v;

    cedar_hal_i2c_write(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST,
                        BBPLL_REG_BBADC_CAL, 0);
    v = cedar_hal_reg_read(CEDAR_REG_RTC_ANA_CONF);
    cedar_hal_reg_write(CEDAR_REG_RTC_ANA_CONF,
                        v | CEDAR_RTC_ANA_IF_POWER_ON);
    cedar_reg_set_field(CEDAR_REG_APB_SYSCLK_CONF, CEDAR_APB_CLK_320M_EN, 1);
    if (!wake) {
        front_end_defaults();
        cedar_seq_defaults();
    }
}

/*
 * Look at registers 0..3 of the synthesiser block.  The expected
 * values are most likely its power-on contents, which it has again
 * after the reset removed its supply.  If any differs, the other bias
 * setting is selected.  Whether that separates two silicon variants or
 * catches a block that did not restart is not known, nor which
 * outcome is normal on a board.  All four reads are always made.
 *
 * Section 6.5.
 */
static void synth_probe(struct cedar_phy *phy)
{
    static const uint8_t expected[4] = { 0x30, 0x80, 0x08, 0x71 };
    unsigned bad = 0;

    for (uint8_t i = 0; i < 4; i++)
        if (cedar_hal_i2c_read(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST, i)
            != expected[i])
            bad++;
    if (bad != 0) {
        phy->bias_value = BIAS_AFTER_FAILED_PROBE;
        cedar_hal_i2c_write(CEDAR_I2C_BIAS, CEDAR_I2C_BIAS_HOST,
                            BIAS_REG_SETTING, BIAS_AFTER_FAILED_PROBE);
    }
}

/* Bluetooth channel filter: three fixed settings, then each of the
 * two calibrated capacitor codes as "code - 2" and "code" (a guess:
 * transmit and receive side).  Before the first RC calibration the
 * codes are 0 and "code - 2" goes out as 0xfe. */
CEDAR_RAM_WAKE
static void bt_filter_registers(const struct cedar_phy *phy)
{
    uint8_t b0 = phy->cal.bt_filter_cap[0];
    uint8_t b1 = phy->cal.bt_filter_cap[1];

    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 11, 0x61);
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 12, 0x10);
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 15, 0xea);
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 7,
                        (uint8_t)(b0 - 2u));
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 8, b0);
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 5,
                        (uint8_t)(b1 - 2u));
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, CEDAR_I2C_BBFILT_HOST, 6, b1);
}

/* System PLL loop settings for the 26 MHz crystal: OC_LREF, OC_DCUR
 * and OC_BW of the public I2C_BBPLL header. */
CEDAR_RAM_WAKE
static void bbpll_trim_26mhz(void)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST, 2,
                             7, 7, 1);
    cedar_hal_i2c_write_mask(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST, 5,
                             2, 0, 0);
    cedar_hal_i2c_write_mask(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST, 5,
                             7, 6, 1);
}

#define XTAL_SEL_26MHZ          1

/*
 * Register defaults of all analogue blocks: 23 command words in eight
 * batches, each batch one write per master so the transfers overlap.
 *
 * Three registers of the system PLL block are read first, because
 * only some of their bits are ours: the baseband ADC and DAC clock
 * dividers and sampling delays (BBADC_DIV, DIV_DAC, BBADC_DELAY5/6).
 * The rest belongs to the PLL set-up the system made and is kept.
 *
 * Some registers are written twice (bias block 0 and 2, filter
 * register 11); so does the reference.  Also run on wake-up.
 *
 * Section 6.6.
 */
CEDAR_RAM_WAKE
void cedar_i2c_defaults(struct cedar_phy *phy)
{
    /* One row per command word: batch, block, host, register, data.
     * The four computed data bytes are filled in below. */
    static const uint8_t rows[23][5] = {
        { 1, 0x63, 0, 1, 0xf3 }, { 1, 0x6b, 2, 3, 0xa8 },
        { 1, 0x62, 1, 3, 0x77 },
        { 2, 0x62, 1, 8, 0x00 }, { 2, 0x6b, 2, 4, 0x07 },
        { 2, 0x66, 4, 10, 0 },
        { 3, 0x62, 1, 10, 0xb0 }, { 3, 0x6b, 2, 5, 0x08 },
        { 3, 0x66, 4, 11, 0 },
        { 4, 0x62, 1, 9, 0x07 }, { 4, 0x6b, 2, 6, 0xb8 },
        { 5, 0x62, 1, 0, 0x30 }, { 5, 0x6b, 2, 7, 0x5d },
        { 6, 0x62, 1, 4, 0xbf }, { 6, 0x6b, 2, 10, 0x74 },
        { 7, 0x67, 1, 9, 0x71 }, { 7, 0x68, 3, 0, 0x63 },
        { 7, 0x6a, 2, 2, 0x68 }, { 7, 0x66, 4, 8, 0x21 },
        { 8, 0x67, 1, 11, 0x61 }, { 8, 0x68, 3, 1, 0x80 },
        { 8, 0x6a, 2, 0, 0 }, { 8, 0x66, 4, 9, 0 },
    };
    uint32_t key = cedar_hal_enter_critical();
    uint8_t r10 = cedar_hal_i2c_read(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST,
                                     10);
    uint8_t r11 = cedar_hal_i2c_read(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST,
                                     11);
    uint8_t r9 = cedar_hal_i2c_read(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST,
                                    9);
    unsigned first = 0;

    while (first < 23) {
        uint8_t block[4], host[4], reg[4], data[4];
        uint8_t n = 0;

        while (first + n < 23 && rows[first + n][0] == rows[first][0]) {
            const uint8_t *row = rows[first + n];

            block[n] = row[1];
            host[n] = row[2];
            reg[n] = row[3];
            data[n] = row[4];
            if (row[1] == CEDAR_I2C_BBPLL && row[3] == 10)
                data[n] = (uint8_t)((r10 & 0xcfu) | 0x10u);
            else if (row[1] == CEDAR_I2C_BBPLL && row[3] == 11)
                data[n] = r11 & 0xfeu;
            else if (row[1] == CEDAR_I2C_BBPLL && row[3] == 9)
                data[n] = (uint8_t)((r9 & 0xf0u) | 4u);
            else if (row[1] == CEDAR_I2C_BIAS && row[3] == BIAS_REG_SETTING)
                data[n] = phy->bias_value;
            n++;
        }
        cedar_i2c_burst_write(n, block, host, reg, data);
        first += n;
    }

    bt_filter_registers(phy);
    if (phy->board.xtal_sel == XTAL_SEL_26MHZ)
        bbpll_trim_26mhz();
    cedar_hal_exit_critical(key);
}

/*
 * With the supplies back, set every forced word to "off" and the DC
 * words to neutral before the bus is handed to the gain memory, so
 * that the first use of forced mode starts from known words.
 *
 * Section 6.7.
 */
static void pbus_park(void)
{
    uint16_t neutral[4] = {
        PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL,
    };

    cedar_rom48_pbus_debugmode();
    cedar_hal_rom55_pbus_set_dco(neutral);
    cedar_hal_rom53_pbus_xpd_tx_off();
    cedar_hal_rom51_pbus_xpd_rx_off();
    cedar_hal_rom49_pbus_workmode();
}

/* ------------------------------------------------------------------ */
/* Section 7: hardware channel sequencer programming                   */
/* ------------------------------------------------------------------ */

/* Bits of register 0 of the synthesiser block: bit 7 enables the
 * tracking comparator; bits 6 and 5 are the pair pulsed to restart the
 * VCO calibration. */
#define SYNTH_REG_CTRL          0
#define SYNTH_CTRL_KEEP         0x9fu
#define SYNTH_CTRL_RESTART      0x20u

/* Sources below this are constants held by the sequencer; from here
 * up, bytes of the frequency memory record. */
#define SEQ_SRC_FIRST_RECORD_BYTE 16

/*
 * Tell the hardware which eleven I2C writes make up a channel switch
 * and where each data byte comes from: open the divider, VCO
 * capacitor code and a second VCO setting from the record, the three
 * divider bytes, latch, restart the loop with the comparator on, and
 * the two receive capacitor codes.
 *
 * A source of 0..15 is one of sixteen constant bytes the sequencer
 * holds, given the value in "constant"; 16..27 is a byte of the
 * frequency memory record of the channel.  The hardware has two
 * identical source sets (a guess: one for transmit and one for
 * receive frequencies, which differ for Bluetooth); both get the same
 * values, which is why sources and constants are each written twice.
 *
 * Leaves the source map and the first eleven bytes of the channel
 * data image in the state.
 *
 * Section 7.
 */
void cedar_seq_program(struct cedar_phy *phy)
{
    static const struct {
        uint8_t host, block, reg, source, constant, flag;
    } step[SEQ_STEPS] = {
        { 0, 0x63, 0, 15, 0x00, 1 },    /* divider open, first part */
        { 1, 0x62, 1, 16, 0, 0 },       /* VCO capacitor code */
        { 1, 0x62, 2, 17, 0, 0 },       /* second VCO setting */
        { 0, 0x63, 0, 0, 0x07, 0 },     /* divider open */
        { 0, 0x63, 3, 22, 0, 0 },       /* divider word, three bytes */
        { 0, 0x63, 5, 20, 0, 0 },
        { 0, 0x63, 4, 21, 0, 0 },
        { 0, 0x63, 0, 1, 0x17, 0 },     /* latch */
        { 1, 0x62, 0, 2, 0, 0 },        /* restart; constant read below */
        { 0, 0x64, 4, 24, 0, 0 },       /* receive capacitor codes */
        { 0, 0x64, 7, 25, 0, 0 },
    };
    uint8_t constant[SEQ_STEPS];
    uint32_t flags = 0;
    uint8_t ctrl;

    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_CTRL, 7, 7, 1);
    ctrl = cedar_hal_i2c_read(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                              SYNTH_REG_CTRL);
    for (unsigned i = 0; i < SEQ_STEPS; i++) {
        constant[i] = step[i].constant;
        phy->chan_src_map[i] = step[i].source;
        flags |= (uint32_t)step[i].flag << i;
    }
    constant[8] = (uint8_t)((ctrl & SYNTH_CTRL_KEEP) | SYNTH_CTRL_RESTART);

    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_STEP_COUNT,
                        SEQ_STEPS);
    /* One bit per step, set for the first only; what it asks for is
     * not known. */
    cedar_hal_reg_write(CEDAR_REG_SEQ_STEP_FLAGS, flags);

    for (unsigned i = 0; i < SEQ_STEPS; i++) {
        int lsb = 4 * (int)(i % 8u);

        cedar_reg_set_field(CEDAR_REG_SEQ_HOST(i / 8u), lsb + 3, lsb,
                            step[i].host);
    }
    for (unsigned i = 0; i < SEQ_STEPS; i++) {
        int lsb = 16 * (int)(i % 2u);

        cedar_reg_set_field(CEDAR_REG_SEQ_TARGET(i / 2u), lsb + 15, lsb,
                            (uint32_t)step[i].reg << 8 | step[i].block);
    }
    for (unsigned i = 0; i < SEQ_STEPS; i++) {
        uint32_t top = (step[i].source >> 4) & 1u;
        uint32_t low = step[i].source & 0x0fu;
        int lsb = 4 * (int)(i % 8u);

        cedar_reg_set_field(CEDAR_REG_SEQ_SRC_TOP_A, (int)i, (int)i, top);
        cedar_reg_set_field(CEDAR_REG_SEQ_SRC_TOP_B, (int)i, (int)i, top);
        cedar_reg_set_field(CEDAR_REG_SEQ_SRC_LOW_A(i / 8u), lsb + 3, lsb,
                            low);
        cedar_reg_set_field(CEDAR_REG_SEQ_SRC_LOW_B(i / 8u), lsb + 3, lsb,
                            low);
    }
    for (unsigned i = 0; i < SEQ_STEPS; i++) {
        unsigned src = step[i].source;
        int lsb = 8 * (int)(src % 4u);

        if (src >= SEQ_SRC_FIRST_RECORD_BYTE)
            continue;
        /* once for each of the two sets, into the same register */
        cedar_reg_set_field(CEDAR_REG_SEQ_CONST(src / 4u), lsb + 7, lsb,
                            constant[i]);
        cedar_reg_set_field(CEDAR_REG_SEQ_CONST(src / 4u), lsb + 7, lsb,
                            constant[i]);
    }
    for (unsigned i = 0; i < SEQ_STEPS; i++)
        phy->chan_data[i] = constant[i];
}

#define CAL_FLAG_SEQ_PROGRAMMED (1u << 13)
#define FIRST_CHANNEL_CODE      12      /* 2412 MHz */
#define MAC_D38_SWITCH_TIME     0x0c800000u /* 3200 in [31:16] */

/*
 * Synthesiser calibration if it was never done, sequencer programming
 * (once per boot), sequencer defaults.
 *
 * After programming, the record of channel 1 is loaded into the Wi-Fi
 * channel data registers so that the sequencer's Wi-Fi mode has valid
 * data before the first channel change.
 *
 * Section 6.8.
 */
static void seq_setup(struct cedar_phy *phy)
{
    if ((phy->cal.done_flags & CEDAR_CAL_FLAG_SYNTH_DATA) == 0)
        cedar_cal_run_synth(phy);

    if ((phy->cal.done_flags & CAL_FLAG_SEQ_PROGRAMMED) == 0) {
        uint32_t v;

        cedar_seq_program(phy);
        cedar_synth_load_channel(phy, FIRST_CHANNEL_CODE);
        v = cedar_hal_reg_read(CEDAR_REG_MAC_D38);
        cedar_hal_reg_write(CEDAR_REG_MAC_D38,
                            (v & 0x0000ffffu) | MAC_D38_SWITCH_TIME);
        phy->cal.done_flags |= CAL_FLAG_SEQ_PROGRAMMED;
    }
    cedar_seq_defaults();
}

/*
 * The RF half of initialisation, steps A1 to A8.
 *
 * Section 6.
 */
void cedar_init_rf_half(struct cedar_phy *phy)
{
    bias_setup(phy);
    cedar_rf_power_up(false);
    synth_probe(phy);
    cedar_i2c_defaults(phy);
    /* Always true during init: the "initialised" flag is up but the
     * re-entry flag is not yet. */
    if (!phy->reentry || !phy->initialised)
        pbus_park();
    seq_setup(phy);
}

/* ------------------------------------------------------------------ */
/* Section 8: gain memory defaults                                     */
/* ------------------------------------------------------------------ */

/* The list memory is addressed through the gain memory port with
 * 0x200 added to the address; bits 17:16 are cleared again after each
 * word. */
#define PBUS_MEM_SELECT         0x200u
#define GAIN_MEM_ADDR_FIELD_MASK 0xfffc00ffu
#define GAIN_MEM_STROBES_CLEAR  0xfffcffffu

/*
 * Load the lists of parallel bus words the hardware plays by itself,
 * most likely one per kind of change of radio state, and record where
 * each list lies.  Twelve lists, 38 words, in two groups of six that
 * differ in one bit of two words; our best guess is one group for
 * Wi-Fi and one for Bluetooth.  The word format is not understood;
 * the words are reproduced as they are.
 *
 * ROM-table entry 12 (rom_set_pbus_mem), replaced.  Section 8.
 */
void cedar_rom12_set_pbus_mem(void)
{
    static const uint32_t words[38] = {
        0x000709ff, 0x001713ff, 0x00f50000, 0x00f60000,
        0x000401ff, 0x001401ff, 0x001801ff,
        0x000403ff, 0x0014f9ff, 0x00f00000, 0x00f10000, 0x00f20000,
        0x000401ff, 0x001401ff, 0x001801ff,
        0x0044ffff, 0x00f30000,
        0x004401ff, 0x005401ff,
        0x000709ff, 0x001717ff, 0x00f50000, 0x00f60000,
        0x000401ff, 0x001401ff, 0x001801ff,
        0x000403ff, 0x0014fdff, 0x00f00000, 0x00f10000, 0x00f20000,
        0x000401ff, 0x001401ff, 0x001801ff,
        0x0044ffff, 0x00f30000,
        0x004401ff, 0x005401ff,
    };
    static const uint8_t list_len[12] = { 4, 3, 5, 3, 2, 2, 4, 3, 5, 3, 2, 2 };
    unsigned pos = 0;

    for (unsigned k = 0; k < 12; k++) {
        unsigned len = list_len[k];
        uint32_t descriptor = (pos + len - 1u) << 8 | pos;
        int lsb = (k & 1u) ? 16 : 0;

        cedar_reg_set_field(CEDAR_REG_PBUS_LIST(k / 2u), lsb + 15, lsb,
                            descriptor);
        for (unsigned j = 0; j < len; j++) {
            uint32_t v;

            cedar_hal_reg_write(CEDAR_REG_GAIN_MEM_DATA, words[pos + j]);
            v = cedar_hal_reg_read(CEDAR_REG_GAIN_MEM_CTRL);
            cedar_hal_reg_write(CEDAR_REG_GAIN_MEM_CTRL,
                                (v & GAIN_MEM_ADDR_FIELD_MASK)
                                | (PBUS_MEM_SELECT + pos + j) << 8);
            v = cedar_hal_reg_read(CEDAR_REG_GAIN_MEM_CTRL);
            cedar_hal_reg_write(CEDAR_REG_GAIN_MEM_CTRL,
                                v & GAIN_MEM_STROBES_CLEAR);
        }
        pos += len;
    }
}

/* ------------------------------------------------------------------ */
/* Section 9: analogue gain words                                      */
/* ------------------------------------------------------------------ */

#define PBUS_RX_ON_2_ALT        0x18b

/*
 * Leave the forced-mode words in a defined receive state: transmit
 * words off, receive chain on with baseband gain 0 and neutral DC
 * words, then the same again with bit 1 of the second enable word
 * set.  Our best guess is that the two passes latch the neutral DC
 * words for both states of that bit.
 *
 * Section 9.
 */
void cedar_pbus_default_words(void)
{
    uint16_t neutral[4] = {
        PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL, PBUS_DC_NEUTRAL,
    };

    cedar_rom48_pbus_debugmode();
    cedar_rom46_pbus_force_test(PBUS_TX_DRIVER, 0);
    cedar_rom46_pbus_force_test(PBUS_PA, 0);
    cedar_rom46_pbus_force_test(PBUS_ENABLES, PBUS_RX_ON);
    cedar_rom46_pbus_force_test(PBUS_ENABLES_2, PBUS_RX_ON_2);
    cedar_rom46_pbus_force_test(PBUS_BB_GAIN, 0);
    cedar_hal_rom55_pbus_set_dco(neutral);
    cedar_rom46_pbus_force_test(PBUS_ENABLES_2, PBUS_RX_ON_2_ALT);
    cedar_rom46_pbus_force_test(PBUS_BB_GAIN, 0);
    cedar_hal_rom55_pbus_set_dco(neutral);
    cedar_hal_rom49_pbus_workmode();
}
