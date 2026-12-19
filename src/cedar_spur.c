/*
 * Spur filter configuration: spec/spur.md (ROM-table entry 25).
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define SPUR_ENABLED_BIT 14

/* spec/spur.md "Harmonic offset".  num and den must be non-zero. */
int cedar_spur_harmonic_offset(uint16_t freq_mhz, int half_bw_mhz,
                               uint16_t num, uint8_t den)
{
    /* Deliberate, "reproduce as observed": the product is taken in 16
     * bits and overflows for den * f > 65535.
     * SPEC-GAP: spec/spur.md "Harmonic offset" step 1 says "mod 65536"
     * and also that all divisions are signed; whether a 16-bit product
     * of 32768 or more is then read as negative is not stated.  It is
     * kept non-negative here (the literal reading of "mod 65536"). */
    uint16_t p = (uint16_t)((uint32_t)den * freq_mhz);
    int32_t f10 = 10 * (int32_t)freq_mhz;
    int32_t lo = ((int32_t)p / num) * num;
    int32_t below = f10 - (10 * lo) / den;
    int32_t above;

    if (below < 10 * half_bw_mhz)
        return (int)-below;
    above = (10 * (lo + num)) / den - f10;
    if (above < 10 * half_bw_mhz)
        return (int)above;
    return 0;
}

/* Procedure step 5: notch k (1..3) off. */
static void notch_off(unsigned k)
{
    cedar_reg_set_field(CEDAR_REG_SPUR1 + 4u * (k - 1u), 13, 13, 0);
}

/* True when the descriptor allows a notch on this channel. */
static bool notch_allowed(const struct cedar_spur_source *src, int channel)
{
    if (!(src->en & (1u << SPUR_ENABLED_BIT)))
        return false;
    /* SPEC-GAP: spec/spur.md step 4.4 tests bit (channel-1); for a
     * channel outside 1..16 that bit does not exist in a 16-bit mask.
     * Treated as "not allowed". */
    if (channel < 1 || channel > 16)
        return false;
    return (src->en & (1u << (channel - 1))) != 0;
}

/* Procedure step 4 for one source. */
static void configure_notch(const struct cedar_spur_source *src, unsigned k,
                            int channel, uint16_t freq_mhz, int half_bw)
{
    int d, coef;

    if (src->num == 0 || src->den == 0 || src->en == 0) {
        notch_off(k);
        return;
    }
    d = cedar_spur_harmonic_offset(freq_mhz, half_bw, src->num, src->den);
    coef = (d * 1024) / 100;
    if (notch_allowed(src, channel) && d != 0 && coef != 0)
        cedar_hal_rom24_spur_write_one_tone((uint8_t)k, coef);
    else
        notch_off(k);
}

/* Procedure step 6: frequency-dependent scale. */
static void write_scale(uint16_t freq_mhz)
{
    uint32_t s = cedar_reg_get_field(CEDAR_REG_SPUR_SCALE, 28, 24);
    int32_t numerator = (int32_t)(80u << s);

    /* SPEC-GAP: spec/spur.md step 6 divides by f; f == 0 is not
     * specified (it cannot come from the retune).  The update is
     * skipped rather than dividing by zero. */
    if (freq_mhz == 0)
        return;
    cedar_reg_set_field(CEDAR_REG_SPUR_SCALE, 23, 0,
                        (uint32_t)(numerator / (int32_t)freq_mhz));
}

/* ROM-table entry 25, int (int8_t, uint16_t, int8_t), plus the state. */
int cedar_rom25_spur_coef_cfg(struct cedar_phy *phy, int8_t channel,
                              uint16_t freq_mhz, int8_t bw_cfg)
{
    int half_bw = bw_cfg < 2 ? 10 : 20;

    if (phy->board.xtal_sel == 3)
        (void)cedar_hal_rtc_get_xtal();   /* result unused, per spec */

    cedar_reg_set_field(CEDAR_REG_SPUR0, 13, 13, 0);
    for (unsigned k = 1; k <= 3; k++)
        configure_notch(&phy->board.spur[k - 1], k, channel, freq_mhz,
                        half_bw);
    write_scale(freq_mhz);
    return 0;   /* the return value is not meaningful */
}
