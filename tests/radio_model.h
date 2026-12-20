/*
 * A model of the radio for the calibration tests: what the power
 * detector, the DC comparators and the supply measurement answer,
 * given what the code under test has set up.  It is installed as the
 * read and write hooks of the host HAL.
 *
 *  - Power detector.  Eight samples per conversion: two unused, two
 *    of the signal, two of a reference, two of the baseline.  The
 *    signal follows the test tone: its attenuation, the baseband
 *    gain forced, a compression knee, and the three TX capacitor codes, each step away from the
 *    best code costing half a dB.  "flat" makes signal equal
 *    reference, so that a power reading is exactly the detector
 *    offset in use.
 *  - I/Q test signals (tone bits 19 and 21 with [27:24]): the pair
 *    "in phase / one arm inverted" differs with the distance of the
 *    phase correction from its best value, the pair "one arm / other
 *    arm" with that of the gain correction and carries half the
 *    power.  The best values depend a little on the path (Bluetooth,
 *    loopback), so that results can be told apart.
 *  - DC comparators.  Each answers "lower" while the word last forced
 *    on its bus is above a hidden value, which depends on the bus,
 *    the word and the baseband gain forced.
 *  - Supply: when set, every sample of a conversion made with the
 *    supply path selected reads it.
 *  - "busy": the detector state, and the comparator's "done" bit,
 *    read as still converting that many times after a start.
 *  - Parallel bus read-back: the read-back registers return the words
 *    last forced.
 *  - Baseband estimator.  The mean of each arm is linear in the two
 *    DC correction words of that arm: the RF-stage word counts once
 *    per unit, doubled for every baseband stage switched on, the
 *    baseband-stage word half a unit, more from two stages up.  The
 *    hidden RF value moves a little with the RF gain bits and the
 *    Bluetooth bit, so that results can be told apart.  The power
 *    sum is the means plus a noise floor; "rx_burst" makes that many
 *    estimates read as if a frame were on the air.  With the tone on
 *    through the loopback path the power is the tone's: it follows
 *    the PA code, the tone attenuation and the stage count.
 *  - I/Q correlation words: gain and phase mismatch are the distance
 *    of the RX correction fields from hidden best values, which
 *    depend on the stage count.
 */
#ifndef RADIO_MODEL_H
#define RADIO_MODEL_H

#include <stdint.h>
#include <string.h>
#include "fake_hal.h"

#define RM_REG_TONE1   0x3ff460b8u
#define RM_REG_IQC     0x3ff450dcu
#define RM_REG_PD      0x3ff4e050u
#define RM_REG_PD2     0x3ff4e05cu
#define RM_REG_DCC     0x3ff4e04cu
#define RM_REG_SD0     0x3ff4e080u
#define RM_REG_PF      0x3ff46094u
#define RM_REG_RDBACK  0x3ff460a8u     /* four registers */
#define RM_REG_EST     0x3ff4607cu
#define RM_REG_ESTI    0x3ff460dcu
#define RM_REG_ESTQ    0x3ff460e0u
#define RM_REG_ESTP    0x3ff460e4u
#define RM_REG_IQA     0x3ff46080u     /* A, B, X, D */

#define RM_BASELINE    100
#define RM_REF_SAMPLE  1000     /* above the baseline */

static struct {
    int flat;                   /* signal equals reference */
    int top16;                  /* power at attenuation 0, 1/16 dBm */
    int knee16;                 /* above this, 1 dB in gives 0.25 dB */
    int opt[3];                 /* best capacitor codes */
    int offset;                 /* the detector offset the code uses */
    int supply;                 /* when not 0: every sample reads this */
    unsigned busy;              /* detector reads "converting" */
    unsigned dc_busy;           /* comparator reads "not done" */
    int dc_hidden[2][2];        /* flip point per bus (2, 3) and word */
    int dc_stuck;               /* 1: always "lower"; 2: always "raise" */
    int iq_gain, iq_phase;      /* best corrections on the Wi-Fi path */
    /* followed from the writes */
    uint16_t pbus[16][4];
    uint8_t last_word[16];
    int bb_forced;              /* a baseband gain word has been forced */
    /* receiver */
    int rx_rf_hidden[2];        /* RF-stage word that nulls each arm */
    int rx_bb_hidden[2];        /* the same for the baseband stage */
    int rx_noise;               /* power without the means */
    unsigned rx_burst;          /* estimates that read a strong signal */
    unsigned est_busy;          /* estimator reads "not done" */
    int lb_power;               /* looped-back tone power at PA code
                                   0x0d, no attenuation, no stage */
    int rxiq_gain, rxiq_phase;  /* best RX corrections with no stage */
    unsigned est_runs;          /* estimates read so far */
    int flat_rx;                /* hidden values do not move with the
                                   gain or the path */
} det;

