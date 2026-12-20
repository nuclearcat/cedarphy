/*
 * Supply and temperature reference.
 *
 * Before the power calibration the 3.3 V supply is measured with the
 * power detector's ADC, whose input is switched to an internal divider
 * of the supply for one conversion, and the chip temperature is read.
 * Both are recorded with the calibration results.  The power targets
 * of the board data are copied into the calibration block at the same
 * time: from here on they are part of the calibration, and it is the
 * copy that the power calibration and the run-time code use.
 *
 * The supply deficit is also worked out in 0.25 dB, but only recorded:
 * nothing applies it to the targets.
 *
 * spec/cal_tx_power.md section 4.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Detector controller: bit 23 most likely routes the supply divider
 * into the conversion instead of the detector; what bit 21 is, is not
 * known, it is only ever cleared. */
#define REG_PWDET_CTRL        (CEDAR_BASE_SEQ + 0x05cu)
#define PWDET_CTRL_SUPPLY     23, 23
#define PWDET_CTRL_BIT21      21, 21
#define REG_FE_PWDET          (CEDAR_BASE_FE + 0x0c0u)
#define FE_PWDET_ON           7, 7
/* ADC2's internal test input, where the supply divider arrives. */
#define SENS_SAR2_EN_TEST     4, 4
#define PWDET_SAMPLE_TIME     4
/* The analogue side of the same switch, in the RF transmitter block. */
#define TXRF_REG_SUPPLY_PATH  9u
#define TXRF_SUPPLY_PATH_BIT  7u
#define CONVERSION_US         10

/* ADC code of the nominal supply (3.3 V if full scale is 4.0 V), and
 * its logarithm. */
#define SUPPLY_NOMINAL        3379
#define LOG_FRAC_BITS         3

static void supply_path(uint8_t on)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_TXRF, CEDAR_I2C_TXRF_HOST,
                             TXRF_REG_SUPPLY_PATH, TXRF_SUPPLY_PATH_BIT,
                             TXRF_SUPPLY_PATH_BIT, on);
}

static void wait_idle(void)
{
    while (cedar_reg_get_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_STATE)
           != 0)
        ;
}

/*
 * Measure the supply: the rounded mean of the eight samples of one
 * conversion, 12 bits.
 *
 * The ADC is handed to the detector controller and powered up (the
 * firmware counts these requests; none is given back here), its input
 * switched to the supply divider for the conversion and back.  The
 * settings made on the way that are not specific to the supply stay.
 * The waits have no time limit, as in the reference.
 *
 * Section 4.2.
 */
uint16_t cedar_rom102_phy_get_vdd33(void)
{
    uint16_t d[8];
    unsigned sum = 0;

    cedar_reg_set_field(CEDAR_REG_SENS_SAR_START_FORCE,
                        CEDAR_SENS_SAR2_PWDET_CCT, PWDET_SAMPLE_TIME);
    cedar_reg_set_field(REG_FE_PWDET, FE_PWDET_ON, 1);
    cedar_hal_set_xpd_sar(true);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_READ_CTRL2,
                        CEDAR_SENS_SAR2_PWDET_FORCE, 1);
    supply_path(1);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_START_FORCE, SENS_SAR2_EN_TEST,
                        1);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_ATTEN2,
                        CEDAR_SENS_SAR2_ATTEN_LAST, 0);
    cedar_reg_set_field(REG_PWDET_CTRL, PWDET_CTRL_SUPPLY, 1);
    cedar_reg_set_field(REG_PWDET_CTRL, PWDET_CTRL_BIT21, 0);
    wait_idle();
    cedar_reg_set_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_START, 0);
    cedar_reg_set_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_START, 1);
    cedar_hal_delay_us(CONVERSION_US);
    wait_idle();
    cedar_rom75_read_sar_dout(d);
    for (unsigned i = 0; i < 8; i++)
        sum += d[i];
    supply_path(0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_START_FORCE, SENS_SAR2_EN_TEST,
                        0);
    cedar_reg_set_field(REG_PWDET_CTRL, PWDET_CTRL_SUPPLY, 0);
    return (uint16_t)((sum + 4) >> 3);
}

/*
 * Step B5 of init; sets flag bit 22.  Does nothing when the flag is
 * already set.
 *
 * The deficit: the logarithm gives 48 units per factor of two, 1/8 dB
 * for a voltage ratio; half of that, rounded, is the deficit in
 * 0.25 dB.  2900 against the nominal 3379 gives -6, that is -1.5 dB.
 *
 * Section 4.1.
 */
void cedar_supply_temp_ref(struct cedar_phy *phy)
{
    uint16_t v;
    uint8_t c = 0;
    uint32_t t, word;

    if (phy->cal.done_flags & CEDAR_CAL_FLAG_SUPPLY_REF)
        return;

    v = cedar_rom102_phy_get_vdd33();
    if (v < SUPPLY_NOMINAL) {
        int lv = cedar_rom93_linear_to_db(v, LOG_FRAC_BITS);
        int ln = cedar_rom93_linear_to_db(SUPPLY_NOMINAL, LOG_FRAC_BITS);
        int twice = (int8_t)(uint8_t)(unsigned)(2 * (lv - ln)) + 2;

        c = (uint8_t)(unsigned)(twice >= 0 ? twice >> 2 : ~(~twice >> 2));
    }
    t = cedar_hal_temp_sens_read();
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
        phy->cal.level_target[k] = phy->board.target_power[k];
    /* The three results share one stored word; a temperature code
     * above 255 would spill into the other two, as in the reference. */
    word = (uint32_t)v << 16 | (uint32_t)c << 8 | t;
    phy->cal.cal_temp_code = (uint8_t)word;
    phy->cal.supply_corr = (int8_t)(uint8_t)(word >> 8);
    phy->cal.supply_reading = (uint16_t)(word >> 16);
    phy->cal.done_flags |= CEDAR_CAL_FLAG_SUPPLY_REF;
}
