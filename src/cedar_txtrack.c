/*
 * Background tracking: closed-loop TX power control and VCO capacitor
 * tracking.
 *
 * The chip has a detector at the PA output, read by the second SAR
 * ADC.  The hardware samples it during a transmitted frame and
 * remembers that frame's rate.  The MAC calls
 * cedar_tx_pwctrl_background() every few transmitted frames; each call
 * looks at one sample at most, converts it to a power, compares it
 * with the target power of the frame's rate class and moves one
 * global correction by a small step.  The gain table is then
 * rewritten, so all gain slots move together.
 *
 * Nothing here loops or waits for a measurement.  Averaging happens
 * across calls, in a leaky accumulator, after a fast start of four
 * measurements that each act on their single sample.
 *
 * The same call lets the synthesiser's tuning capacitor follow
 * temperature by one step; that part is independent of the power
 * part.
 *
 * Units: targets and the correction are in 0.25 dB, measured power
 * and errors in 1/16 dB.  That reading of the detector's unit assumes
 * its output is proportional to power; it has not been verified
 * against an instrument.
 *
 * spec/tx_tracking.md; section numbers below refer to it.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"
#include "cedar_hal.h"

/* Arithmetic shift right, written out because C leaves the right
 * shift of a negative number to the implementation. */
CEDAR_RAM_ALWAYS
static int32_t asr(int32_t v, unsigned n)
{
    return v >= 0 ? v >> n : ~(~v >> n);
}

/* ------------------------------------------------------------------ */
/* Section 9: the ROM-table entries on this path                       */
/* ------------------------------------------------------------------ */

#define PWDET_SAMPLES           8

/*
 * The eight conversions of one detector measurement.  The hardware
 * delivers them inverted.
 *
 * ROM-table entry 75 (rom_read_sar_dout), in the version that the
 * reference library installs over the ROM's own.  Section 9.2.
 */
CEDAR_RAM_ALWAYS
void cedar_rom75_read_sar_dout(uint16_t *out)
{
    for (unsigned i = 0; i < PWDET_SAMPLES; i++)
        out[i] = (uint16_t)(~cedar_hal_reg_read(CEDAR_REG_PWDET_SAMPLE(i))
                            & CEDAR_PWDET_SAMPLE_MASK);
}

/* Logarithm units per factor of two. */
#define LOG_UNITS_PER_OCTAVE    48
/* The argument is a fixed-point number; this many fraction bits leave
 * it as it is. */
#define LOG_NEUTRAL_FRAC_BITS   3

/*
 * Logarithm of x in units of 1/48 of a factor of two: for 16 and up
 * the result is 48 * log2(x / 8) to within a unit.  The top set bit
 * gives the whole octaves and the four bits below it index a table of
 * 48 * log2(1 + i/16).
 *
 * Below 16 it is not a logarithm at all: the table entry for the
 * value itself is returned, 0 for 0.  Such small arguments mean "no
 * signal" to the callers.
 *
 * frac_bits: number of fraction bits in x, in a convention where 3
 * leaves x unscaled.  The power tracking always passes 3 and a
 * non-negative x.
 *
 * ROM-table entry 93 (rom_linear_to_db).  Section 9.3.
 */
CEDAR_RAM_ALWAYS
int16_t cedar_rom93_linear_to_db(int32_t x, uint8_t frac_bits)
{
    static const uint8_t octave_fraction[16] = {
        0, 4, 8, 12, 16, 19, 22, 25, 28, 31, 34, 36, 39, 41, 44, 46,
    };
    uint32_t v;
    int top, n;

    if (frac_bits < LOG_NEUTRAL_FRAC_BITS) {
        v = (uint32_t)x << (LOG_NEUTRAL_FRAC_BITS - frac_bits);
    } else {
        unsigned shift = (unsigned)frac_bits - LOG_NEUTRAL_FRAC_BITS;

        /* SPEC-GAP: spec/tx_tracking.md 9.3 step 1 does not say what a
         * shift of 32 or more gives (frac_bits of 35 and up).  Such a
         * shift is treated as 31 here, which yields the sign. */
        if (shift > 31)
            shift = 31;
        v = (uint32_t)asr(x, shift);
    }

    /* Position of the highest set bit of the 32-bit pattern, -1 for
     * none. */
    top = -1;
    for (int bit = 31; bit >= 0; bit--) {
        if (v & (1u << bit)) {
            top = bit;
            break;
        }
    }
    n = top - 3;
    if (n < 1)
        return octave_fraction[v & 15u];
    return (int16_t)(uint16_t)(unsigned)(LOG_UNITS_PER_OCTAVE * n
               + octave_fraction[(v >> (n - 1)) & 15u]);
}

