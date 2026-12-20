/*
 * TX I/Q calibration, Wi-Fi and Bluetooth.
 *
 * The two arms of the transmit modulator never match exactly: a gain
 * error and a phase error between them put an image of the signal on
 * the other side of the carrier.  A gain correction (5 bits signed)
 * and a phase correction (6 bits signed) cancel it.
 *
 * The errors are measured with the test tone and the TX power
 * detector.  The tone generator can send four special signals; how we
 * read them: the same tone on both arms in phase, with one arm
 * inverted, and on either arm alone.  The powers of the first two
 * differ with the phase error, those of the last two with the gain
 * error, and the differences, scaled, are directly the corrections to
 * apply.  So this is an estimate-and-correct loop, not a search for a
 * minimum.
 *
 * One calibration serves one baseband gain setting; Wi-Fi keeps two
 * words (and a third made through the loopback path), Bluetooth one
 * per row of its DC table.  The gain memory writers consume them.
 *
 * spec/cal_tx_dc_iq.md sections 5 to 9.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Test tone generator.  Beyond the fields the ROM's tone start uses
 * (step, attenuation, bit 18 enable), the measurement sets bits 19
 * and 21, which seem to put the same real tone on both arms, and
 * [27:24], which then chooses the test signal. */
#define REG_TONE              (CEDAR_BASE_FE + 0x0b8u)
#define TONE_KEPT             0xf0000000u
#define TONE_SAME_ON_BOTH     0x002c0000u   /* bits 18, 19, 21 */
#define TONE_ATTEN_SHIFT      10
#define TONE_SIGNAL           27, 24
#define TONE_SIGNAL_SHIFT     24
#define TONE_SIGNAL_INVERTED  1     /* after "in phase", 0 */
#define TONE_SIGNAL_OTHER_ARM 8     /* after "one arm", 4 */
#define REG_TONE_STEP_LOW     (CEDAR_BASE_FE2 + 0x0a8u)
#define TONE_STEP_LOW_FIRST   1, 0
#define TONE_FIRST            1
#define TONE_CHANGE_US        10
#define TONE_SETTLE_US        2

/* Parallel bus words (bus, word). */
#define PBUS_ENABLES_2        1, 1
#define PBUS_BB_GAIN          1, 2
#define PBUS_BT_PATH          2u

/* Modes of one calibration. */
#define MODE_WIFI             0
#define MODE_BT               1     /* Bluetooth transmit path */
#define MODE_LOOPBACK         2     /* through the loopback path */

#define GAIN_CORR_MAX         15
#define PHASE_CORR_MAX        31
/* The single-arm signals carry half the power; 3 dB less attenuation
 * keeps the detector at the same level for both pairs. */
#define SINGLE_ARM_BOOST      12
/* Level the detector should read before the search: signal between
 * 600/1024 and 1000/1024 of its reference; moved 1 dB at a time. */
#define LEVEL_MIN             600
#define LEVEL_MAX             1000
#define LEVEL_STEP            4
#define LEVEL_PASSES          4
#define ATTEN_MAX             120
/* Tone attenuation that stands for digital gain 0, and the tone
 * attenuation units per dB of baseband gain. */
#define ATTEN_BASE            43
#define ATTEN_PER_DB          4
#define LOOPBACK_BOOST        40    /* 10 dB */
#define CAL_LEVEL             2     /* power level whose attenuation */
#define CAL_ANCHOR            3     /* sets the tone level */

static int asr(int v, unsigned n)
{
    return v >= 0 ? v >> n : ~(~v >> n);
}

/* Baseband gain of a gain code in dB, as far as it can be told: 1 dB
 * per unit of bits [13:6] and 6 dB for each of bits 0..5.  The five
 * Wi-Fi settings come out as 4, 6, 8, 10 and 12. */
static int gain_weight(uint16_t code)
{
    unsigned w = (code >> 6) & 0xffu;

    for (unsigned bit = 0; bit < 6; bit++)
        if (code & (1u << bit))
            w += 6;
    return (uint8_t)w;
}