/* 2^(f/48) in 16.16 fixed point. */
static inline uint32_t rm_pow2_48(unsigned f)
{
    uint64_t m = 65536;

    for (unsigned i = 0; i < f; i++)
        m = m * 66489 / 65536;
    return (uint32_t)m;
}

/* Baseband gain of a gain code in dB: 1 per unit of bits [13:6], 6
 * for each of the six low bits. */
static inline int rm_gain_db(unsigned code)
{
    int w = (int)((code >> 6) & 0xffu);

    for (unsigned bit = 0; bit < 6; bit++)
        w += (code >> bit) & 1u ? 6 : 0;
    return w;
}

/* Power of the tone as the model has it, 1/16 dBm.  top16 is for the
 * baseband gain 0x120 (10 dB); a forced gain word moves it. */
static inline int radio_power16(void)
{
    uint32_t tone = fake_reg(RM_REG_TONE1);
    int att = (uint8_t)(0u - ((tone >> 10) & 0xffu));
    int p = det.top16 - 4 * att;
    int cap[3];

    if (det.bb_forced)
        p += 16 * (rm_gain_db(det.pbus[1][2]) - 10);
    /* through the loopback path the detector sees 10 dB less */
    if (fake_i2c(0x67, 0) & 0x40)
        p -= 160;

    if (p > det.knee16)
        p = det.knee16 + (p - det.knee16) / 4;
    cap[0] = fake_i2c(0x6b, 1) & 15;
    cap[1] = fake_i2c(0x6b, 2) & 15;
    cap[2] = (fake_i2c(0x6b, 2) >> 4) & 7;
    for (int i = 0; i < 3; i++)
        p -= 8 * (cap[i] > det.opt[i] ? cap[i] - det.opt[i]
                                      : det.opt[i] - cap[i]);
    return p;
}

/* The best corrections on the path set up now. */
static inline int radio_iq_gain_now(void)
{
    return det.iq_gain + ((det.pbus[1][1] & 2) ? 3 : 0);
}

static inline int radio_iq_phase_now(void)
{
    return det.iq_phase - ((fake_i2c(0x67, 0) & 0x40) ? 4 : 0)
           + (det.pbus[1][2] == 0x30 ? 2 : 0);
}

static inline int rm_sext(uint32_t v, unsigned bits)
{
    uint32_t sign = 1u << (bits - 1);

    v &= (sign << 1) - 1u;
    return (int)(v ^ sign) - (int)sign;
}

static inline uint32_t rm_signal_sample(void)
{
    uint32_t tone = fake_reg(RM_REG_TONE1);
    int q, e;
    uint64_t sum;

    if (det.flat)
        return RM_BASELINE + RM_REF_SAMPLE;
    if (!(tone & (1u << 18)))
        return RM_BASELINE;
    q = radio_power16() - det.offset;
    e = q >= 0 ? q / 48 : -((-q + 47) / 48);
    sum = (uint64_t)(2 * RM_REF_SAMPLE) * rm_pow2_48((unsigned)(q - 48 * e));
    sum = e >= 0 ? sum << e : sum >> -e;
    sum >>= 16;
    if ((tone & 0x00280000u) == 0x00280000u) {
        uint32_t iqc = fake_reg(RM_REG_IQC);
        int dg = rm_sext(iqc, 5) - radio_iq_gain_now();
        int dp = rm_sext(iqc >> 5, 6) - radio_iq_phase_now();

        switch ((tone >> 24) & 15u) {
        case 0: sum = sum * (uint64_t)(128 + dp) / 128; break;
        case 1: sum = sum * (uint64_t)(128 - dp) / 128; break;
        case 4: sum = sum / 2; break;
        case 8: sum = sum * (uint64_t)(64 + dg) / 128; break;
        default: break;
        }
    }
    if (sum > 2 * 3900)
        sum = 2 * 3900;
    return RM_BASELINE + (uint32_t)(sum / 2);
}

/* Flip point of the comparator of a bus (2 or 3) for a word (1 or 2)
 * at the baseband gain forced now. */
static inline int radio_dc_hidden(unsigned bus, unsigned word)
{
    return det.dc_hidden[bus - 2][word - 1] + ((det.pbus[1][2] >> 5) & 15);
}

static inline uint32_t rm_comparators(uint32_t value)
{
    value &= 0x3effffffu;
    if (det.dc_busy && (value & 3u) == 3u)
        det.dc_busy--;
    else
        value |= 1u << 24;
    for (unsigned bus = 2; bus <= 3; bus++) {
        unsigned word = det.last_word[bus];
        int lower = word >= 1 && word <= 2
                    && det.pbus[bus][word] > radio_dc_hidden(bus, word);

        if (det.dc_stuck)
            lower = det.dc_stuck == 1;
        if (lower)
            value |= bus == 2 ? 1u << 31 : 1u << 30;
    }
    return value;
}