/*
 * The loop filter: a leaky integrator that turns a stream of errors
 * into occasional unit steps.
 *
 * Each call adds the error to the accumulator and lets 1/2^shift of
 * the old content leak away, so a constant error e settles at
 * e * 2^shift.  When the accumulator reaches the threshold
 * step * 2^(shift + 2), in either direction, a step against the error
 * is returned and the threshold is taken back out, which gives the
 * loop hysteresis.  With the shift of 4 and step of 1 used here the
 * threshold is 64: a step results when the error stays at 4 units
 * (0.25 dB) or more.
 *
 * Returns -step when the output is too high, +step when too low, 0
 * otherwise.
 *
 * ROM-table entry 104 (rom_get_pwctrl_correct).  Section 9.4.
 */
CEDAR_RAM_ALWAYS
int8_t cedar_rom104_get_pwctrl_correct(int16_t err, int16_t *acc,
                                       uint8_t shift, uint8_t step)
{
    /* SPEC-GAP: spec/tx_tracking.md 9.4 does not give the width of
     * the shifts for large "shift" values (the path uses 4).  Counts
     * are limited to what a 32-bit shift can do. */
    unsigned leak_shift = shift > 31 ? 31 : shift;
    unsigned thr_shift = (unsigned)shift + 2 > 31 ? 31 : (unsigned)shift + 2;
    int32_t a = (int16_t)(uint16_t)(uint32_t)(err + *acc
                                              - asr(*acc, leak_shift));
    int32_t thr = (int32_t)((uint32_t)step << thr_shift);

    if (a >= thr) {
        *acc = (int16_t)(uint16_t)(uint32_t)(a - thr);
        return (int8_t)(uint8_t)(0u - step);
    }
    if (a <= -thr) {
        *acc = (int16_t)(uint16_t)(uint32_t)(a + thr);
        return (int8_t)step;
    }
    *acc = (int16_t)a;
    return 0;
}

/*
 * One detector measurement as a power.
 *
 * Of the eight conversions the last two appear to be the ADC's
 * baseline, the two before them a reference level and conversions 1
 * to 3 the detector output; the first is not used, presumably because
 * it has not settled.  Both sums below are six times (mean minus
 * baseline mean), so their ratio is the detector output relative to
 * the reference.  The result is that ratio as a logarithm, plus the
 * calibrated offset that makes it an absolute power.
 *
 * ROM-table entry 103 (rom_get_sar_dout).  Section 9.1.
 */
CEDAR_RAM_ALWAYS
int16_t cedar_rom103_get_sar_dout(uint16_t offset)
{
    uint16_t d[PWDET_SAMPLES];
    int32_t baseline, sig, ref;

    cedar_rom75_read_sar_dout(d);
    baseline = 3 * (d[6] + d[7]);
    sig = 2 * (d[1] + d[2] + d[3]) - baseline;
    if (sig < 0)
        sig = 0;
    ref = 3 * (d[4] + d[5]) - baseline;
    if (ref < 0)
        ref = 0;
    return (int16_t)(uint16_t)(uint32_t)(offset
               + cedar_rom93_linear_to_db(sig, LOG_NEUTRAL_FRAC_BITS)
               - cedar_rom93_linear_to_db(ref, LOG_NEUTRAL_FRAC_BITS));
}

