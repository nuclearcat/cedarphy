/*
 * What the transmitter calibrations share: the calibration mode, the
 * power detector read with a test tone, and the search for the tone
 * attenuation that meets a target power.
 *
 * A calibration puts the transmitter under software control, sends a
 * tone from the baseband tone generator (5 MHz from the carrier
 * throughout) and reads the power detector at the PA output.  The
 * tone's attenuation is in 0.25 dB; the detector readings are
 * logarithmic, 1/16 dB per unit once the board's detector offset is
 * added, and are averaged down to 1/8 or 1/4 dB where they are used.
 *
 * spec/cal_tx_power.md sections 1 and 2.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define CAL_TONE_STEP        128    /* 5 MHz with the fine step unit */
#define TONE_FIRST           1      /* the first of the generators */
#define CONVERSION_US        10
#define TONE_SETTLE_US       2

/* Parallel bus words (bus, word). */
#define PBUS_RX_BB_OFF       0u     /* receive chain baseband setting */

/* Arithmetic shift right for a value that may be negative. */
static int asr(int v, unsigned n)
{
    return v >= 0 ? v >> n : ~(~v >> n);
}

/*
 * Transmitter under software control: analogue blocks driven by forced
 * words instead of the gain memory, the transmit chain powered with
 * the analogue gain in use and the carrier-leak corrections that
 * belong to it, the DAC clock running, the detector and its ADC on.
 *
 * pa_flag: goes into bit 8 of the PA word.  The Wi-Fi calibrations
 * pass 0; the Bluetooth power calibration passes 1, which makes the
 * transmit set-up read the second enable word back and add what is
 * most likely a Bluetooth-mode switch of the transmit chain.
 *
 * Section 1.1.
 */
void cedar_txcal_mode_on(struct cedar_phy *phy, uint8_t pa_flag)
{
    uint8_t g;

    cedar_rom48_pbus_debugmode();
    cedar_rom54_pbus_xpd_tx_on(
        (uint16_t)(phy->cur_pa_code | (uint16_t)((uint16_t)pa_flag << 8)),
        phy->cur_bb_gain);
    g = cedar_rom67_txbbgain_to_index(phy->cur_bb_gain);
    cedar_hal_rom55_pbus_set_dco(phy->cal.tx_dc[g]);
    cedar_rom15_set_txclk_en(true);
    cedar_rom71_en_pwdet();
}

/*
 * And back: tone off, DAC clock off, receive chain words forced once,
 * the bus back to the gain memory.  The detector stays on.
 *
 * Section 1.2.
 */
void cedar_rom73_txcal_work_mode(void)
{
    cedar_hal_rom19_stop_tx_tone(TONE_FIRST);
    cedar_rom15_set_txclk_en(false);
    cedar_hal_rom52_pbus_xpd_rx_on(PBUS_RX_BB_OFF);
    cedar_hal_rom49_pbus_workmode();
}

/*
 * One detector conversion.
 *
 * A conversion delivers eight samples: most likely two of the ADC
 * baseline, two of a reference level and two of the detector output
 * (the first two are not used).  *sig and *ref receive signal and
 * reference with the baseline removed, each the sum of two samples,
 * not below 0.  Returns the mean of four of the samples, which only
 * the ROM's linear reading can ask for.
 *
 * The wait for the conversion has no time limit, as in the reference.
 *
 * Section 1.5.
 */
int16_t cedar_rom76_get_fm_sar_dout(int16_t *sig, int16_t *ref)
{
    uint16_t d[8];
    int base, s, r;

    cedar_reg_set_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_START, 0);
    cedar_reg_set_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_START, 1);
    cedar_hal_delay_us(CONVERSION_US);
    while (cedar_reg_get_field(CEDAR_REG_PWDET_STATUS, CEDAR_PWDET_STATE)
           != 0)
        ;
    cedar_rom75_read_sar_dout(d);
    base = d[6] + d[7];
    s = d[2] + d[3];
    r = d[4] + d[5];
    *sig = (int16_t)(s >= base ? s - base : 0);
    *ref = (int16_t)(r >= base ? r - base : 0);
    return (int16_t)((d[3] + d[4] + d[5] + d[6]) >> 2);
}

/*
 * Power of the tone at one attenuation, in 1/8 dB: the mean of four
 * readings, halved.  Conversion starts with no settling time after
 * the tone comes on.
 *
 * Section 1.8.
 */
int16_t cedar_rom95_meas_tone_pwr_db(struct cedar_phy *phy, int8_t atten)
{
    int16_t sum = 0;

    cedar_hal_rom17_start_tx_tone_step(true, CAL_TONE_STEP, (uint8_t)atten,
                                       false, 0, 0);
    for (unsigned i = 0; i < 4; i++)
        sum = (int16_t)(uint16_t)((unsigned)sum + (unsigned)
                  cedar_hal_rom94_get_power_db(phy->pwdet_offset));
    cedar_hal_rom19_stop_tx_tone(TONE_FIRST);
    return (int16_t)((sum + 4) / 8);
}

