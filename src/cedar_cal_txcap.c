/*
 * TX capacitor tuning.
 *
 * Three capacitor codes tune the output network of the RF transmitter
 * (PA driver and PA).  On channels 1, 6 and 11 a test tone is sent and
 * each code in turn is moved to the setting at which the power
 * detector reads most: a hill climb on a response that is expected to
 * have one peak.  The results serve the channel groups 1..3, 4..7 and
 * 8..11; the fourth group, 12..14, gets a copy of the third.
 *
 * Before the first search the tone level is brought to about 10 dBm,
 * most likely the middle of the detector's range, where a change of
 * the network shows best.  The attenuation that gives it, less 2 dB,
 * is left as the starting point of the power calibration.
 *
 * spec/cal_tx_power.md section 3.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define CAL_TONE_STEP        128
#define TONE_FIRST           1
#define TONE_SETTLE_US       2

/* The three codes, in the order they are tuned. */
#define TXRF_REG_CAP_0       1u     /* [3:0] */
#define TXRF_REG_CAP_12      2u     /* [3:0] and [6:4] */

struct cap_field {
    uint8_t reg, msb, lsb, top;
};

static const struct cap_field cap_fields[3] = {
    { TXRF_REG_CAP_0, 3, 0, 15 },
    { TXRF_REG_CAP_12, 3, 0, 15 },
    { TXRF_REG_CAP_12, 6, 4, 7 },
};

/* Where the first channel's search starts. */
static const uint8_t cap_start[3] = { 15, 7, 3 };

#define WINDOW_START_ATTEN   80     /* 20 dB */
#define WINDOW_TARGET        40     /* 10 dBm in 0.25 dBm */
#define WINDOW_TOLERANCE     3
#define WINDOW_ROUNDS        4
#define WINDOW_ATTEN_MAX     120
#define POWER_CAL_HEADROOM   8      /* 2 dB */

static void cap_write(const struct cap_field *f, uint8_t code)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_TXRF, CEDAR_I2C_TXRF_HOST, f->reg,
                             f->msb, f->lsb, code);
}

/*
 * Tune the three codes on the channel the radio is on.
 *
 * tone, atten: the test tone.  out[0..2]: the codes found, which are
 * also left in the registers.
 *
 * Each code is swept downward from the value it holds for as long as
 * every step reads strictly more power than the best so far; then,
 * unless a value below the starting one was an improvement, upward
 * from the value above the starting one against the same best.  The
 * power figure is the ROM's linear one, a 16-bit sum that can wrap
 * for a very strong signal; a wrapped reading then counts as no
 * improvement.
 *
 * Section 3.2.
 */
void cedar_rom92_rfcal_txcap(uint8_t tone, uint8_t atten, bool print,
                             uint8_t *out)
{
    cedar_hal_rom17_start_tx_tone_step(true, tone, atten, false, 0, 0);

    for (unsigned s = 0; s < 3; s++) {
        const struct cap_field *f = &cap_fields[s];
        uint8_t first = cedar_hal_i2c_read_mask(CEDAR_I2C_TXRF,
                                                CEDAR_I2C_TXRF_HOST,
                                                f->reg, f->msb, f->lsb);
        int32_t best = 0;
        bool down = false;

        out[s] = first;
        for (unsigned dir = 0; ; ) {
            uint8_t code = first;

            while (code <= f->top) {
                int32_t p;

                cap_write(f, code);
                p = cedar_hal_rom77_txtone_linear_pwr(false);
                if (print)
                    cedar_hal_printf("txcap: code %d, power %d\n", code,
                                     (int)p);
                if (best >= p)
                    break;
                out[s] = code;
                if (dir == 0) {
                    if (code < first)
                        down = true;
                    code = (uint8_t)(code - 1);
                } else {
                    code = (uint8_t)(code + 1);
                }
                best = p;
            }
            if (down || ++dir == 2)
                break;
            first = (uint8_t)(first + 1);
        }
        if (print)
            cedar_hal_printf("txcap: field %u, code %d\n", s, out[s]);
        cap_write(f, out[s]);
    }

    cedar_hal_rom19_stop_tx_tone(TONE_FIRST);
}

/*
 * Bring the tone to 10 dBm within 0.75 dB, in at most four rounds.
 * Too much power is corrected in full, too little at three quarters.
 * Returns the attenuation; the tone is left on.  After the fourth
 * correction the result is taken without measuring it again.
 */
static uint8_t level_window(struct cedar_phy *phy)
{
    uint8_t att = WINDOW_START_ATTEN;

    for (unsigned round = 0; round < WINDOW_ROUNDS; round++) {
        int16_t p, e;
        int a;

        cedar_hal_rom17_start_tx_tone_step(true, CAL_TONE_STEP, att, false,
                                           0, 0);
        cedar_hal_delay_us(TONE_SETTLE_US);
        p = cedar_hal_rom94_get_power_db(phy->pwdet_offset);
        /* 1/16 dB to 0.25 dB, rounding down. */
        e = (int16_t)(uint16_t)((unsigned)(p >= 0 ? p >> 2 : ~(~p >> 2))
                                - WINDOW_TARGET);
        if (e >= -WINDOW_TOLERANCE && e <= WINDOW_TOLERANCE)
            break;
        att = (uint8_t)(att + (e >= 1 ? e : (3 * e) / 4));
        a = (int8_t)att;
        if (a < 0)
            a = 0;
        if (a > WINDOW_ATTEN_MAX)
            a = WINDOW_ATTEN_MAX;
        att = (uint8_t)a;
    }
    return att;
}

/*
 * Step B4 of init: tune the output network on three channels; sets
 * flag bit 18.  Does nothing when the flag is already set.
 *
 * Leaves the radio on channel 11 with that channel's codes in the
 * registers, calibration mode off and the detector on.
 *
 * Section 3.1.
 */
void cedar_tx_cap_tune(struct cedar_phy *phy)
{
    static const uint8_t channels[3] = { 1, 6, 11 };
    uint8_t att = WINDOW_START_ATTEN;

    if (phy->cal.done_flags & CEDAR_CAL_FLAG_TX_CAP)
        return;

    cedar_txcal_mode_on(phy, 0);
    for (unsigned s = 0; s < 3; s++)
        cap_write(&cap_fields[s], cap_start[s]);

    for (unsigned i = 0; i < 3; i++) {
        cedar_synth_retune(phy, (int8_t)channels[i], phy->board.xtal_sel, 0);
        if (i == 0) {
            att = level_window(phy);
            phy->tone_atten_start = (uint8_t)(att - POWER_CAL_HEADROOM);
        }
        cedar_rom92_rfcal_txcap(CAL_TONE_STEP, att, false,
                                &phy->cal.tx_cap[3 * i]);
    }
    /* Channels 12 to 14 use what was found on channel 11. */
    {
        uint8_t c0 = phy->cal.tx_cap[8], c1 = phy->cal.tx_cap[6],
                c2 = phy->cal.tx_cap[7];

        phy->cal.tx_cap[11] = c0;
        phy->cal.tx_cap[9] = c1;
        phy->cal.tx_cap[10] = c2;
    }
    cedar_rom73_txcal_work_mode();
    phy->cal.done_flags |= CEDAR_CAL_FLAG_TX_CAP;
}