/* ------------------------------------------------------------------ */
/* Sections 3 to 5: requesting a measurement                           */
/* ------------------------------------------------------------------ */

#define SAR_12_BITS             3
#define SAR_PWDET_CCT           4

/*
 * Prepare the second SAR ADC for the detector: powered, handed to the
 * power-detector controller rather than the digital ADC controller,
 * disconnected from every pad, 12 bits, no attenuation.
 *
 * This is repeated for every measurement, most likely because the
 * application's ADC driver shares the converter and may have changed
 * any of it in between.  Every line is its own register update.
 *
 * Section 4.
 */
CEDAR_RAM_WAKE
void cedar_pwdet_adc_setup(void)
{
    cedar_hal_set_xpd_sar(true);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_READ_CTRL2,
                        CEDAR_SENS_SAR2_PWDET_FORCE, 1);
    cedar_reg_set_field(CEDAR_REG_APB_SARADC_CTRL,
                        CEDAR_APB_SARADC_SAR2_MUX, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_READ_CTRL2,
                        CEDAR_SENS_SAR2_DIG_FORCE, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_MEAS_START2,
                        CEDAR_SENS_SAR2_EN_PAD_FORCE, 1);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_MEAS_START2,
                        CEDAR_SENS_SAR2_EN_PAD, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_START_FORCE,
                        CEDAR_SENS_SAR2_BIT_WIDTH, SAR_12_BITS);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_ATTEN2,
                        CEDAR_SENS_SAR2_ATTEN_LAST, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_ATTEN2,
                        CEDAR_SENS_SAR2_ATTEN_FIRST, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_START_FORCE,
                        CEDAR_SENS_SAR2_PWDET_CCT, SAR_PWDET_CCT);
}

/*
 * Request one detector measurement during a coming transmission.  The
 * trigger appears to be edge sensitive: it is always written 0, then
 * 1.
 *
 * Section 3.
 */
CEDAR_RAM_ALWAYS
void cedar_pwdet_arm(struct cedar_phy *phy)
{
    cedar_pwdet_adc_setup();
    cedar_reg_set_field(CEDAR_REG_PWDET_MEAS, CEDAR_PWDET_MEAS_TRIGGER, 0);
    cedar_reg_set_field(CEDAR_REG_PWDET_MEAS, CEDAR_PWDET_MEAS_TRIGGER, 1);
    phy->pwdet_armed = 1;
}

/* ------------------------------------------------------------------ */
/* Sections 6 and 7: temperature                                       */
/* ------------------------------------------------------------------ */

#define TSENS_LATCH_US          1

/*
 * Read the chip's temperature sensor: latch the running conversion,
 * read it, then pulse the sensor's power so that a fresh conversion
 * is ready next time.  The code most likely rises with temperature.
 *
 * Section 6.
 */
CEDAR_RAM_ALWAYS
uint8_t cedar_temp_read(void)
{
    uint32_t v;

    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_DUMP_OUT, 1);
    cedar_hal_delay_us(TSENS_LATCH_US);
    v = cedar_reg_get_field(CEDAR_REG_SENS_SAR_SLAVE_ADDR3,
                            CEDAR_SENS_TSENS_OUT);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_DUMP_OUT, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_POWER_UP, 0);
    cedar_reg_set_field(CEDAR_REG_SENS_SAR_TSENS_CTRL,
                        CEDAR_SENS_TSENS_POWER_UP, 1);
    return (uint8_t)v;
}

#define TEMP_CODES_PER_STEP     7
#define TEMP_STEP_LIMIT         24      /* 6 dB */

/*
 * How much the PA gain is expected to have changed between two
 * temperature codes: one unit of 0.25 dB per 7 codes, at most 6 dB
 * either way.  This appears to be an open-loop estimate; its sign
 * convention and physical basis are not established.
 *
 * Section 7.
 */