/*
 * One pair of detector readings with two of the special test signals:
 * in phase then one arm inverted (sel 0), or one arm then the other
 * (sel 1).  Each reading is the ROM's linear power, four conversions.
 * The tone is left on.
 *
 * Unlike the ROM's tone start this always uses the fine step unit:
 * the step divided by four in the generator and its two low bits in
 * the other register.
 *
 * Section 5.
 */
void cedar_rom78_txiq_get_mis_pwr(uint8_t sel, uint8_t atten, int16_t step,
                                  int16_t *p1, int16_t *p2, bool flag)
{
    uint32_t old = cedar_hal_reg_read(REG_TONE);
    uint32_t fields = (uint32_t)asr(step, 2) | TONE_SAME_ON_BOTH
                      | (uint32_t)sel << 26
                      | (uint32_t)(uint8_t)(0u - atten) << TONE_ATTEN_SHIFT;

    cedar_hal_reg_write(REG_TONE, (old & TONE_KEPT) | (fields & ~TONE_KEPT));
    cedar_reg_set_field(REG_TONE_STEP_LOW, TONE_STEP_LOW_FIRST,
                        (uint32_t)step & 3u);
    cedar_hal_delay_us(TONE_CHANGE_US);
    *p1 = cedar_hal_rom77_txtone_linear_pwr(flag);
    cedar_reg_set_field(REG_TONE, TONE_SIGNAL,
                        (((uint32_t)sel << 3) | ((sel ^ 1u) & 1u)) & 15u);
    cedar_hal_delay_us(TONE_CHANGE_US);
    *p2 = cedar_hal_rom77_txtone_linear_pwr(flag);
}

/*
 * Find the gain and phase correction for the transmitter as it is set
 * up now.
 *
 * atten, step: the test tone.  out[0], out[1]: gain and phase
 * correction, not yet clamped to their fields (the registers hold the
 * clamped values).
 *
 * Three rounds of "measure the residual, subtract it"; then up to
 * four measurements of what is left, whose rounded mean is subtracted
 * once more, unless one of them finds both residuals below 2, which
 * ends the search with the setting as it is.  The gain residual is
 * 64 times the relative power difference of the two arms, the phase
 * residual 128 times the difference over the sum of the other pair:
 * about 0.07 dB and 0.45 degrees a unit, if the signals are what they
 * seem.
 *
 * All the arithmetic on the corrections is 8-bit and wraps, and the
 * detector sums are 16-bit and can wrap to a negative divisor; none
 * of it is guarded, as in the reference.
 *
 * Section 6.
 */
void cedar_txiq_cover(uint8_t atten, int16_t step, int8_t *out, bool flag)
{
    int boosted = (int8_t)(uint8_t)(atten - SINGLE_ARM_BOOST);
    uint8_t g = 0, p = 0, sum_g = 0, sum_p = 0;

    if (boosted < 0)
        boosted = 0;

    for (unsigned it = 0; ; it++) {
        int16_t p1, p2;
        int32_t d;
        uint8_t e_gain, e_phase;

        if (it < 4) {
            g = (uint8_t)cedar_hal_rom74_txiq_set_reg((int8_t)g, true);
            p = (uint8_t)cedar_hal_rom74_txiq_set_reg((int8_t)p, false);
        }

        cedar_rom78_txiq_get_mis_pwr(1, (uint8_t)boosted, step, &p1, &p2,
                                     flag);
        d = p1 < p2 ? p1 : p2;
        if (d == 0)
            d = 1;
        e_gain = (uint8_t)(unsigned)asr(((int32_t)(p2 - p1) * 2048) / d + 16,
                                        5);
        out[0] = (int8_t)e_gain;

        cedar_rom78_txiq_get_mis_pwr(0, atten, step, &p1, &p2, flag);
        d = (int16_t)(uint16_t)(unsigned)(p1 + p2);
        if (d == 0)
            d = 1;
        e_phase = (uint8_t)(unsigned)asr(((int32_t)(p1 - p2) * 4096) / d
                                         + 16, 5);
        out[1] = (int8_t)e_phase;

        if (it < 3) {
            p = (uint8_t)(p - e_phase);
            g = (uint8_t)(g - e_gain);
            continue;
        }
        sum_p = (uint8_t)(sum_p + e_phase);
        sum_g = (uint8_t)(sum_g + e_gain);
        if (cedar_hal_rom80_abs_temp((int8_t)e_gain) < 2
            && cedar_hal_rom80_abs_temp((int8_t)e_phase) < 2)
            break;
        if (it == 6) {
            g = (uint8_t)(unsigned)(g - asr((int8_t)sum_g + 2, 2));
            p = (uint8_t)(unsigned)(p - asr((int8_t)sum_p + 2, 2));
            break;
        }
    }

    (void)cedar_hal_rom74_txiq_set_reg((int8_t)g, true);
    (void)cedar_hal_rom74_txiq_set_reg((int8_t)p, false);
    out[0] = (int8_t)g;
    out[1] = (int8_t)p;
}

