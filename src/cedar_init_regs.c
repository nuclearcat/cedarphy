/*
 * Register defaults of the baseband, the AGC and the MAC-side timing.
 *
 * This is the part of bring-up that is plain register programming: no
 * measurement, no I2C, no delay.  It runs at init once the radio is
 * released, and again at every wake, because the baseband loses its
 * registers when the RF is closed.
 *
 * Little of it is understood.  Where a value has a plausible reading
 * the comment gives it; the rest are the constants the hardware is
 * known to work with.  The order, and the fact that some fields are
 * written twice with the same value, is kept as it is: the sequence is
 * compared access by access against the reference.
 *
 * ROM-table entries 71 and 105 (detector on, background power
 * tracking armed) live here too, because nothing else calls them.
 *
 * spec/init_baseband.md section 7.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* One step: a field update (one read, one write) or, with WHOLE, a
 * plain store of the whole word with no read. */
struct reg_step {
    uint32_t addr;
    uint8_t  msb;
    uint8_t  lsb;
    uint32_t value;
};
#define WHOLE 0xffu
#define FIELD(addr, msb, lsb, value)  { (addr), (msb), (lsb), (value) }
#define WORD(addr, value)             { (addr), WHOLE, 0, (value) }
#define STEPS(t) (t), (unsigned)(sizeof(t) / sizeof((t)[0]))

CEDAR_RAM_WAKE
static void run_steps(const struct reg_step *s, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        if (s[i].msb == WHOLE)
            cedar_hal_reg_write(s[i].addr, s[i].value);
        else
            cedar_reg_set_field(s[i].addr, s[i].msb, s[i].lsb, s[i].value);
    }
}

/*
 * TX timing (section 7.2).
 *
 * The TX sample-rate converter is left in circuit with both ratio
 * terms equal, ratio 1; a frequency offset later makes them differ.
 */
static const struct reg_step tx_timing_steps[] = {
    /* Three 6-bit timing values at once: [28:23] = 30 is the TX
     * timing constant the bandwidth code writes again; 63 and 16 are
     * most likely lead times of the same family. */
    FIELD(CEDAR_REG_BB_TOP, 28, 11, 0x1efd0),
    /* 164: unknown front-end constant, perhaps the PA enable lead. */
    FIELD(CEDAR_BASE_FE + 0x048u, 15, 8, 0xa4),
    FIELD(CEDAR_REG_TX_FILTER, 18, 16, 0),
    FIELD(CEDAR_REG_FETX_STATUS, 30, 30, 0),     /* converter not bypassed */
    WORD(CEDAR_BASE_FE2 + 0x0c4u, 1000000),      /* ratio, first term */
    WORD(CEDAR_BASE_FE2 + 0x0c8u, 1000000),      /* ratio, second term */
    FIELD(CEDAR_REG_SEQ_TX_LEAD, 7, 0, 100),
};

/*
 * OFDM receiver and TX filter defaults (section 7.3).  Step 3 of the
 * section, a combined update of two fields, sits between the two
 * tables.
 */
static const struct reg_step baseband_steps_a[] = {
    /* Sampling-to-carrier ratio for 2437 MHz, 80/2437 * 2^23, with its
     * 23 fraction bits in [28:24]: a default for channel 6 that every
     * channel change replaces. */
    WORD(CEDAR_REG_NRX_CLOCK_RATIO, 0x170433af),
    FIELD(CEDAR_BASE_NRX + 0x0e4u, 22, 22, 0),
};
static const struct reg_step baseband_steps_b[] = {
    WORD(CEDAR_BASE_NRX + 0x104u, 0x51510556),
    WORD(CEDAR_BASE_NRX + 0x108u, 0x51510556),
    /* Written whole, which also says "primary is the lower half"; on
     * wake the bandwidth code sets that bit again when needed. */
    WORD(CEDAR_REG_NRX_PRIMARY, 0x001241fc),
    WORD(CEDAR_BASE_NRX + 0x008u, 0x090b4d20),
    WORD(CEDAR_BASE_NRX + 0x0dcu, 0x0195c83c),
    /* Two 9-bit signed thresholds: -5, and -76, which if it is dBm is
     * close to the 802.11 minimum sensitivity of the lowest rates. */
    FIELD(CEDAR_REG_SENSE_REL_C, 24, 16, 0x1fb),
    FIELD(CEDAR_BASE_RXFE + 0x024u, 17, 9, 0x1b4),
    WORD(CEDAR_BASE_RXFE + 0x094u, 0x01b8dd03),
    FIELD(CEDAR_BASE_NRX + 0x004u, 8, 2, 11),
    WORD(CEDAR_BASE_NRX + 0x0d8u, 0x00000186),
};

