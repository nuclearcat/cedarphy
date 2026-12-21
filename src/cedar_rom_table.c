/*
 * The ROM function table: installing our entries, and the six entries
 * that exist only for the table.
 *
 * A large part of the PHY code is in the chip's mask ROM.  ROM code
 * cannot be patched, so its PHY routines call each other through a
 * table of 106 function pointers in RAM, and firmware puts corrected
 * routines into the table.  The reference library replaces 47 entries;
 * so does this code, with the same 47.  The other 59 keep the ROM's
 * routines.
 *
 * 24 of the 47 are called by ROM routines, so their slots must hold
 * our functions or a ROM routine we start does the wrong thing: the
 * synthesiser and bus primitives, the detector readings, the
 * estimator.  The rest are called through the table by nobody in an
 * image without the RF test libraries; they are installed all the
 * same, so that the table is the reference's in every slot.
 *
 * Six entries have no other use in this code than their slot.  As far
 * as callers can be found, nothing in a Wi-Fi-only image reaches
 * them.
 *
 * spec/standalone.md section 2, spec/rom_table.md.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* ------------------------------------------------------------------ */
/* The six entries (section 2.3)                                       */
/* ------------------------------------------------------------------ */

/* The first tone generator's register; bit 29 most likely says that
 * the generator runs at 160 MHz with a 12-bit phase accumulator rather
 * than at 40 MHz with 10 bits. */
#define REG_TONE1               (CEDAR_BASE_FE + 0x0b8u)
#define TONE_WIDE               (1u << 29)

/* Noise floor readings are 10-bit two's complement in 0.25 dBm, here
 * taken as always negative. */
#define NOISE_FIELD_BIAS        1024
#define NOISE_READING_MAX       (-352)      /* -88 dBm */
#define NOISE_READING_MIN       (-392)      /* -98 dBm */
/* The one-shot measurement: most likely "forced" off and on around a
 * start pulse, and a "done" bit. */
#define NOISE_FORCED            23, 23
#define NOISE_START             25, 25
#define NOISE_DONE              (1u << 24)
#define NOISE_TIMEOUT_US        10000u

static int16_t tone_step(int32_t freq_mhz, bool wide)
{
    /* f * 4096 / 160, or f * 1024 / 160 */
    if (wide)
        return (int16_t)((freq_mhz * 128 / 5) & 0xfff);
    return (int16_t)((freq_mhz * 32 / 5) & 0x3ff);
}

/*
 * Entry 18 (rom_start_tx_tone): start the test tone generator with
 * one or two tones given in MHz from the carrier instead of in the
 * generator's phase step; entry 17 does the rest.  The enables go on
 * as their low eight bits, unmasked, as the reference passes them.
 */
void cedar_rom18_start_tx_tone(int en1, int freq1, int att1, int en2,
                               int freq2, int att2)
{
    bool wide = (cedar_hal_reg_read(REG_TONE1) & TONE_WIDE) != 0;

    cedar_hal_rom17_start_tx_tone_step((uint8_t)en1, tone_step(freq1, wide),
                                       (uint8_t)att1, (uint8_t)en2,
                                       tone_step(freq2, wide),
                                       (uint8_t)att2);
}

/*
 * Entry 20 (rom_bb_bss_bw_40_en): put the baseband into its 40 MHz
 * capable clocking mode.  "Off" does nothing: no other value is ever
 * written through this entry.
 */
void cedar_rom20_bb_bss_bw_40_en(int on)
{
    if (on == 0)
        return;
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_CLOCK_MODE,
                        CEDAR_BB_CLOCK_40MHZ);
}

/*
 * Entry 23 (rom_bb_tx_ht20_cen): by its name, centre a 20 MHz HT
 * transmission in the 40 MHz baseband instead of sending it in one
 * half.  A bit of the MAC block.
 */
void cedar_rom23_bb_tx_ht20_cen(int on)
{
    cedar_reg_set_field(CEDAR_REG_MAC_BW, CEDAR_MAC_BW_TX_HT20_CENTRED,
                        (uint32_t)on & 1u);
}

