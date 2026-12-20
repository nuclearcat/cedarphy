/*
 * TX power calibration.
 *
 * On channels 6, 1 and 11 a test tone stands in for a frame and the
 * power detector says what leaves the PA.  Per channel two things are
 * found: by how much the power targets have to come down because the
 * PA compresses before it reaches the top one (the backoff), and for
 * each of the six power levels the digital attenuation at which the
 * output meets its target.  The run-time code interpolates both
 * between the three channels; channel 14 takes channel 11's results.
 *
 * On channel 6, in the middle of the band and first, the analogue
 * gain is chosen as well: the PA code with which the lowest level
 * needs about 5 dB of digital attenuation.
 *
 * spec/cal_tx_power.md section 5.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define CAL_TONE_STEP        128
/* Tone attenuation that stands for digital gain 0: the searches return
 * attenuations relative to it. */
#define ATTEN_BASE           43
#define LOWEST_LEVEL         5
#define NUM_ANCHORS          4
#define ANCHOR_OTHER         3      /* channel 14, and any other */

/* Front-end register that receives the backoff found for each anchor
 * channel, one byte each.  Nothing here reads it; it looks like a way
 * to show the result to test software. */
#define REG_BACKOFF_SHOW     (CEDAR_BASE_FE + 0x0f8u)

/* Parallel bus words (bus, word) of the PA code and the baseband
 * gain. */
#define PBUS_PA              5, 1
#define PBUS_BB_GAIN         1, 2

/* Analogue gain choice. */
#define GAIN_KEEP_MIN        12     /* lowest level's attenuation with */
#define GAIN_KEEP_MAX        28     /* which the pair in use is kept */
#define GAIN_AIM             20     /* attenuation aimed at otherwise */
#define GAIN_KEEP_HEADROOM   49     /* base + 6 */
#define GAIN_NEW_START       69

/* Backoff search: two tone levels 6.5 dB apart; an ideal PA shows 52
 * between them in 1/8 dB. */
#define STEP_APART           26
#define TOP_TARGET_HIGH      76     /* 19 dBm */
#define LOW_TARGET_FIXED     50     /* 12.5 dBm */
#define DIFF_COMPRESSED      44     /* 1 dB of compression or more */
#define DIFF_LINEAR          48     /* less than 0.5 dB */
#define ATTEN_HIGH_MAX       123
#define LOW_POWER_GIVE_UP    80     /* 10 dBm in 1/8 dBm */
#define BACKOFF_ROUNDS       10

/* The byte-sized searches start from the shared starting attenuation
 * and need the detector offset. */
static int8_t search_one(struct cedar_phy *phy, uint8_t target)
{
    int8_t r;

    cedar_rom97_rfcal_pwrctrl(CAL_TONE_STEP, &target, 1, ATTEN_BASE, &r,
                              phy->pwdet_offset,
                              (int8_t)phy->tone_atten_start, false);
    return r;
}

static void force_gain_pair(const struct cedar_phy *phy)
{
    cedar_rom46_pbus_force_test(PBUS_PA, phy->cur_pa_code);
    cedar_rom46_pbus_force_test(PBUS_BB_GAIN, phy->cur_bb_gain);
}

/*
 * Choose the analogue gain, with the radio on channel 6.
 *
 * The tone attenuation that gives the lowest level's target with the
 * pair in use is found.  If it is 3 to 7 dB of digital attenuation
 * the pair stays.  Otherwise the PA code whose gain brings it to about
 * 5 dB is selected, with the one baseband gain Wi-Fi uses.  The
 * carrier-leak corrections forced at the start are those of the old
 * baseband gain and are not changed.
 *
 * A PA code in use that is not a table code counts as gain 0 here.
 *
 * The starting attenuation left for the next search after a change
 * errs by about the gain change; it costs passes, not accuracy.
 *
 * Section 5.3.
 */
void cedar_tx_power_gain_choice(struct cedar_phy *phy)
{
    uint8_t g;
    int8_t r;
    int16_t got;

    force_gain_pair(phy);
    g = cedar_rom67_txbbgain_to_index(phy->cur_bb_gain);
    cedar_hal_rom55_pbus_set_dco(phy->cal.tx_dc[g]);

    r = search_one(phy, phy->cal.level_target[LOWEST_LEVEL]);
    if (r >= GAIN_KEEP_MIN && r <= GAIN_KEEP_MAX) {
        phy->tone_atten_start = (uint8_t)(r + GAIN_KEEP_HEADROOM);
        return;
    }
    got = cedar_tx_analog_gain_select((int16_t)(GAIN_AIM - r),
                                      &phy->cur_pa_code, &phy->cur_bb_gain,
                                      true, 0);
    force_gain_pair(phy);
    phy->tone_atten_start = (uint8_t)(GAIN_NEW_START - got);
}