/*
 * AGC defaults (section 7.4), then the baseband watchdog.
 *
 * The whole-word write of the RX offset register replaces the table
 * length the RX gain code has just put there with the constant 72.
 * That is the same number only because the Wi-Fi table generated at
 * init ends at index 72.
 */
static const struct reg_step agc_steps[] = {
    FIELD(CEDAR_BASE_RXFE + 0x004u, 16, 16, 0),
    FIELD(CEDAR_REG_RX_GAIN_BT, 13, 7, 60),
    FIELD(CEDAR_REG_RX_GAIN_BT, 6, 0, 60),
    WORD(CEDAR_BASE_RXFE + 0x0c4u, 0x6450403f),
    /* [5:4] = 1: AGC running.  The rest is AGC timing and step sizes. */
    WORD(CEDAR_REG_AGC_MODE, 0x03c1a4d5),
    WORD(CEDAR_BASE_RXFE + 0x094u, 0x01b8dd03),
    /* Forced gain index 50, table length 72, RX offset -2; then one
     * pulse of the "force the gain index" enable, presumably to latch
     * a start value. */
    WORD(CEDAR_REG_RX_OFFSET_OFDM, 0x324048fe),
    FIELD(CEDAR_REG_RX_OFFSET_OFDM, 23, 23, 1),
    FIELD(CEDAR_REG_RX_OFFSET_OFDM, 23, 23, 0),
    FIELD(CEDAR_REG_NOISE_FLOOR, 2, 0, 4),
    FIELD(CEDAR_REG_NOISE_FLOOR, 30, 30, 1),
    FIELD(CEDAR_REG_AGC_DETECT, 7, 0, 191),
    FIELD(CEDAR_BASE_RXFE + 0x028u, 8, 0, 0x1ba),     /* -70, twice */
    FIELD(CEDAR_BASE_RXFE + 0x0f8u, 17, 9, 0x1ba),
    FIELD(CEDAR_REG_AGC_RESTART, 27, 27, 0),
    FIELD(CEDAR_BASE_RXFE + 0x088u, 7, 0, 5),
    FIELD(CEDAR_BASE_RXFE + 0x104u, 15, 15, 0),
    FIELD(CEDAR_REG_AGC_LEVEL, 23, 16, 0x9c),
    /* Baseband watchdog: most likely its enable, then reset enable
     * with a time-out and a key in the low bits. */
    FIELD(CEDAR_REG_BB_WDT_INT, 31, 31, 1),
    WORD(CEDAR_REG_BB_WDT_RESET, 0x401800aa),
};

/*
 * Baseband enable (section 7.5): an unknown option bit, then three
 * off-on cycles of the enable, which is left on.  The repeated edges
 * perhaps clock a reset through logic that has no running clock yet.
 */
static const struct reg_step enable_steps[] = {
    FIELD(CEDAR_REG_WIFI_BB_CFG, 28, 28, 1),
    FIELD(CEDAR_REG_WIFI_BB_CFG, 1, 1, 0),
    FIELD(CEDAR_REG_WIFI_BB_CFG, 1, 1, 1),
    FIELD(CEDAR_REG_WIFI_BB_CFG, 1, 1, 0),
    FIELD(CEDAR_REG_WIFI_BB_CFG, 1, 1, 1),
    FIELD(CEDAR_REG_WIFI_BB_CFG, 1, 1, 0),
    FIELD(CEDAR_REG_WIFI_BB_CFG, 1, 1, 1),
    /* Frequency-tracking options of the OFDM and of the 802.11b
     * receiver (section 7.6); a guess. */
    FIELD(CEDAR_BASE_NRX + 0x0b8u, 31, 29, 1),
    FIELD(CEDAR_BASE_RXFE + 0x85cu, 3, 0, 0),
};

/*
 * After the detector and the noise estimator are on: one AGC field
 * (52, which the whole-word default above already holds), the antenna
 * control default (single antenna, no diversity), four unknown bytes,
 * and the 802.11b receiver options (sections 7.8 and 7.9).  The last
 * six are an alternative set to plain defaults; several look like
 * detection thresholds made less sensitive to false alarms.
 */