/* The receiver's measured noise floor, limited to -98..-88 dBm. */
static int16_t noise_reading(void)
{
    int n = (int)(cedar_hal_reg_read(CEDAR_REG_NOISE_MEASURED) & 0x3ffu)
            - NOISE_FIELD_BIAS;

    if (n > NOISE_READING_MAX)
        return NOISE_READING_MAX;
    if (n < NOISE_READING_MIN)
        return NOISE_READING_MIN;
    return (int16_t)n;
}

/*
 * Entry 31 (rom_phy_get_noisefloor): the measured noise floor in
 * 0.25 dBm, limited, and what is most likely the request for a fresh
 * measurement.  The run-time noise tracking does its own reading with
 * wider limits and does not come here.
 */
int16_t cedar_rom31_phy_get_noisefloor(void)
{
    int16_t r = noise_reading();

    cedar_reg_set_field(CEDAR_REG_NOISE_ARM, CEDAR_NOISE_ARM_BIT, 1);
    return r;
}

/*
 * Entry 32 (rom_check_noise_floor): measure the noise floor now.  The
 * measurement is started and given 10 ms by the MAC's microsecond
 * counter.  Returns the limited reading, negative, when it completed
 * in time, and the same reading with its sign turned, 352..392, after
 * a time-out.
 *
 * After the time limit the done bit is looked at once more, but the
 * result counts as timed out whatever that last look shows, as in the
 * reference.
 */
int16_t cedar_rom32_check_noise_floor(void)
{
    uint32_t t0;
    bool late = false;
    int16_t r;

    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, NOISE_FORCED, 0);
    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, NOISE_START, 1);
    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, NOISE_START, 0);
    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, NOISE_FORCED, 1);

    /* The counter is read with plain loads. */
    t0 = cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER);
    for (;;) {
        if (cedar_hal_reg_read(CEDAR_REG_NOISE_FLOOR) & NOISE_DONE)
            break;
        if (late)
            break;
        if (cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER) - t0
            > NOISE_TIMEOUT_US)
            late = true;
    }

    r = noise_reading();
    return late ? (int16_t)-r : r;
}

/*
 * Entry 100 (rom_get_rf_gain_qdb): by its name the size of one step of
 * the PA's analogue gain in 0.25 dB, by gain index: 3.5 dB for the
 * first step down to 1.25 dB, which also stands for index 0 and
 * anything above 6.  Its one caller is a ROM routine nothing calls.
 */
CEDAR_RAM_ALWAYS
uint8_t cedar_rom100_get_rf_gain_qdb(uint8_t index)
{
    static const uint8_t step[6] = { 14, 10, 8, 7, 6, 5 };
    uint8_t k = (uint8_t)(index - 1u);

    return k < 6 ? step[k] : 5;
}

/* ------------------------------------------------------------------ */
/* The install (sections 2.1 and 2.5)                                  */
/* ------------------------------------------------------------------ */

/*
 * Five of our entries need the state, and a table slot has the ROM's
 * signature, which has no room for it.  For those the table gets a
 * small function that supplies the state: that of the most recent
 * install.  A firmware has one state; the pointer exists so that this
 * code does not have to know where it is.
 *
 * The I2C accessors among them are what every bus access ends in, so
 * all of this is in RAM with them.
 */
static struct cedar_phy *table_state;

CEDAR_RAM_WAKE
static int entry25_spur_coef_cfg(int8_t channel, uint16_t freq_mhz,
                                 int8_t bw_cfg)
{
    return cedar_rom25_spur_coef_cfg(table_state, channel, freq_mhz, bw_cfg);
}

CEDAR_RAM_ALWAYS
static void entry33_set_noise_floor(int16_t noise)
{
    cedar_rom33_set_noise_floor(table_state, noise);
}

CEDAR_RAM_ALWAYS
static uint8_t entry37_chip_i2c_read_reg(uint8_t block, uint8_t host,
                                         uint8_t reg)
{
    return cedar_rom37_chip_i2c_read_reg(table_state, block, host, reg);
}

CEDAR_RAM_ALWAYS
static void entry39_chip_i2c_write_reg(uint8_t block, uint8_t host,
                                       uint8_t reg, uint8_t data)
{
    cedar_rom39_chip_i2c_write_reg(table_state, block, host, reg, data);
}

static int16_t entry95_meas_tone_pwr_db(int8_t atten)
{
    return cedar_rom95_meas_tone_pwr_db(table_state, atten);
}

typedef void (*table_entry)(void);