/*
 * Measure how far the PA is from delivering the top target without
 * compressing.
 *
 * Two tone levels 6.5 dB apart are compared: "diff" is their measured
 * distance in 1/8 dB, 52 for a linear PA; 44 or less means the upper
 * one is compressed by 1 dB or more.  The lower level starts where
 * the detector reads 6.5 dB below the top target (12.5 dBm when that
 * target is above 19 dBm), so the upper one is at the target if the
 * PA is linear.  Per round: while the upper level falls short of the
 * target without compressing, the attenuation is lowered by the
 * shortfall; while it compresses, both levels back off by 0.5 dB.
 * The search gives up when the lower level has come down to 10 dBm,
 * at the ends of the attenuation range, and after ten rounds.
 *
 * Returns the backoff: how far the upper level's power then is below
 * the top target, 0.25 dB, rounded up, 0 or more.  *linear is set
 * when the last comparison showed less than 0.5 dB of compression.
 *
 * The starting attenuation is left at the upper level's first value.
 *
 * Section 5.4.
 */
int16_t cedar_tx_power_backoff_search(struct cedar_phy *phy, bool *linear)
{
    uint8_t t0 = phy->cal.level_target[0];
    int thr = 2 * t0;
    uint8_t low_target;
    bool raising;               /* "mode 1": closing in from below */
    int8_t r;
    uint8_t a_low, a_top;       /* attenuation of the lower and of the
                                   upper power level */
    int last = 0;
    int p_top = 0, diff = 0;

    if (t0 > TOP_TARGET_HIGH) {
        low_target = LOW_TARGET_FIXED;
        raising = true;
    } else {
        low_target = (uint8_t)(t0 - STEP_APART);
        raising = false;
    }
    r = search_one(phy, low_target);
    a_low = (uint8_t)(r + ATTEN_BASE);
    a_top = (uint8_t)(r + ATTEN_BASE - STEP_APART);
    phy->tone_atten_start = a_low;

    for (int it = 0; ; ) {
        int p_low;
        bool below, first = it == 0, stop = false;
        enum { RAISE, CHECK, GO_ON } next;

        if ((int8_t)a_top < 0)
            a_top = 0;
        if ((int8_t)a_low > ATTEN_HIGH_MAX)
            a_low = ATTEN_HIGH_MAX;
        p_top = cedar_rom95_meas_tone_pwr_db(phy, (int8_t)a_top);
        p_low = cedar_rom95_meas_tone_pwr_db(phy, (int8_t)a_low);
        diff = (int16_t)(uint16_t)(unsigned)(p_top - p_low);
        below = p_top < thr;

        if (below && first && diff > DIFF_COMPRESSED && !raising) {
            next = RAISE;
        } else if (!raising) {
            next = CHECK;
        } else {
            raising = false;
            next = diff > DIFF_COMPRESSED - 1 ? RAISE : GO_ON;
        }
        if (next == RAISE) {
            if (diff > DIFF_COMPRESSED || below) {
                raising = true;
                stop = !below;
                next = GO_ON;
            } else {
                next = CHECK;
            }
        }
        if (next == CHECK) {
            if (diff > DIFF_COMPRESSED)
                break;
            if (last >= diff && diff > DIFF_COMPRESSED - 1)
                break;
            raising = false;
        }
        if (p_low <= LOW_POWER_GIVE_UP || stop
            || (int8_t)a_low == ATTEN_HIGH_MAX || a_top == 0)
            break;

        if (raising) {
            /* Lower the attenuation by about half the shortfall
             * (1/8 dB against 0.25 dB steps). */
            int d = p_top - thr;
            uint8_t c;
            int lim;

            if (diff > DIFF_LINEAR && first) {
                c = (uint8_t)(unsigned)(d / 2 - 1);
                lim = 2 * (int8_t)c;
            } else {
                c = 252;
                lim = -8;
            }
            if (lim < d)
                c = (uint8_t)(unsigned)((d - 1) / 2);
            a_top = (uint8_t)(a_top + c);
            a_low = (uint8_t)(a_top + STEP_APART);
            last = 0;
        } else {
            a_low = (uint8_t)(a_top + STEP_APART + 2);
            a_top = (uint8_t)(a_top + 2);
            last = diff;
        }
        if (++it == BACKOFF_ROUNDS)
            break;
    }

    *linear = diff > DIFF_LINEAR;
    thr = 2 * phy->cal.level_target[0];
    if (p_top >= thr)
        return 0;
    return (int16_t)((thr - p_top + 1) >> 1);
}