CEDAR_RAM_ALWAYS
int16_t cedar_temp_gain_step(uint8_t ref_code, uint8_t code)
{
    int step = ((int)ref_code - (int)code) / TEMP_CODES_PER_STEP;

    if (step < -TEMP_STEP_LIMIT)
        step = -TEMP_STEP_LIMIT;
    else if (step > TEMP_STEP_LIMIT)
        step = TEMP_STEP_LIMIT;
    return (int16_t)step;
}

/* ------------------------------------------------------------------ */
/* Section 2: measure and correct                                      */
/* ------------------------------------------------------------------ */

#define CLASS_11B               16      /* rate class of 802.11b */
#define CLASS_MCS0              0
#define SUB_HT40                3       /* "sub" value of 40 MHz frames */

/* Corrections to the reading by waveform: -0.5 dB for 802.11b and
 * +0.125 dB for 40 MHz.  Our best guess is that the detector's
 * response depends a little on crest factor and bandwidth and that
 * these even it out. */
#define PWDET_ADJ_11B           (-8)
#define PWDET_ADJ_HT40          2

/* Targets below this (8 dBm) are not tracked, most likely because the
 * detector is not accurate at low power. */
#define MIN_TRACKED_TARGET      32
/* A single sample counts for at most 2 dB of error either way. */
#define ERR_CLAMP               32
/* The first measurements act on single samples. */
#define FAST_START_PASSES       4
/* In the fast start, a shortfall of up to 1 dB is ignored. */
#define FAST_START_LOW_DEADBAND (-16)
/* The loop does not add more than 5 dB by itself. */
#define CORRECTION_CEILING      19
/* A step up is taken freely while the output is more than 0.75 dB
 * low. */
#define CLEARLY_LOW_ERR         (-12)
/* Above 19 dBm measured the temperature sensor gets a say. */
#define HIGH_POWER              304
#define PASS_COUNTER_MAX        20
#define FILTER_SHIFT            4
#define FILTER_STEP             1

/* What the hardware latched with the sample. */
struct sampled_frame {
    unsigned code;      /* rate code, rate * 4 + sub */
    unsigned rate;      /* 0..31 */
    unsigned sub;       /* 0..3 */
    unsigned cls;       /* rate class whose target applies */
    bool     long_range; /* one of the two long-range rates */
};

/*
 * Rate class of the sampled frame and the measured power, corrected
 * for the waveform.
 *
 * The classes are those of the slot selection: rates 0..7 are
 * 802.11b; 8..15 the 802.11g rates, each mapped to the HT MCS of the
 * same modulation; 16..23 HT MCS 0..7, with the 40 MHz classes 8..15
 * when sub is 3.  With long range on, rate codes 9 and 10 are the
 * long-range rates and use the 802.11b target.
 *
 * Rates 24..31 (short guard interval) are all compared with the
 * target of MCS 0, whatever their MCS.  That looks like an oversight
 * in the reference; it is reproduced.
 *
 * Section 2.2.
 */
CEDAR_RAM_ALWAYS
static int16_t classify(const struct cedar_phy *phy, struct sampled_frame *f,
                        int16_t raw)
{
    static const uint8_t mcs_of_11g_rate[8] = { 5, 3, 1, 0, 6, 4, 2, 0 };
    int adj = f->sub == SUB_HT40 ? PWDET_ADJ_HT40 : 0;

    f->long_range = false;
    if (f->rate < 8) {
        f->cls = CLASS_11B;
        adj = PWDET_ADJ_11B;
    } else if (f->rate < 24 && phy->long_range != 0
               && (f->rate == 9 || f->rate == 10)) {
        f->cls = CLASS_11B;
        f->long_range = true;
    } else if (f->rate < 16) {
        f->cls = mcs_of_11g_rate[f->rate - 8];
    } else if (f->rate < 24) {
        f->cls = f->sub == SUB_HT40 ? f->rate - 8 : f->rate - 16;
    } else {
        f->cls = CLASS_MCS0;
        adj = 0;
    }
    return (int16_t)(uint16_t)(uint32_t)(raw + adj);
}

/*
 * The fast start: a step from one sample.  About 5/16 of the error
 * when the output is too high and 3/16 when it is too low, with
 * shortfalls up to 1 dB ignored; being more eager downward is the
 * safe direction.  e is the clamped error.
 */