static const struct reg_step final_steps[] = {
    FIELD(CEDAR_REG_AGC_MODE, 17, 11, 0x34),
    WORD(CEDAR_REG_ANT_CTRL, 0x0000e000),
    WORD(CEDAR_BASE_RXFE + 0x120u, 0x1e101e1c),
    FIELD(CEDAR_REG_RX_OFFSET_11B, 23, 16, 0x80),
    FIELD(CEDAR_REG_AGC_DETECT, 23, 16, 0x0c),  /* detection threshold */
    FIELD(CEDAR_BASE_RXFE + 0x094u, 15, 9, 0x6e),
    FIELD(CEDAR_BASE_RXFE + 0x0f0u, 7, 0, 128),
    FIELD(CEDAR_BASE_RXFE + 0x0b8u, 11, 11, 1),
    FIELD(CEDAR_REG_SENSE_REL_C, 24, 16, 0x1ff),      /* -1 */
    FIELD(CEDAR_REG_SENSE_REL_C, 13, 8, 0x21),
    FIELD(CEDAR_REG_SENSE_REL_D, 15, 10, 0x21),
    FIELD(CEDAR_REG_SENSE_REL_D, 3, 0, 3),
    FIELD(CEDAR_BASE_RXFE + 0x804u, 15, 12, 9),
    FIELD(CEDAR_BASE_RXFE + 0x104u, 8, 0, 0x1e2),     /* -30 */
};

/* TX digital filter selection and an unknown byte, in one update. */
#define TX_FILTER_INIT_MASK   0x000060ffu
#define TX_FILTER_INIT_VALUE  0x000060a5u

/* Detector control bits.  The names are guesses from how they are
 * used: two power-down or test bits, the front-end side of the
 * detector enable, and a gain or path selection. */
#define REG_PWDET_CTRL        (CEDAR_BASE_SEQ + 0x05cu)
#define REG_FE_PWDET          (CEDAR_BASE_FE + 0x0c0u)

/*
 * ROM-table entry 71 (rom_en_pwdet), void ().
 *
 * Switch the TX power detector and its ADC path on.
 *
 * spec/init_baseband.md section 7.7.
 */
CEDAR_RAM_WAKE
void cedar_rom71_en_pwdet(void)
{
    cedar_reg_set_field(REG_PWDET_CTRL, 23, 23, 0);
    cedar_reg_set_field(REG_PWDET_CTRL, 21, 21, 0);
    cedar_reg_set_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_CONTINUOUS, 0);
    cedar_reg_set_field(REG_FE_PWDET, 7, 7, 1);
    cedar_reg_set_field(CEDAR_REG_PWDET_STATUS, 7, 6, 3);
    cedar_pwdet_adc_setup();
}

/*
 * ROM-table entry 105 (rom_tx_pwctrl_bg_init), void ().
 *
 * Detector on, then arm the background power tracking: from here on
 * the hardware samples the detector during transmissions.
 */
CEDAR_RAM_WAKE
void cedar_rom105_tx_pwctrl_bg_init(void)
{
    cedar_rom71_en_pwdet();
    cedar_reg_set_field(CEDAR_REG_PWDET_MEAS, 1, 1, 1);
}

/*
 * The whole register init.
 *
 * It starts by taking the calibrated analogue TX gain pair as the
 * current one.  At init that has already happened; on wake this is
 * where it happens.
 */
CEDAR_RAM_WAKE
void cedar_init_registers(struct cedar_phy *phy)
{
    uint32_t v;

    phy->cur_pa_code = phy->cal.cal_pa_code;
    phy->cur_bb_gain = phy->cal.cal_bb_gain;

    run_steps(STEPS(tx_timing_steps));
    cedar_bw_tx_delay(false);

    run_steps(STEPS(baseband_steps_a));
    v = cedar_hal_reg_read(CEDAR_REG_TX_FILTER);
    cedar_hal_reg_write(CEDAR_REG_TX_FILTER,
                        (v & ~TX_FILTER_INIT_MASK) | TX_FILTER_INIT_VALUE);
    run_steps(STEPS(baseband_steps_b));

    run_steps(STEPS(agc_steps));
    run_steps(STEPS(enable_steps));

    cedar_rom105_tx_pwctrl_bg_init();
    /* The hardware's own noise floor estimator: on, first measurement
     * armed. */
    cedar_hal_rom30_noise_floor_auto_set();

    run_steps(STEPS(final_steps));
}
