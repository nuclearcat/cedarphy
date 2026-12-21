/*
 * Spur notches: keeping a board clock's harmonics out of the receiver.
 *
 * Harmonics of an on-board clock (typically the crystal and clocks
 * derived from it) can fall inside the channel: a 40 MHz crystal has
 * harmonics at 2400, 2440 and 2480 MHz, and 2440 MHz lies inside
 * channels 5 to 9.  A narrow tone a few dB above the noise on one OFDM
 * subcarrier costs sensitivity at the high rates.  The baseband has
 * notch filters that remove such a tone before the FFT.
 *
 * The board's init data may describe up to three interfering sources,
 * each as a fundamental of num/den MHz plus a mask of the channels on
 * which a notch is wanted.  A harmonic lands at a different offset
 * from the carrier on every channel, so on each channel change the
 * notches are aimed again or switched off.  The default init data
 * describes no sources, so normally all notches end up off.
 *
 * The same hook also gives the OFDM receiver the ratio of its sample
 * clock to the new carrier frequency.  That has nothing to do with
 * spurs; it appears to sit here because this is the one per-channel
 * routine that is handed the frequency.
 *
 * Programming a notch (its coefficient registers and the index of the
 * damaged subcarrier) is left to a ROM routine, table entry 24.
 *
 * spec/spur.md.  ROM-table entry 25 (rom_spur_coef_cfg).
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Enable mask of a source descriptor: bits 0..13 allow a notch on
 * channels 1..14, bit 14 is the master switch. */
#define SPUR_MASTER_ENABLE_BIT  14

#define NUM_SPUR_SOURCES        3

/* A harmonic matters when it falls within half the occupied bandwidth
 * of the carrier. */
#define HALF_BW_20MHZ           10   /* MHz */
#define HALF_BW_40MHZ           20   /* MHz */

/* Offsets are computed in tenths of a MHz, so a notch is placed with
 * 100 kHz resolution, about a third of a subcarrier. */
#define TENTHS_PER_MHZ          10

/* The notch frequency is programmed as a signed fraction of the 40 MHz
 * sample rate scaled by 4096: coef = offset_MHz * 4096 / 40, which for
 * an offset d in 0.1 MHz is d * 1024 / 100.  32 units are one OFDM
 * subcarrier spacing (312.5 kHz). */
#define COEF_NUMERATOR          1024
#define COEF_DENOMINATOR        100

/* The baseband master sample clock, in MHz; see write_clock_ratio(). */
#define SAMPLE_CLOCK_MHZ        80u

/*
 * Where is the nearest harmonic of a num/den MHz source relative to
 * the carrier?
 *
 * freq_mhz: carrier in MHz; half_bw_mhz: search window either side.
 * Returns the offset in 0.1 MHz, negative below the carrier, or 0 for
 * "nothing in band".  num and den must be non-zero.
 *
 * Everything is done in units of den * MHz to stay in integers:
 * p / num is the number of the harmonic just below the carrier, lo/den
 * its frequency and (lo + num)/den the next one up.  The harmonic
 * below is tried first, so if both were in band it would win; with
 * fundamentals of tens of MHz there is never more than one in a 20 MHz
 * channel.  A harmonic exactly on the carrier gives 0, which is right:
 * the centre subcarrier carries no data in OFDM.
 *
 * Example: 40 MHz source, channel 6 (2437 MHz), 20 MHz channel:
 * lo = 2400, below = 370 (out of band), above = 30, so +3.0 MHz.
 *
 * spec/spur.md "Harmonic offset".
 */
int cedar_spur_harmonic_offset(uint16_t freq_mhz, int half_bw_mhz,
                               uint16_t num, uint8_t den)
{
    int32_t p = (int32_t)den * (int32_t)freq_mhz;
    int32_t f10 = TENTHS_PER_MHZ * (int32_t)freq_mhz;
    int32_t lo = (p / num) * num;
    int32_t below = f10 - (TENTHS_PER_MHZ * lo) / den;
    int32_t above;

    if (below < TENTHS_PER_MHZ * half_bw_mhz)
        return (int)-below;
    above = (TENTHS_PER_MHZ * (lo + num)) / den - f10;
    if (above < TENTHS_PER_MHZ * half_bw_mhz)
        return (int)above;
    return 0;
}

/* Switch notch k (1..3) off. */
CEDAR_RAM_WAKE
static void notch_off(unsigned k)
{
    cedar_reg_set_field(CEDAR_REG_NOTCH(k), CEDAR_NOTCH_ENABLE, 0);
}