CEDAR_RAM_ALWAYS
static int fast_start_step(int e)
{
    if (e >= 1)
        return -asr(e + asr(e, 2), 2);
    if (e >= FAST_START_LOW_DEADBAND)
        return 0;
    return -asr(e - asr(e, 2), 2);
}

/*
 * The temperature sensor's verdict at high power: step down while the
 * correction applied so far is above what the temperature change
 * since init would explain, otherwise do nothing.  This is our
 * reading of the arithmetic; the intent is a guess.
 *
 * Section 2.3 E.
 */
CEDAR_RAM_ALWAYS
static int temperature_step(const struct cedar_phy *phy, int correction)
{
    int t = -cedar_temp_gain_step(phy->ref_temp_code, cedar_temp_read());

    return t < 0 && t < correction ? -1 : 0;
}

/*
 * Choose this call's correction step, in 0.25 dB.
 *
 * tp: the class's target; err: this sample's error; correction: the
 * total applied so far.
 *
 * A step up (more power) needs more evidence than a step down.  It is
 * never taken once the correction has reached its ceiling.  Past the
 * fast start it is taken freely only while the output is clearly low;
 * otherwise, if the previous applied step was also a step up, only
 * when the error is now higher than it was then by more than one
 * unit.  Our best guess at the reason: this keeps the loop from
 * pumping the gain when steps up do not raise the reading, as with
 * the PA in compression.
 *
 * At high measured power, when the loop asks for nothing, or for a
 * step up the ceiling forbids, the temperature sensor decides
 * instead.
 *
 * Section 2.3.
 */
CEDAR_RAM_ALWAYS
static int choose_step(struct cedar_phy *phy, int tp, int err,
                       int correction)
{
    bool filtered = phy->track_passes >= FAST_START_PASSES;
    bool high_power = phy->track_meas_power > HIGH_POWER;
    int e = 0, c;

    if (tp >= MIN_TRACKED_TARGET) {
        e = err;
        if (e < -ERR_CLAMP)
            e = -ERR_CLAMP;
        else if (e > ERR_CLAMP)
            e = ERR_CLAMP;
    }

    if (filtered) {
        /* An untracked target feeds 0, so that the accumulator
         * decays. */
        c = cedar_rom104_get_pwctrl_correct((int16_t)e,
                                            &phy->cal.track_acc,
                                            FILTER_SHIFT, FILTER_STEP);
        if (c > 0) {
            if (correction > CORRECTION_CEILING)
                return high_power ? temperature_step(phy, correction) : 0;
            if (err < CLEARLY_LOW_ERR)
                return c;
            if (phy->track_last_step != 1)
                return c;
            if (err > phy->track_last_step_err + 1)
                return c;
            return 0;
        }
    } else {
        /* The accumulator is left alone during the fast start. */
        c = tp >= MIN_TRACKED_TARGET ? fast_start_step(e) : 0;
        if (c > 0) {
            if (correction > CORRECTION_CEILING)
                return high_power ? temperature_step(phy, correction) : 0;
            return c;
        }
    }

    /* A step down, or none. */
    if (c == 0 && high_power)
        return temperature_step(phy, correction);
    return c;
}

/*
 * Use the sample the hardware holds: work out the error, choose a
 * step and, if allowed, apply it.
 *
 * apply: let the loop change the gains.  Without it everything is
 * still measured, filtered and recorded.
 * print: write a diagnostic line; this also costs one register read.
 *
 * Section 2.
 */