#define SEARCH_ATTEN_MAX     100    /* 25 dB */
#define SEARCH_ERR_MAX       24     /* one correction: 6 dB at most */
#define SEARCH_PASSES        10
#define SEARCH_OUT_MIN       (-24)
#define SEARCH_SPREAD_MAX    50     /* lowest to highest level, 12.5 dB */
#define SEARCH_NO_PREV       2

/*
 * For each target power, find the tone attenuation at which the
 * detector reads it.
 *
 * tone: the tone's frequency step.  target[0..n-1]: powers in
 * 0.25 dBm, highest first.  out[0..n-1]: the attenuation found for
 * each, less "base" (43 in every use, which makes the results the
 * digital attenuation of the level), not below -24.  offset: the
 * detector offset.  start: where the search begins for the last,
 * lowest target.
 *
 * The targets are taken from the lowest power up.  Per pass the power
 * is measured (mean of two readings, 0.25 dBm) and the attenuation
 * moved by the error; errors above half a dB are applied at three
 * quarters, to damp overshoot where the PA is not linear.  A level is
 * done when it is on target after a correction, when it hunts between
 * one unit above and below (the lower power is kept), when the
 * attenuation is at a limit, or after ten passes; a level that is on
 * target at once is measured a second time.  The search for the next
 * level starts where this one ended, moved by the difference of the
 * targets.
 *
 * If the highest level ends more than 12.5 dB from the lowest it is
 * pulled in, presumably for a top level the PA cannot reach.
 *
 * Section 2.  The reference runs on bytes outside its arrays for n of
 * 0 or above 128; here such a call only switches the tone off.
 */
void cedar_rom97_rfcal_pwrctrl(uint8_t tone, const uint8_t *target,
                               uint8_t n, uint8_t base, int8_t *out,
                               uint16_t offset, int8_t start, bool print)
{
    int16_t delta = 0;

    if (n == 0 || n > 128) {
        cedar_hal_rom19_stop_tx_tone(TONE_FIRST);
        return;
    }

    for (int k = n - 1; k >= 0; k--) {
        int want = target[k];
        int prev = SEARCH_NO_PREV;
        int att = 0;
        int o;

        if (k < n - 1)
            delta = (int16_t)(uint16_t)(unsigned)(delta + target[k + 1]
                                                  - target[k]);
        for (int it = 0; ; ) {
            int16_t r1, r2;
            int m, err;

            att = start - (int8_t)(uint8_t)(unsigned)-delta;
            if (att < 0)
                att = 0;
            if (att > SEARCH_ATTEN_MAX)
                att = SEARCH_ATTEN_MAX;
            cedar_hal_rom17_start_tx_tone_step(true, tone, (uint8_t)att,
                                               false, 0, 0);
            cedar_hal_delay_us(TONE_SETTLE_US);
            r1 = cedar_hal_rom94_get_power_db(offset);
            r2 = cedar_hal_rom94_get_power_db(offset);
            m = asr((int16_t)(uint16_t)((unsigned)r1 + (unsigned)r2) + 4,
                    3);
            if (m < 0)
                m = 0;
            err = m - want;
            if (err < -SEARCH_ERR_MAX)
                err = -SEARCH_ERR_MAX;
            if (err > SEARCH_ERR_MAX)
                err = SEARCH_ERR_MAX;
            if (print)
                cedar_hal_printf("pwr cal: pass %d, %d for %d, err %d, "
                                 "delta %d, atten %d\n", it, m, want, err,
                                 delta, att);
            if ((err == 0 && it > 0) || (err == -1 && prev == 1)
                || prev == 0 || (att == 0 && err < 0)
                || (att == SEARCH_ATTEN_MAX && err > 0))
                break;
            if (err >= -2 && err <= 2)
                delta = (int16_t)(uint16_t)(unsigned)(delta + err);
            else
                delta = (int16_t)(uint16_t)(unsigned)(delta + err
                                                      - asr(err, 2));
            if (++it == SEARCH_PASSES)
                break;
            prev = err;
        }
        o = (int8_t)(uint8_t)(unsigned)(att - base);
        out[k] = (int8_t)(o < SEARCH_OUT_MIN ? SEARCH_OUT_MIN : o);
    }
    if (out[n - 1] - out[0] > SEARCH_SPREAD_MAX)
        out[0] = (int8_t)(uint8_t)(unsigned)(out[n - 1] - SEARCH_SPREAD_MAX);
    cedar_hal_rom19_stop_tx_tone(TONE_FIRST);
}