/* The correction pair as the 11-bit word of a gain memory entry: gain
 * in [10:6], phase in [5:0], each clamped to its field. */
static uint16_t pack_iq_word(int8_t g, int8_t p)
{
    unsigned gw, pw;

    if (g > GAIN_CORR_MAX)
        gw = (unsigned)GAIN_CORR_MAX << 6;
    else if (g < -GAIN_CORR_MAX)
        gw = ((unsigned)-GAIN_CORR_MAX & 0x1fu) << 6;
    else
        gw = ((unsigned)g & 0x1fu) << 6;
    if (p > PHASE_CORR_MAX)
        pw = PHASE_CORR_MAX;
    else if (p < -PHASE_CORR_MAX)
        pw = (unsigned)-PHASE_CORR_MAX & 0x3fu;
    else
        pw = (unsigned)p & 0x3fu;
    return (uint16_t)(gw | pw);
}

/*
 * One TX I/Q calibration: set the transmitter up at a baseband gain
 * with its carrier-leak correction in place, bring the tone to a
 * level the detector reads well, find the correction and pack it.
 *
 * bb_gain: the baseband gain code.  dc_row: the four DC words for it;
 * in the loopback mode they are not read but searched afresh and
 * written there, the operating point being another.  out: receives
 * the correction word.  tone, atten: tone step and where the level
 * adjustment starts.  mode: MODE_WIFI, MODE_BT (the Bluetooth path
 * bit, set here a second time after the chain power-up has set it),
 * MODE_LOOPBACK; any other value is MODE_WIFI.
 *
 * The correction acts from its register only while "from the gain
 * memory" is off, so that is cleared for the search and set again.
 * The tone register is put back as found, which also undoes the test
 * signal selection that the tone stop leaves.  After the loopback
 * mode both sample clocks are off.
 *
 * The level adjustment's 8-bit attenuation wraps: below 4 a step down
 * gives 252..255, which is sent as it is and ends as 0; above 127 it
 * ends as 0 too, not as the maximum.
 *
 * Section 7.
 */
void cedar_txiq_cal_one(struct cedar_phy *phy, uint16_t bb_gain,
                        uint16_t *dc_row, uint16_t *out, uint8_t tone,
                        uint8_t atten, uint8_t mode)
{
    uint32_t saved;
    int8_t corr[2];
    int a;

    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_ENABLE, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_FROM_GAIN_MEM, 0);
    cedar_txcal_mode_on(phy, mode == MODE_BT);
    cedar_rom46_pbus_force_test(PBUS_BB_GAIN, bb_gain);
    if (mode == MODE_BT) {
        uint16_t r = cedar_hal_rom47_pbus_rd(PBUS_ENABLES_2);

        cedar_rom46_pbus_force_test(PBUS_ENABLES_2,
                                    (uint16_t)(r | PBUS_BT_PATH));
        cedar_hal_rom55_pbus_set_dco(dc_row);
    } else if (mode == MODE_LOOPBACK) {
        cedar_hal_rom10_loopback_mode_en(true);
        cedar_rom70_txdc_cal_v70(dc_row);
    } else {
        cedar_hal_rom55_pbus_set_dco(dc_row);
    }

    saved = cedar_hal_reg_read(REG_TONE);
    for (unsigned pass = 0; pass < LEVEL_PASSES; pass++) {
        int r;

        cedar_hal_rom17_start_tx_tone_step(true, tone, atten, false, 0, 0);
        cedar_hal_delay_us(TONE_SETTLE_US);
        r = asr(cedar_hal_rom77_txtone_linear_pwr(false), 2);
        if (r > LEVEL_MAX)
            atten = (uint8_t)(atten + LEVEL_STEP);
        else if (r >= LEVEL_MIN)
            break;
        else
            atten = (uint8_t)(atten - LEVEL_STEP);
    }
    a = (int8_t)atten;
    if (a > ATTEN_MAX)
        a = ATTEN_MAX;
    if (a < 0)
        a = 0;

    cedar_txiq_cover((uint8_t)a, tone, corr, false);
    cedar_rom73_txcal_work_mode();
    *out = pack_iq_word(corr[0], corr[1]);
    cedar_hal_reg_write(REG_TONE, saved);
    if (mode == MODE_LOOPBACK)
        cedar_hal_rom10_loopback_mode_en(false);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_FROM_GAIN_MEM, 1);
}