CEDAR_RAM_ALWAYS
static void measure_and_correct(struct cedar_phy *phy, bool apply,
                                bool print)
{
    struct sampled_frame f;
    uint32_t latched;
    int16_t raw, power, err;
    int tp, correction, step;

    latched = cedar_reg_get_field(CEDAR_REG_PWDET_MEAS,
                                  CEDAR_PWDET_MEAS_RATE);
    f.code = latched & 0x7fu;
    f.rate = f.code >> 2;
    f.sub = latched & 3u;
    raw = cedar_rom103_get_sar_dout(phy->pwdet_offset);

    power = classify(phy, &f, raw);
    phy->track_meas_power = power;

    /* The target is in 0.25 dBm, the measurement in 1/16 dBm.  The
     * difference wraps in 16 bits, as in the reference. */
    tp = (int8_t)phy->class_power[f.cls];
    err = (int16_t)(uint16_t)((uint32_t)(uint16_t)power
                              - (uint32_t)(4 * tp));
    phy->track_err = err;

    correction = phy->cal.track_power;
    step = choose_step(phy, tp, err, correction);

    if (print) {
        /* The last value is the digital gain of slot 5, negated: the
         * digital attenuation of the lowest level. */
        uint32_t dgain = cedar_hal_reg_read(CEDAR_REG_TX_DGAIN_4_7);

        cedar_hal_printf("pwctrl: target %d, measured %d, error %d, "
                         "step %d, acc %d, corr %d, atten %d, "
                         "pa %x, bb %x, code %d, rate %d, chan %d, "
                         "dig %d\n",
                         tp, (int)power, (int)err, step,
                         (int)phy->cal.track_acc, correction,
                         (int)phy->cal.track_atten,
                         (unsigned)phy->cur_pa_code,
                         (unsigned)phy->cur_bb_gain,
                         f.long_range ? 0 : (int)f.code, (int)f.rate,
                         (int)phy->cal.channel,
                         -(int)(int8_t)(uint8_t)(dgain >> 8));
    }

    if (step == 0 || !apply)
        return;

    /* Remember the circumstances of this step for the rule about
     * consecutive steps up.  Nothing bounds the correction from
     * below; steps up stop at the ceiling. */
    phy->track_last_step_err = err;
    phy->cal.track_power = (int8_t)(uint8_t)(unsigned)(correction + step);
    phy->track_last_step = (int8_t)step;
    phy->cal.track_power2 =
        (int8_t)(uint8_t)(unsigned)(phy->cal.track_power2 + step);
    /* For a PA code outside the table the reference library uses,
     * from the tracking loop, whatever an unrelated earlier call left
     * behind; 0 is the rule here (spec/tx_power.md section 9.1, path
     * C).  The case does not arise in normal operation: the step that
     * produces such a code also disables tracking. */
    cedar_tx_apply_gain_table(phy, 0);
    if (print)
        cedar_hal_printf("pwctrl: corr %d, pa %x, bb %x, atten %d\n",
                         (int)phy->cal.track_power,
                         (unsigned)phy->cur_pa_code,
                         (unsigned)phy->cur_bb_gain,
                         (int)phy->cal.track_atten);
}

/* ------------------------------------------------------------------ */
/* Section 8: synthesiser capacitor tracking                           */
/* ------------------------------------------------------------------ */

/* Channel codes are MHz above 2400: 12 for channel 1, 5 per channel,
 * and 84 for channel 14, which is off the grid. */
#define CHAN14_CODE             84
#define LAST_GRID_CHANNEL       13
/* Register of the synthesiser block that holds the running VCO's
 * capacitor code. */
#define SYNTH_REG_VCO_CAP       1

/*
 * Let the VCO's tuning capacitor follow temperature by one step.
 *
 * Between channel changes the VCO drifts.  Each call asks the
 * synthesiser's window comparator once and, if the tuning voltage has
 * left its window, moves the capacitor code by one: in the stored
 * record for the channel and, with a direct write, in the running
 * VCO.  Hardware frequency switching is held off meanwhile to keep
 * the sequencer away from the shared I2C masters and the frequency
 * memory.
 *
 * Not done while Bluetooth owns channel selection or while a software
 * retune is stepping the sequencer.
 *
 * A new code of exactly 0 is stored but not written to the VCO.  This
 * most likely comes from "0" doubling as "no code produced" in the
 * reference rather than from anything about code 0; it is reproduced.
 *
 * Section 8.
 */