static inline int rm_popcount(unsigned v)
{
    int n = 0;

    for (; v; v >>= 1)
        n += (int)(v & 1u);
    return n;
}

/* Baseband stages switched on, from the gain word on the bus. */
static inline int radio_rx_stages(void)
{
    return rm_popcount(det.pbus[1][2] & 0x3fu);
}

/* The RF-stage word that nulls an arm (0: bus 2, 1: bus 3) at the RF
 * gain forced now. */
static inline int radio_rx_rf_hidden(int arm)
{
    int rfg = (det.pbus[0][1] >> 3) & 15;
    int bt = (det.pbus[1][1] & 2u) ? 3 : 0;

    if (det.flat_rx)
        return det.rx_rf_hidden[arm];
    return det.rx_rf_hidden[arm] + (arm ? -rfg : rfg) + bt;
}

/* Mean of an arm in quarter units. */
static inline int rm_est_mean4(int arm)
{
    static const int bb4[4] = { 2, 2, 3, 5 };
    int nb = radio_rx_stages();
    int rf = (int)det.pbus[2 + arm][1] - radio_rx_rf_hidden(arm);
    int bb = (int)det.pbus[2 + arm][2] - det.rx_bb_hidden[arm];
    int m4 = 4 * rf * (1 << (nb > 6 ? 6 : nb)) + bb4[nb > 3 ? 3 : nb] * bb;

    return m4 > 2000 ? 2000 : m4 < -2000 ? -2000 : m4;
}

static inline int rm_tone_looped(void)
{
    return (fake_reg(RM_REG_TONE1) & (1u << 18))
           && (fake_i2c(0x67, 0) & 0x40);
}

/* Power of the looped-back tone at the estimator. */
static inline int64_t radio_loopback_power(void)
{
    uint32_t tone = fake_reg(RM_REG_TONE1);
    int att = (uint8_t)(0u - ((tone >> 10) & 0xffu));
    unsigned pa = det.pbus[5][1];
    int weaker = pa == 0x0c ? 2 : pa == 0x04 ? 4 : pa == 0x00 ? 6 : 0;
    int64_t p = (int64_t)det.lb_power << (2 * radio_rx_stages());

    p >>= weaker + att / 12;
    return p > (1 << 20) ? (1 << 20) : p;
}

static inline uint32_t rm_estimator(uint32_t addr)
{
    int d = (int)((fake_reg(RM_REG_EST) >> 2) & 0x7fffu) + 1;
    int i = rm_est_mean4(0) * d / 4;
    int q = rm_est_mean4(1) * d / 4;
    int64_t mi = i / d, mq = q / d, p;

    if (addr == RM_REG_ESTI)
        return (uint32_t)i << 6;
    if (addr == RM_REG_ESTQ)
        return (uint32_t)q << 6;
    det.est_runs++;
    if (rm_tone_looped()) {
        p = radio_loopback_power();
    } else {
        p = mi * mi + mq * mq + det.rx_noise;
        if (det.rx_burst) {
            det.rx_burst--;
            p += 1 << 16;
        }
    }
    p = (p + 7) / 8 * d;
    return (uint32_t)(p > 0x7fffffff ? 0x7fffffff : p);
}

/* The best RX I/Q corrections at the stage count forced now. */
static inline int radio_rxiq_gain_now(void)
{
    if (det.flat_rx)
        return det.rxiq_gain;
    return det.rxiq_gain + radio_rx_stages();
}

static inline int radio_rxiq_phase_now(void)
{
    if (det.flat_rx)
        return det.rxiq_phase;
    return det.rxiq_phase - radio_rx_stages();
}

static inline uint32_t rm_correlation(uint32_t addr)
{
    uint32_t iqc = fake_reg(RM_REG_IQC);
    int on = (iqc >> 27 & 1u) && !(iqc >> 28 & 1u);
    int g = on ? rm_sext(iqc >> 16, 5) : 0;
    int p = on ? rm_sext(iqc >> 21, 6) : 0;
    int mg = radio_rxiq_gain_now() - g - ((p * p + 128) >> 8);
    int mp = p - radio_rxiq_phase_now();

    switch ((addr - RM_REG_IQA) / 4) {
    case 0: return (uint32_t)((1 << 25) + (1 << 17) * mg);
    case 3: return (uint32_t)((1 << 25) - (1 << 17) * mg);
    default: return (uint32_t)((1 << 17) * mp);
    }
}