/* Anchor of a channel: 1, 6 and 11 are anchors 0, 1 and 2. */
static unsigned anchor_of(uint8_t channel)
{
    switch (channel) {
    case 1:  return 0;
    case 6:  return 1;
    case 11: return 2;
    default: return ANCHOR_OTHER;
    }
}

/*
 * Calibrate on one channel: retune, set the output network for the
 * channel, choose the analogue gain if this is channel 6, find the
 * backoff, then the attenuation of each level for the targets less
 * the backoff.
 *
 * opt: 1 for the backoff search; anything else calibrates without a
 * backoff (init always passes 1).
 *
 * The backoff search runs twice and the two are averaged, unless a
 * run finds no backoff and a linear PA.  The targets come down by at
 * most 6 dB while the stored backoff keeps the full value; the
 * run-time code applies the same cap.
 *
 * Section 5.2.
 */
void cedar_tx_power_cal_channel(struct cedar_phy *phy, uint8_t channel,
                                uint8_t opt)
{
    unsigned j = anchor_of(channel);
    uint8_t target[CEDAR_NUM_LEVELS];
    int b = 0;

    cedar_synth_retune(phy, (int8_t)channel, phy->board.xtal_sel, 0);
    cedar_rom91_set_txcap_reg(phy->cal.tx_cap, channel);
    if (channel == 6)
        cedar_tx_power_gain_choice(phy);

    if (opt == 1) {
        bool linear;
        int b1 = cedar_tx_power_backoff_search(phy, &linear);

        if (!(b1 == 0 && linear)) {
            int b2 = cedar_tx_power_backoff_search(phy, &linear);

            if (!(b2 == 0 && linear))
                b = ((int16_t)(uint16_t)(unsigned)(b1 + b2) + 1) / 2;
        }
    }

    cedar_hal_rom99_target_power_add_backoff(target, phy->cal.level_target,
                                             (int16_t)b);
    phy->cal.backoff_anchor[j] = (int16_t)b;
    cedar_reg_set_field(REG_BACKOFF_SHOW, 8 * j + 7, 8 * j, (uint8_t)b);
    phy->tone_atten_start = (uint8_t)(phy->tone_atten_start + b);
    cedar_rom97_rfcal_pwrctrl(CAL_TONE_STEP, target, CEDAR_NUM_LEVELS,
                              ATTEN_BASE, phy->cal.tx_atten[j],
                              phy->pwdet_offset,
                              (int8_t)phy->tone_atten_start, false);
    phy->tone_atten_start =
        (uint8_t)(phy->cal.tx_atten[j][LOWEST_LEVEL] + ATTEN_BASE);
}

/*
 * Step B6 of init, for a radio whose power calibration is not done
 * yet; sets flag bit 20 and records the analogue gain pair chosen.
 *
 * Leaves the radio on channel 11, calibration mode off and the
 * detector on.  The "current channel" is set to 14 although no such
 * channel was tuned: it seems to mark that no channel is set up yet,
 * and the channel change at the end of init replaces it.
 *
 * Section 5.1.
 */
void cedar_tx_power_calibrate(struct cedar_phy *phy, uint8_t opt)
{
    cedar_txcal_mode_on(phy, 0);
    cedar_tx_power_cal_channel(phy, 6, opt);
    cedar_tx_power_cal_channel(phy, 1, opt);
    cedar_tx_power_cal_channel(phy, 11, opt);

    phy->cal.backoff_anchor[3] = phy->cal.backoff_anchor[2];
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
        phy->cal.tx_atten[3][k] = phy->cal.tx_atten[2][k];
    cedar_rom73_txcal_work_mode();

    phy->cal.done_flags |= CEDAR_CAL_FLAG_TX_POWER;
    phy->cal.cal_bb_gain = phy->cur_bb_gain;
    phy->cal.cal_pa_code = phy->cur_pa_code;
    phy->cal.channel = 14;
}