/* Does the board want a notch from this source on this channel?  The
 * designer lists the channels where the spur was seen to hurt, so that
 * a subcarrier is not sacrificed where it is harmless. */
CEDAR_RAM_WAKE
static bool notch_allowed(const struct cedar_spur_source *src, int channel)
{
    if (!(src->en & (1u << SPUR_MASTER_ENABLE_BIT)))
        return false;
    /* Channels outside 1..14 are outside spec/state.md "Value
     * ranges"; this only keeps the shift defined. */
    if (channel < 1 || channel > 16)
        return false;
    return (src->en & (1u << (channel - 1))) != 0;
}

/* Aim notch k (1..3) at the source's in-band harmonic, or switch it
 * off when there is none or the board does not want one here. */
CEDAR_RAM_WAKE
static void configure_notch(const struct cedar_spur_source *src, unsigned k,
                            int channel, uint16_t freq_mhz, int half_bw)
{
    int d, coef;

    /* An unused descriptor is all zero. */
    if (src->num == 0 || src->den == 0 || src->en == 0) {
        notch_off(k);
        return;
    }
    d = cedar_spur_harmonic_offset(freq_mhz, half_bw, src->num, src->den);
    coef = (d * COEF_NUMERATOR) / COEF_DENOMINATOR;
    if (notch_allowed(src, channel) && d != 0 && coef != 0)
        cedar_hal_rom24_spur_write_one_tone((uint8_t)k, coef);
    else
        notch_off(k);
}

/*
 * Tell the OFDM receiver the ratio of the sample clock to the carrier:
 * 80 MHz / f as a fixed-point number, with the number of fraction bits
 * read back from the hardware.  Carrier and sample clock come from the
 * same crystal, so a carrier error of x Hz implies a sample clock
 * error of x * 80 / f; the receiver most likely uses the ratio to
 * correct sample timing from its carrier offset estimate.
 */
CEDAR_RAM_WAKE
static void write_clock_ratio(uint16_t freq_mhz)
{
    uint32_t frac_bits = cedar_reg_get_field(CEDAR_REG_NRX_CLOCK_RATIO,
                                         CEDAR_NRX_CLOCK_RATIO_FRAC_BITS);
    int32_t numerator = (int32_t)(SAMPLE_CLOCK_MHZ << frac_bits);

    /* SPEC-GAP: spec/spur.md step 6 divides by f; f == 0 is not
     * specified (it cannot come from the retune).  The update is
     * skipped rather than dividing by zero. */
    if (freq_mhz == 0)
        return;
    cedar_reg_set_field(CEDAR_REG_NRX_CLOCK_RATIO,
                        CEDAR_NRX_CLOCK_RATIO_VALUE,
                        (uint32_t)(numerator / (int32_t)freq_mhz));
}

/*
 * Per-channel spur configuration.
 *
 * channel: 1..14; freq_mhz: carrier frequency; bw_cfg: the bandwidth
 * configuration exactly as the caller of the channel set passed it.
 * The return value means nothing (callers ignore it).
 *
 * The window is 10 MHz for configurations 0 and 1, where the signal is
 * 20 MHz wide, and 20 MHz otherwise.  "Otherwise" includes the
 * channel set's "keep the bandwidth" values (4 and up), so a keep on a
 * 20 MHz channel searches the 40 MHz window.  That is the reference's
 * behaviour and is reproduced; it looks like an oversight.
 *
 * ROM-table entry 25, int (int8_t, uint16_t, int8_t), plus the state.
 */
CEDAR_RAM_WAKE
int cedar_rom25_spur_coef_cfg(struct cedar_phy *phy, int8_t channel,
                              uint16_t freq_mhz, int8_t bw_cfg)
{
    int half_bw = bw_cfg < 2 ? HALF_BW_20MHZ : HALF_BW_40MHZ;

    /* Dead in practice: the stored crystal select is already resolved
     * to 0..2, so the "detect" value 3 never appears here.  Kept
     * because the reference has it; probably a remnant of a version
     * that needed the crystal frequency. */
    if (phy->board.xtal_sel == 3)
        (void)cedar_hal_rtc_get_xtal();   /* result unused */

    /* Slot 0 has the layout of a notch but no descriptor; it is just
     * switched off. */
    cedar_reg_set_field(CEDAR_REG_NOTCH(0), CEDAR_NOTCH_ENABLE, 0);
    for (unsigned k = 1; k <= NUM_SPUR_SOURCES; k++)
        configure_notch(&phy->board.spur[k - 1], k, channel, freq_mhz,
                        half_bw);
    write_clock_ratio(freq_mhz);
    return 0;   /* the return value is not meaningful */
}
