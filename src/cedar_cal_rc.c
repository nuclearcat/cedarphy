/*
 * RC filter calibration: the measurement.
 *
 * The channel filters are RC filters, and on-chip resistors and
 * capacitors vary by ten percent and more from chip to chip.  The bias
 * block has a circuit that compares an on-chip RC time constant with a
 * clock derived from the crystal and reports the result as a 6-bit
 * code.  The capacitor codes of the filters are scaled with it, so
 * that the corners land where they should on this chip.
 *
 * This is done once; the raw code and the six capacitor codes are kept
 * in the saved calibration block.  Applying the codes to the filter
 * block is the caller's business (step B2 of cedar_init_bb.c), and it
 * does that at every boot.
 *
 * spec/cal_synth_rc.md section 4, spec/init_baseband.md section 2.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Bias block registers of the measurement.  Only the shape of the
 * sequence tells what they are: two fixed settings, a divider that
 * brings the crystal to a common reference rate, an enable, a start
 * pulse, and the result. */
#define BIAS_REG_RC_SETUP     6u    /* [4:0] <- 2 */
#define BIAS_REG_REF          0u    /* [5:4] <- 2 */
#define BIAS_REG_RC_CTRL      4u    /* [7:4] divider, bit 3 start, bit 0
                                       enable */
#define BIAS_REG_RC_RESULT    5u    /* [5:0] the code */
#define RC_SETUP_VALUE        2u
#define RC_REF_VALUE          2u
/* 40/11, 26/7 and 24/6 MHz: 3.6 to 4 MHz. */
#define RC_DIV_40MHZ          11u
#define RC_DIV_26MHZ          7u
#define RC_DIV_24MHZ          6u
/* A clock gate in the block at 0x68 that feeds the measurement. */
#define ADC_REG_CLOCK_GATE    1u
#define ADC_RC_CLOCK_BIT      5u
/* There is no "done" bit: the code is read after a fixed wait. */
#define RC_CONVERSION_US      100u

/* The formulas.  Every code is linear in the raw code plus 56; the
 * factors are the filter's nominal time constant over the wanted
 * corner.  The receive corners are fixed, the transmit corners are
 * parameters. */
#define RC_RAW_BIAS           56u
#define RC_SCALE_20           750u
#define RC_SCALE_40           620u
#define RC_SCALE_BT           400u
#define RX_CORNER_20          95u
#define RX_CORNER_40          195u
#define BT_CORNER             30u
#define RC_CODE_OFFSET        57u
#define RC_CODE_DIVISOR       10u
#define RC_CODE_MAX           127
#define RC_CODE_MIN_TX        2
#define RC_CODE_MIN_RX        14

/* One capacitor code.  The arithmetic is unsigned 32-bit and may wrap
 * for corner parameters far from the defaults; the clamp then looks
 * at the low 16 bits as a signed number.  A corner of 0 would be a
 * division by zero (in the reference, a processor exception); it is
 * taken as a quotient of 0 here. */
static uint8_t rc_code(uint32_t x, uint32_t scale, uint32_t corner,
                       int lower)
{
    uint32_t q = corner ? x * scale / corner : 0;
    uint32_t v = (q - RC_CODE_OFFSET) / RC_CODE_DIVISOR;
    int16_t s = (int16_t)(uint16_t)v;

    if (s > RC_CODE_MAX)
        return RC_CODE_MAX;
    if (s < lower)
        return (uint8_t)lower;
    return (uint8_t)v;
}

/*
 * The six capacitor codes for a raw code: Wi-Fi transmit and receive
 * at 20 and at 40 MHz, and the Bluetooth filter twice.
 *
 * spec/init_baseband.md section 2, "the code formulas".
 */
void cedar_rc_filter_codes(struct cedar_phy *phy, uint8_t raw)
{
    uint32_t x = (uint8_t)(raw + RC_RAW_BIAS);
    uint8_t bt;

    phy->cal.filter_cap[0] = rc_code(x, RC_SCALE_20, phy->tx_corner_20,
                                     RC_CODE_MIN_TX);
    phy->cal.filter_cap[2] = rc_code(x, RC_SCALE_40, phy->tx_corner_40,
                                     RC_CODE_MIN_TX);
    phy->cal.filter_cap[1] = rc_code(x, RC_SCALE_20, RX_CORNER_20,
                                     RC_CODE_MIN_RX);
    phy->cal.filter_cap[3] = rc_code(x, RC_SCALE_40, RX_CORNER_40,
                                     RC_CODE_MIN_RX);
    bt = rc_code(x, RC_SCALE_BT, BT_CORNER, RC_CODE_MIN_TX);
    phy->cal.bt_filter_cap[0] = bt;
    phy->cal.bt_filter_cap[1] = bt;
}

static void bias_field(uint8_t reg, uint8_t msb, uint8_t lsb, uint8_t v)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_BIAS, CEDAR_I2C_BIAS_HOST, reg, msb,
                             lsb, v);
}

static void rc_clock_gate(uint8_t on)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_ADC, CEDAR_I2C_ADC_HOST,
                             ADC_REG_CLOCK_GATE, ADC_RC_CLOCK_BIT,
                             ADC_RC_CLOCK_BIT, on);
}

/*
 * Measure, compute and store the codes; sets flag bit 23.  The caller
 * tests the flag.
 *
 * The clock gate and the enable are switched off again afterwards
 * whatever they were before.
 *
 * spec/cal_synth_rc.md section 4.1.
 */
void cedar_rc_filter_measure(struct cedar_phy *phy)
{
    uint8_t div, raw;

    bias_field(BIAS_REG_RC_SETUP, 4, 0, RC_SETUP_VALUE);
    bias_field(BIAS_REG_REF, 5, 4, RC_REF_VALUE);
    if (phy->board.xtal_sel == 1)
        div = RC_DIV_26MHZ;
    else if (phy->board.xtal_sel == 2)
        div = RC_DIV_24MHZ;
    else
        div = RC_DIV_40MHZ;
    bias_field(BIAS_REG_RC_CTRL, 7, 4, div);
    rc_clock_gate(1);
    bias_field(BIAS_REG_RC_CTRL, 0, 0, 1);
    /* Start: a falling, then a rising edge. */
    bias_field(BIAS_REG_RC_CTRL, 3, 3, 0);
    bias_field(BIAS_REG_RC_CTRL, 3, 3, 1);
    cedar_hal_delay_us(RC_CONVERSION_US);
    raw = cedar_hal_i2c_read_mask(CEDAR_I2C_BIAS, CEDAR_I2C_BIAS_HOST,
                                  BIAS_REG_RC_RESULT, 5, 0);
    phy->cal.rc_raw = raw;
    rc_clock_gate(0);
    bias_field(BIAS_REG_RC_CTRL, 0, 0, 0);

    cedar_rc_filter_codes(phy, raw);
    phy->cal.done_flags |= CEDAR_CAL_FLAG_RC_FILTER;
}