/* Tone attenuation for a calibration at a baseband gain: where the
 * power calibration found the mid level's target, moved by as much as
 * this gain exceeds the one the power calibration ran at, so that the
 * output power stays the same. */
static int cal_atten(const struct cedar_phy *phy, uint16_t bb_gain, int base)
{
    int x = (int16_t)(uint16_t)(unsigned)(ATTEN_PER_DB
                * (gain_weight(bb_gain) - gain_weight(phy->cur_bb_gain))
                + base);

    if (x < 0)
        return 0;
    return x > ATTEN_MAX ? ATTEN_MAX : x;
}

/*
 * Step B7 of init: the two Wi-Fi corrections, at baseband gains 0x20
 * (used for gain indexes 0 to 3) and 0x30 (index 4), and a third
 * through the loopback path at 0x30 with the tone 10 dB stronger;
 * sets flag bit 14.  Does nothing when the flag is already set.
 *
 * It comes after the power calibration because it takes the tone
 * level from the attenuation table.  The DC table is read, not
 * written: the search the loopback calibration runs goes to a buffer
 * that is thrown away.
 *
 * Section 8.
 */
void cedar_tx_iq_calibrate(struct cedar_phy *phy)
{
    static const struct { uint16_t bb; uint8_t row; } cal[2] = {
        { 0x20, 1 }, { 0x30, 4 },
    };
    uint16_t discarded[4] = { 0, 0, 0, 0 };
    int base, att = 0;

    if (phy->cal.done_flags & CEDAR_CAL_FLAG_TX_IQ)
        return;

    base = phy->cal.tx_atten[CAL_ANCHOR][CAL_LEVEL] + ATTEN_BASE;
    if (base < 0)
        base = 0;
    for (unsigned j = 0; j < 2; j++) {
        att = cal_atten(phy, cal[j].bb, base);
        cedar_txiq_cal_one(phy, cal[j].bb, phy->cal.tx_dc[cal[j].row],
                           &phy->cal.tx_iq[j], 128, (uint8_t)att, MODE_WIFI);
    }
    att -= LOOPBACK_BOOST;
    if (att < 0)
        att = 0;
    cedar_txiq_cal_one(phy, 0x30, discarded, &phy->cal.loopback_iq, 128,
                       (uint8_t)att, MODE_LOOPBACK);
    phy->cal.done_flags |= CEDAR_CAL_FLAG_TX_IQ;
}

/*
 * The Bluetooth corrections, one per row of the Bluetooth DC table;
 * sets flag bit 11.  The caller tests the flag.
 *
 * The same calibration with the Bluetooth path selected and the tone
 * at 1.25 MHz, inside the narrower Bluetooth filter.  Level and
 * analogue gain pair are the Wi-Fi ones.
 *
 * Section 9.
 */
void cedar_bt_tx_iq_calibrate(struct cedar_phy *phy)
{
    static const uint16_t gain[3] = { 0, 0x20, 0x30 };
    int base = phy->cal.tx_atten[CAL_ANCHOR][CAL_LEVEL] + ATTEN_BASE;

    for (unsigned i = 0; i < 3; i++)
        cedar_txiq_cal_one(phy, gain[i], phy->cal.bt_tx_dc[i],
                           &phy->cal.bt_tx_iq[i], 32,
                           (uint8_t)cal_atten(phy, gain[i], base), MODE_BT);
    phy->cal.done_flags |= CEDAR_CAL_FLAG_BT_TX_IQ;
}