CEDAR_RAM_ALWAYS
void cedar_synth_cap_track(struct cedar_phy *phy)
{
    /* Nested inside the caller's critical section. */
    uint32_t key = cedar_hal_enter_critical();

    if (phy->synth_track_enabled != 0
        && cedar_reg_get_field(CEDAR_REG_BB_OWNER, CEDAR_BB_OWNER_BT) == 0
        && phy->sw_retune_active == 0) {
        int ch = phy->cal.channel;
        uint8_t code = ch > LAST_GRID_CHANNEL
                       ? CHAN14_CODE : (uint8_t)(5 * ch + 7);
        uint8_t cap = 0;

        cedar_hw_freq_switch_off();
        if (cedar_synth_cap_correct(code, true, &cap) != 0 && cap != 0)
            cedar_hal_i2c_write(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                                SYNTH_REG_VCO_CAP, cap);
        if (phy->hold_wifi_channel == 0)
            cedar_hw_freq_switch_on(phy);
    }

    cedar_hal_exit_critical(key);
}

/* ------------------------------------------------------------------ */
/* Section 1: the entry point                                          */
/* ------------------------------------------------------------------ */

/*
 * Is there a detector sample that can be used?
 *
 * Either a single measurement was requested here and the hardware
 * reports it finished, or the detector runs continuously; and in both
 * cases only while the detector's state machine is idle.  The status
 * register is read two or three times, each test on a fresh read.
 */
CEDAR_RAM_ALWAYS
static bool sample_ready(const struct cedar_phy *phy)
{
    bool pending = cedar_reg_get_field(CEDAR_REG_PWDET_STATUS,
                                       CEDAR_PWDET_PENDING) != 0;

    if (pending || phy->pwdet_armed != 1) {
        if (cedar_reg_get_field(CEDAR_REG_PWDET_STATUS,
                                CEDAR_PWDET_CONTINUOUS) == 0)
            return false;
    }
    return cedar_reg_get_field(CEDAR_REG_PWDET_STATUS,
                               CEDAR_PWDET_STATE) == 0;
}

/*
 * One step of background tracking (exported as tx_pwctrl_background).
 *
 * The power part is skipped while tracking is disabled (the power
 * ceiling is below the lowest level) and once after a channel change,
 * when the sample in the hardware still belongs to the old channel.
 * In those cases the measured power keeps its old value; when the
 * loop ran but found no usable sample it is set to 0.
 *
 * Whatever happened, the detector is then re-armed and the VCO
 * capacitor tracked.  In single-measurement mode the calls therefore
 * alternate: one finds nothing and arms, the next uses the finished
 * sample and clears the armed flag, the one after arms again.
 *
 * The reference also computes the target power per level before
 * measuring and never uses it; that computation has no effect on
 * hardware or state and is left out.
 *
 * Section 1.
 */
CEDAR_RAM_ALWAYS
void cedar_tx_pwctrl_background(struct cedar_phy *phy, int apply, int print)
{
    uint32_t key = cedar_hal_enter_critical();

    if (phy->tracking_disabled == 0 && phy->skip_power_detect_once == 0) {
        if (sample_ready(phy)) {
            measure_and_correct(phy, (apply & 0xff) != 0,
                                (print & 0xff) != 0);
            if (phy->track_passes < PASS_COUNTER_MAX)
                phy->track_passes++;
        } else {
            phy->track_meas_power = 0;
        }
    }

    if (phy->pwdet_armed == 1) {
        if (cedar_reg_get_field(CEDAR_REG_PWDET_STATUS,
                                CEDAR_PWDET_PENDING) == 0)
            phy->pwdet_armed = 0;
    } else {
        if (cedar_reg_get_field(CEDAR_REG_PWDET_STATUS,
                                CEDAR_PWDET_CONTINUOUS) == 0)
            cedar_pwdet_arm(phy);
    }

    if (phy->skip_power_detect_once != 0)
        phy->skip_power_detect_once = 0;

    cedar_synth_cap_track(phy);

    cedar_hal_exit_critical(key);
}