/*
 * Put our 47 entries into the ROM's table.  table is the address the
 * ROM's phy_get_romfuncs() returns; obtaining it, and publishing it
 * where other code looks for it, is the caller's part.  Nothing but
 * the 47 slots is written, no register is touched and no ROM routine
 * is called, so installing again is harmless.
 *
 * phy becomes the state the five state-taking entries work on.
 *
 * The order is that of the reference's stores; nothing depends on it.
 * Entries 0 and 2 are one routine in the reference, and so are 1 and
 * 3; here each has its own, which do the same.
 */
void cedar_rom_table_install(struct cedar_phy *phy, void (**table)(void))
{
    table_state = phy;

    table[43] = (table_entry)cedar_rom43_pbus_force_mode;
    table[56] = (table_entry)cedar_rom56_rfpll_reset;
    table[57] = (table_entry)cedar_rom57_restart_cal;
    table[59] = (table_entry)cedar_rom59_wait_rfpll_cal_end;
    table[102] = (table_entry)cedar_rom102_phy_get_vdd33;
    table[90] = (table_entry)cedar_rom90_chan_interp;
    table[84] = (table_entry)cedar_rom84_pbus_rx_dco_cal;
    table[70] = (table_entry)cedar_rom70_txdc_cal_v70;
    table[25] = (table_entry)entry25_spur_coef_cfg;
    table[12] = (table_entry)cedar_rom12_set_pbus_mem;
    table[13] = (table_entry)cedar_rom13_write_gain_mem;
    table[20] = (table_entry)cedar_rom20_bb_bss_bw_40_en;
    table[23] = (table_entry)cedar_rom23_bb_tx_ht20_cen;
    table[28] = (table_entry)cedar_rom28_bss_cbw40_dig;
    table[29] = (table_entry)cedar_rom29_cbw2040_cfg;
    table[3] = (table_entry)cedar_rom3_enable_agc;
    table[1] = (table_entry)cedar_rom1_phy_enable_agc;
    table[83] = (table_entry)cedar_rom83_dc_iq_est;
    table[105] = (table_entry)cedar_rom105_tx_pwctrl_bg_init;
    table[18] = (table_entry)cedar_rom18_start_tx_tone;
    table[76] = (table_entry)cedar_rom76_get_fm_sar_dout;
    table[78] = (table_entry)cedar_rom78_txiq_get_mis_pwr;
    table[81] = (table_entry)cedar_rom81_iq_est_enable;
    table[82] = (table_entry)cedar_rom82_iq_est_disable;
    table[32] = (table_entry)cedar_rom32_check_noise_floor;
    table[97] = (table_entry)cedar_rom97_rfcal_pwrctrl;
    table[31] = (table_entry)cedar_rom31_phy_get_noisefloor;
    table[71] = (table_entry)cedar_rom71_en_pwdet;
    table[33] = (table_entry)entry33_set_noise_floor;
    table[2] = (table_entry)cedar_rom2_disable_agc;
    table[0] = (table_entry)cedar_rom0_phy_disable_agc;
    table[75] = (table_entry)cedar_rom75_read_sar_dout;
    table[54] = (table_entry)cedar_rom54_pbus_xpd_tx_on;
    table[92] = (table_entry)cedar_rom92_rfcal_txcap;
    table[67] = (table_entry)cedar_rom67_txbbgain_to_index;
    table[68] = (table_entry)cedar_rom68_index_to_txbbgain;
    table[37] = (table_entry)entry37_chip_i2c_read_reg;
    table[39] = (table_entry)entry39_chip_i2c_write_reg;
    table[73] = (table_entry)cedar_rom73_txcal_work_mode;
    table[91] = (table_entry)cedar_rom91_set_txcap_reg;
    table[95] = (table_entry)entry95_meas_tone_pwr_db;
    table[48] = (table_entry)cedar_rom48_pbus_debugmode;
    table[46] = (table_entry)cedar_rom46_pbus_force_test;
    table[15] = (table_entry)cedar_rom15_set_txclk_en;
    table[16] = (table_entry)cedar_rom16_set_rxclk_en;
    table[60] = (table_entry)cedar_rom60_rfpll_set_freq;
    table[100] = (table_entry)cedar_rom100_get_rf_gain_qdb;
}