static inline uint32_t rm_readback(uint32_t addr)
{
    switch ((addr - RM_REG_RDBACK) / 4) {
    case 0:
        return det.pbus[1][1] | (uint32_t)det.pbus[0][1] << 9;
    case 1:
        return det.pbus[2][2] | (uint32_t)det.pbus[2][1] << 9
               | (uint32_t)det.pbus[1][2] << 18;
    case 2:
        return det.pbus[4][1] | (uint32_t)det.pbus[3][2] << 9
               | (uint32_t)det.pbus[3][1] << 18;
    default:
        return det.pbus[5][1];
    }
}

static inline uint32_t radio_model_read(uint32_t addr, uint32_t value)
{
    unsigned i;
    uint32_t sample;

    if (addr >= RM_REG_RDBACK && addr <= RM_REG_RDBACK + 12)
        return rm_readback(addr);
    if (addr == RM_REG_EST) {
        if (!(value & 2u))
            return value;
        if (det.est_busy) {
            det.est_busy--;
            return value;
        }
        return value | 1u << 31;
    }
    if (addr == RM_REG_ESTI || addr == RM_REG_ESTQ || addr == RM_REG_ESTP)
        return rm_estimator(addr);
    if (addr >= RM_REG_IQA && addr <= RM_REG_IQA + 12)
        return rm_correlation(addr);

    /* busy only once a conversion has been started */
    if (addr == RM_REG_PD && det.busy && (value & 2u)) {
        det.busy--;
        return value | 1u << 25;
    }
    if (addr == RM_REG_DCC)
        return rm_comparators(value);
    if (addr < RM_REG_SD0 || addr > RM_REG_SD0 + 28)
        return value;
    i = (addr - RM_REG_SD0) / 4;
    if (det.supply && (fake_reg(RM_REG_PD2) & (1u << 23)))
        sample = (uint32_t)det.supply;
    else if (i >= 6)
        sample = RM_BASELINE;
    else if (i >= 4)
        sample = RM_BASELINE + RM_REF_SAMPLE;
    else if (i >= 2)
        sample = rm_signal_sample();
    else
        sample = 0x123;
    /* the results are stored inverted */
    return ~sample & 0xfffu;
}

/* Follow the words forced on the parallel bus: a write of the force
 * register with the strobe set carries bus, word and value. */
static inline void radio_model_write(uint32_t addr, uint32_t value)
{
    if (addr == RM_REG_PF && (value & 2u)) {
        unsigned bus = (value >> 2) & 15u, word = (value >> 15) & 3u;

        det.pbus[bus][word] = (uint16_t)((value >> 6) & 0x1ffu);
        if (bus == 1 && word == 2)
            det.bb_forced = 1;
        det.last_word[bus] = (uint8_t)word;
    }
}

/* After fake_reset(): a model with nothing set. */
static inline void radio_model_install(void)
{
    memset(&det, 0, sizeof(det));
    fake_set_read_hook(radio_model_read);
    fake_set_write_hook(radio_model_write);
}

/* The same model again after a fake_reset() that is to keep it. */
static inline void radio_model_reinstall(void)
{
    memset(det.pbus, 0, sizeof(det.pbus));
    memset(det.last_word, 0, sizeof(det.last_word));
    det.bb_forced = 0;
    fake_set_read_hook(radio_model_read);
    fake_set_write_hook(radio_model_write);
}

/* A plausible radio: 21 dBm at tone attenuation 43, linear up to
 * knee16, detector offset 288, best capacitor codes 9, 5, 2, DC flip
 * points near the middle, a few units of I/Q error, a supply a
 * little under nominal; a receiver with DC offsets of some tens of
 * DAC steps, a quiet antenna, a loopback level inside the probe's
 * window and a few units of RX I/Q error. */
static inline void radio_model_typical(int knee16)
{
    det.top16 = 16 * 21 + 4 * 43;
    det.knee16 = knee16;
    det.opt[0] = 9;
    det.opt[1] = 5;
    det.opt[2] = 2;
    det.offset = 288;
    det.dc_hidden[0][0] = 0x0f3;
    det.dc_hidden[0][1] = 0x108;
    det.dc_hidden[1][0] = 0x11c;
    det.dc_hidden[1][1] = 0x0fa;
    det.iq_gain = -4;
    det.iq_phase = 6;
    det.supply = 3300;
    det.rx_rf_hidden[0] = 0x0f0;
    det.rx_rf_hidden[1] = 0x10c;
    det.rx_bb_hidden[0] = 0x104;
    det.rx_bb_hidden[1] = 0x0f9;
    det.rx_noise = 16;
    det.lb_power = 20000;
    det.rxiq_gain = 5;
    det.rxiq_phase = -7;
}

#endif /* RADIO_MODEL_H */
