/*
 * Transmit power: from the board's targets to gain registers.
 *
 * Units.  Powers are in 0.25 dBm and gains in 0.25 dB throughout.
 *
 * Levels.  There are six power levels, 0 (highest) to 5 (lowest).  The
 * default targets are 78, 72, 66, 60, 56, 52, that is 19.5, 18, 16.5,
 * 15, 14 and 13 dBm.  Faster modulations use a lower level because
 * they need a more linear PA.  Note that a larger level number means
 * less power, so "at most level n" reads as max().
 *
 * Rate classes.  Seventeen classes of TX rates each take one level.
 * As best understood (the mapping is inferred, not confirmed by
 * measurement): class i in 0..7 is HT MCS i on a 20 MHz channel
 * together with the 802.11g rate of the same modulation; class 8 + i
 * is MCS i on a 40 MHz channel; class 16 is all 802.11b rates.
 *
 * Gain slots.  The hardware has eight digital gain values, "slots",
 * and a table that tells it which slot each rate uses.  Slots 0..5
 * carry the six levels.  Slot 6 is a second copy of level 5 for the
 * 40 MHz classes, so that a regulatory limit can lower those without
 * lowering 20 MHz frames.  Slot 7 is for 802.11b, which gets 1.5 dB
 * more digital gain than the OFDM level it shares.
 *
 * Gain split.  Total TX gain is an analogue part (PA code and baseband
 * amplifier gain: coarse steps, common to all rates) plus a digital
 * part per slot.  The analogue part is chosen once, for the lowest
 * level, and each slot's digital gain makes up the difference.
 *
 * What init calibration provides: for four anchor channels (1, 6, 11,
 * 14) the digital attenuation that makes each level hit its target,
 * plus a per-channel backoff.  A channel change interpolates these to
 * the new channel, applies ceilings and regulatory limits, and writes
 * the slot table and the gains.  The background power tracking loop,
 * which nudges the gains from the power detector, is not part of this
 * file; only its accumulated corrections are consumed here.
 *
 * spec/tx_power.md.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* ------------------------------------------------------------------ */
/* Levels, classes, slots                                              */
/* ------------------------------------------------------------------ */

#define LOWEST_LEVEL        (CEDAR_NUM_LEVELS - 1)   /* level 5 */
#define NUM_ANCHORS         4    /* calibration channels 1, 6, 11, 14 */

#define NUM_OFDM_CLASSES    16   /* classes 0..15 */
#define FIRST_HT40_CLASS    8    /* classes 8..15: 40 MHz */
#define CLASS_11B           16   /* all 802.11b (DSSS/CCK) rates */

#define SLOT_HT40_LOW       6    /* second copy of level 5, for 40 MHz */
#define SLOT_11B            7

/* 802.11b gets 1.5 dB more digital gain than the OFDM level it shares.
 * The reason is not established; our best guess is that the DSSS/CCK
 * modulator's samples have a lower RMS level for the same scale. */
#define DSSS_EXTRA_GAIN     6u

/* ------------------------------------------------------------------ */
/* Regulatory limits                                                   */
/* ------------------------------------------------------------------ */

/* Format of the board's limit tables (init data byte 61). */
#define LIMIT_MODE_NIBBLES  2    /* two 4-bit limits per byte */
#define LIMIT_MODE_BYTES    3    /* one limit per byte */

/* A limit is a level number: 0..5 mean "no more power than that
 * level"; from 6 up it means level 5 lowered by (n - 5) whole dB. */
#define FIRST_DB_LIMIT      6
#define QDB_PER_DB          4u
/* Byte-format limits are capped at 25: at most 20 dB below level 5. */
#define LIMIT_CAP           25

/* 40 MHz limits exist for centre channels 3..11 (primary 1 with the
 * secondary above, up to primary 13 with the secondary below). */
#define FIRST_HT40_CENTRE   3
#define LAST_HT40_CENTRE    11

/* The three limits that apply on a channel. */
struct limits {
    uint8_t l0;   /* OFDM in 20 MHz: classes 0..7 */
    uint8_t l1;   /* 802.11b: class 16 */
    uint8_t l2;   /* OFDM in 40 MHz: classes 8..15 */
};

/* ------------------------------------------------------------------ */
/* Gain table constants                                                */
/* ------------------------------------------------------------------ */

/* The analogue gain is chosen for the lowest level with this much
 * margin, 5 dB.  The effect is that the lowest level always keeps at
 * least 5 dB of digital attenuation and the highest ends up a few dB
 * above full scale, i.e. all levels stay where the DAC is neither
 * clipping nor wasting resolution. */
#define ANALOG_GAIN_MARGIN  20
/* Range of a digital gain: -31.75 .. +7.5 dB. */
#define DGAIN_MIN           (-127)
#define DGAIN_MAX           30

/* TX/RX force-off sequence values.  The field appears to hold two
 * force pairs: 8 then 0xa parks first one, then both; 2 then 0
 * releases them in the same order.  Which bit is the transmitter and
 * which the receiver is unverified. */
#define FORCE_PARK_FIRST    0x8u
#define FORCE_PARK_BOTH     0xau
#define FORCE_RELEASE_FIRST 0x2u
#define FORCE_RELEASE_BOTH  0x0u
#define FORCE_STEP_US       1    /* for the analogue side to follow */

/* The baseband amplifier gain Wi-Fi always ends up with. */
#define WIFI_BB_GAIN        0x120

/* PA code: the high nibble appears to select the driver stage gain
 * and the low nibble to switch output-stage segments (it is not
 * monotonic as a number, so it is a set of enables, not a value). */
#define PA_DRIVER_MASK      0xf0u
#define PA_FULL_OUTPUT      0x0fu

/* Target power of a level.  Levels above 5 are outside spec/state.md
 * "Value ranges"; reading level 5 for them is only for memory
 * safety. */
CEDAR_RAM_ALWAYS
static uint8_t level_power(const uint8_t t[CEDAR_NUM_LEVELS], unsigned level)
{
    return t[level > LOWEST_LEVEL ? LOWEST_LEVEL : level];
}

/* ------------------------------------------------------------------ */
/* Section 1: target power per level                                   */
/* ------------------------------------------------------------------ */

/*
 * The six target powers in force on the current channel, in 0.25 dBm.
 *
 * Start from the targets calibration was made for, take off the
 * per-channel backoff (interpolated between the anchor channels; the
 * ROM routine caps it at 6 dB), then shift all levels together by the
 * supply-voltage offset (most likely zero or negative: the PA cannot
 * deliver full power from a low rail) and the user's backoff.  The arithmetic is
 * 8-bit and wraps, as in the reference; a wrap would take a user
 * backoff larger than the lowest target.
 */
CEDAR_RAM_ALWAYS
static void target_per_level(struct cedar_phy *phy,
                             uint8_t t[CEDAR_NUM_LEVELS])
{
    int8_t anchors[NUM_ANCHORS];
    int8_t backoff;

    /* The anchors are stored as 16-bit values; only the low byte is
     * used. */
    for (unsigned j = 0; j < NUM_ANCHORS; j++)
        anchors[j] = (int8_t)(phy->cal.backoff_anchor[j] & 0xff);
    backoff = cedar_rom90_chan_interp(anchors, (uint8_t)phy->cal.channel);

    cedar_hal_rom99_target_power_add_backoff(t, phy->cal.level_target,
                                             backoff);
    /* Only the low byte of the user backoff is used. */
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
        t[k] = (uint8_t)(t[k] + (unsigned)phy->vdd_offset
                         - ((unsigned)phy->user_backoff & 0xffu));
}

/* ------------------------------------------------------------------ */
/* Section 2: level per rate class                                     */
/* ------------------------------------------------------------------ */

/* The level the board asks for, but not more power than the ceiling
 * allows: the floor level is the highest-power level still permitted,
 * and a larger number is less power. */
CEDAR_RAM_ALWAYS
static uint8_t at_least_floor(const struct cedar_phy *phy, uint8_t level)
{
    return level > phy->floor_level ? level : phy->floor_level;
}

/*
 * Give every rate class its power level.  The board's table has one
 * entry per modulation (MCS0..7); the 20 MHz and the 40 MHz class of a
 * modulation share it.  802.11b uses level 0, the highest, unless the
 * board enables its own level for it.
 */
CEDAR_RAM_ALWAYS
static void level_per_class(struct cedar_phy *phy)
{
    /* The first 11b power index (init data byte 59); the second is
     * not used on this path. */
    uint8_t override = phy->board.dsss_override_en
                       ? phy->board.dsss_override[0] : 0;

    for (unsigned i = 0; i < NUM_OFDM_CLASSES; i++)
        phy->class_level[i] = at_least_floor(phy,
                                             phy->board.rate_level[i % 8]);
    phy->class_level[CLASS_11B] = at_least_floor(phy, override);
}

/* ------------------------------------------------------------------ */
/* Section 4: regulatory limits                                        */
/* ------------------------------------------------------------------ */

CEDAR_RAM_ALWAYS
static uint8_t cap_limit(uint8_t v)
{
    return v > LIMIT_CAP ? LIMIT_CAP : v;
}

/*
 * The board's limits for one channel.
 *
 * Limits differ per channel because emissions must fall off at the
 * band edges, and per modulation because 802.11b concentrates its
 * power in less bandwidth.  Two table formats exist:
 *
 * Nibble format: one byte per channel, low nibble the OFDM limit and
 * high nibble the 802.11b limit; the 40 MHz limits are nine nibbles
 * for centre channels 3..11.  (The public CE table has 0x42 on every
 * channel: OFDM at most level 2, 802.11b at most level 4.)
 *
 * Byte format: separate per-channel tables for 802.11b and for OFDM,
 * and the 40 MHz limits as five bytes plus four, each capped at 25.
 *
 * Section 4.1.
 */
CEDAR_RAM_ALWAYS
static struct limits limits_for_channel(const struct cedar_board *b,
                                        int channel)
{
    struct limits lim = { 0, 0, 0 };
    int n = channel - FIRST_HT40_CENTRE;
    bool has_ht40 = channel >= FIRST_HT40_CENTRE
                    && channel <= LAST_HT40_CENTRE;

    /* Channels outside 1..14 are outside spec/state.md "Value
     * ranges"; all limits 0 is only for memory safety. */
    if (channel < 1 || channel > 14)
        return lim;

    if (b->limit_mode == LIMIT_MODE_NIBBLES) {
        uint8_t v = b->limit_20_first[channel - 1];

        lim.l0 = v & 0x0fu;
        lim.l1 = v >> 4;
        if (has_ht40) {
            uint8_t w = b->limit_40_first[n / 2];

            lim.l2 = (n % 2 == 0) ? (w & 0x0fu) : (w >> 4);
        }
    } else if (b->limit_mode == LIMIT_MODE_BYTES) {
        lim.l1 = cap_limit(b->limit_20_first[channel - 1]);
        lim.l0 = cap_limit(b->limit_20_second[channel - 1]);
        if (has_ht40)
            lim.l2 = cap_limit(n <= 4 ? b->limit_40_first[n]
                                      : b->limit_40_second[n - 5]);
    }
    return lim;
}

/*
 * Limits for the current channel, with the 40 MHz correction: for a
 * 40 MHz channel the channel number is the centre, but the 20 MHz and
 * 802.11b limits that matter are those of the primary, two channel
 * numbers away.  The reference does this only for centre channels 3,
 * 4 (secondary above) and 10, 11 (secondary below); presumably only
 * there does the primary sit on an edge channel with a different
 * limit.
 *
 * Section 4.2 step 2.
 */
CEDAR_RAM_ALWAYS
static struct limits limits_with_primary(const struct cedar_phy *phy,
                                         int channel)
{
    struct limits lim = limits_for_channel(&phy->board, channel);
    int primary = 0;

    if ((channel == 3 || channel == 4) && phy->cal.bw_cfg == 2)
        primary = channel - 2;
    else if ((channel == 10 || channel == 11) && phy->cal.bw_cfg == 3)
        primary = channel + 2;

    if (primary) {
        struct limits p = limits_for_channel(&phy->board, primary);

        lim.l0 = p.l0;
        lim.l1 = p.l1;
    }
    return lim;
}

/*
 * Apply a limit to one OFDM class i (0..15).
 *
 * A class already at or below the limit's power is left alone.  A
 * limit that names a level moves the class to that level.  A limit in
 * dB below level 5 has no level of its own: the class keeps the lowest
 * slot and that slot's gain is lowered instead.  For that the 20 MHz
 * classes use slot 5 and the 40 MHz classes slot 6, so that the two
 * widths can be limited independently; and once limits are active a
 * 40 MHz class never stays on slot 5.
 *
 * t: target powers per level; g: digital gains per level before any
 * limit.  All arithmetic is 8-bit.
 *
 * Section 4.2 step 3.
 */
CEDAR_RAM_ALWAYS
static void limit_class(struct cedar_phy *phy, unsigned i, uint8_t lim,
                        const uint8_t t[CEDAR_NUM_LEVELS],
                        const int8_t g[CEDAR_NUM_LEVELS])
{
    if (phy->class_level[i] < lim) {
        if (lim < FIRST_DB_LIMIT) {
            phy->class_level[i] = lim;
            phy->class_power[i] = t[lim];
        } else {
            unsigned d = QDB_PER_DB * (lim - LOWEST_LEVEL);
            unsigned slot = i < FIRST_HT40_CLASS ? LOWEST_LEVEL
                                                 : SLOT_HT40_LOW;

            phy->class_power[i] = (uint8_t)(t[LOWEST_LEVEL] - d);
            phy->class_level[i] = (uint8_t)slot;
            phy->slot_gain[slot] =
                (int8_t)(uint8_t)((unsigned)g[LOWEST_LEVEL] - d);
        }
    }
    if (i >= FIRST_HT40_CLASS && phy->class_level[i] == LOWEST_LEVEL)
        phy->class_level[i] = SLOT_HT40_LOW;
}

/* The same for 802.11b, which always uses slot 7: the slot's gain is
 * recomputed from the limiting level (or from level 5 lowered by the
 * dB amount), keeping its 1.5 dB bonus.  Section 4.2 step 4. */
CEDAR_RAM_ALWAYS
static void limit_class_11b(struct cedar_phy *phy, uint8_t lim,
                            const uint8_t t[CEDAR_NUM_LEVELS],
                            const int8_t g[CEDAR_NUM_LEVELS])
{
    if (!(phy->class_level[CLASS_11B] < lim))
        return;
    if (lim < FIRST_DB_LIMIT) {
        phy->class_level[CLASS_11B] = lim;
        phy->class_power[CLASS_11B] = t[lim];
        phy->slot_gain[SLOT_11B] =
            (int8_t)(uint8_t)((unsigned)g[lim] + DSSS_EXTRA_GAIN);
    } else {
        unsigned d = QDB_PER_DB * (lim - LOWEST_LEVEL);

        phy->class_power[CLASS_11B] = (uint8_t)(t[LOWEST_LEVEL] - d);
        phy->slot_gain[SLOT_11B] =
            (int8_t)(uint8_t)((unsigned)g[LOWEST_LEVEL] + DSSS_EXTRA_GAIN
                              - d);
    }
}

/* Apply the board's regulatory limits for this channel to the levels,
 * target powers and slot gains.  Section 4.2. */
CEDAR_RAM_ALWAYS
static void apply_limits(struct cedar_phy *phy, int channel,
                         const uint8_t t[CEDAR_NUM_LEVELS],
                         const int8_t g[CEDAR_NUM_LEVELS])
{
    struct limits lim = limits_with_primary(phy, channel);

    /* Ascending order matters in principle: a later class may rewrite
     * the gain of slot 5 or 6 set by an earlier one.  All classes of a
     * group share one limit, so in practice every write carries the
     * same value. */
    for (unsigned i = 0; i < NUM_OFDM_CLASSES; i++)
        limit_class(phy, i, i < FIRST_HT40_CLASS ? lim.l0 : lim.l2, t, g);
    limit_class_11b(phy, lim.l1, t, g);
}

/* ------------------------------------------------------------------ */
/* Section 6: per-rate slot selection registers                        */
/* ------------------------------------------------------------------ */

/*
 * The slot table.  Sixteen registers of eight 4-bit fields appear to
 * form one table indexed by the hardware's 7-bit rate code,
 * rate * 4 + sub: "rate" follows the public wifi_phy_rate_t numbering
 * (0..7 802.11b, 8..15 802.11g, 16..23 HT MCS0..7, 24..31 the same
 * with short guard interval) and "sub" is a 2-bit qualifier whose
 * value 3 selects the 40 MHz variant.  One register covers two
 * consecutive rates: fields 0..3 the even one, fields 4..7 the odd
 * one.  This reading is inferred from the write patterns below and
 * has not been confirmed by a transmit test.
 */

/* A class's level as a 4-bit slot number. */
CEDAR_RAM_ALWAYS
static uint32_t slot_of_class(const struct cedar_phy *phy, unsigned cls)
{
    return phy->class_level[cls] & 0x0fu;
}

/*
 * Write the slot table for normal, rate-dependent power.
 *
 * Plain writes of whole registers, except the long-range patch.
 */
CEDAR_RAM_ALWAYS
void cedar_tx_slot_select_normal(struct cedar_phy *phy)
{
    /* The hardware orders the 802.11g rates 48, 24, 12, 6, 54, 36,
     * 18, 9 Mbit/s.  This gives, for each, the class (the HT MCS) of
     * the same modulation and coding; 9 Mbit/s has no HT twin and
     * shares the entry of 6 Mbit/s. */
    static const uint8_t mcs_of_11g_rate[8] = { 5, 3, 1, 0, 6, 4, 2, 0 };

    /* 802.11g: every sub-field of a rate gets the slot of its MCS
     * twin. */
    for (unsigned q = 0; q < 4; q++) {
        uint32_t low = slot_of_class(phy, mcs_of_11g_rate[2 * q]);
        uint32_t high = slot_of_class(phy, mcs_of_11g_rate[2 * q + 1]);

        cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_11G(q),
                            low * 0x1111u | high * 0x11110000u);
    }

    /* Long range, the vendor's proprietary low-rate mode: rate codes
     * 9 and 10 are forced to the 802.11b slot.  Most likely the
     * hardware reuses these two codes for the two long-range rates,
     * which are sent at the 802.11b power. */
    if (phy->long_range) {
        cedar_reg_set_field(CEDAR_REG_RATE_SLOT_11G(0),
                            CEDAR_RATE_SLOT_UPPER_HALF, 0x7777);
        cedar_reg_set_field(CEDAR_REG_RATE_SLOT_11G(1),
                            CEDAR_RATE_SLOT_LOWER_HALF, 0x7777);
    }

    /* HT: sub 0..2 use the 20 MHz class of the MCS, sub 3 the 40 MHz
     * class. */
    for (unsigned q = 0; q < 4; q++) {
        uint32_t v = slot_of_class(phy, 2 * q) * 0x111u
                     | slot_of_class(phy, 2 * q + 8) << 12
                     | slot_of_class(phy, 2 * q + 1) * 0x1110000u
                     | slot_of_class(phy, 2 * q + 9) << 28;

        cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_HT(q), v);
    }
}

/*
 * Write the fixed part of the slot table: every 802.11b rate to slot
 * 7, and the short-guard-interval HT rates to "slots" 8..15.  What a
 * slot number above 7 selects is unknown (there are only eight gain
 * bytes); our best guess is "as the long-guard-interval rate".
 *
 * Eight writes in the reference's order.  Not on the channel-change
 * path: these registers keep the values init gave them.  Provided for
 * the code that turns rate-dependent selection off.
 */
CEDAR_RAM_ALWAYS
void cedar_tx_slot_select_fixed(void)
{
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_SGI(0), 0xfedcba98u);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_SGI(1), 0xffffffffu);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_SGI(2), 0xffffffffu);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_SGI(3), 0xffffffffu);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_11B(0), 0x77777777u);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_11B(1), 0x77777777u);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_11B(2), 0x77777777u);
    cedar_hal_reg_write(CEDAR_REG_RATE_SLOT_11B(3), 0x77777777u);
}

/* ------------------------------------------------------------------ */
/* Section 9: analogue gain selection                                  */
/* ------------------------------------------------------------------ */

/*
 * The PA gain table: seventeen PA codes in order of falling gain, and
 * the gain of each in 0.25 dB relative to code 0x5f, the default
 * operating point.  The range is +2.5 dB (0x7f) down to -39.75 dB.
 * With the low nibble at 0xf the high nibbles 7, 6, 5 give +10, +5, 0:
 * 1.25 dB per step of the driver stage.  The last entry repeats code
 * 0x00 and is never selected.
 */
#define PA_TABLE_LEN       17
#define PA_LAST_SELECTABLE 15

static const uint8_t pa_table_code[PA_TABLE_LEN] = {
    0x7f, 0x6f, 0x5f, 0x7a, 0x5a, 0x69, 0x75, 0x55, 0x74,
    0x54, 0x44, 0x60, 0x40, 0x20, 0x10, 0x00, 0x00,
};

static const int16_t pa_table_gain[PA_TABLE_LEN] = {
    10, 5, 0, -8, -18, -25, -34, -44, -55,
    -65, -71, -84, -96, -113, -127, -151, -159,
};

/*
 * Table gain of the PA code currently in use, the reference against
 * which a change is measured.
 *
 * For a code that is not in the table the reference library has no
 * value of its own: its variable is never assigned and holds what the
 * caller happened to leave in a register.  The case is reachable:
 * lowering the power ceiling below the lowest level produces codes
 * such as 0x5e that the table does not list.  What the register holds
 * depends on the path the call came by, so each caller says what the
 * reference is on its path (off_table).
 */
CEDAR_RAM_ALWAYS
static int pa_reference_gain(uint16_t pa_code, int16_t off_table)
{
    for (unsigned i = 0; i < PA_TABLE_LEN; i++)
        if (pa_table_code[i] == pa_code)
            return pa_table_gain[i];
    return off_table;
}

/*
 * Choose the analogue TX gain for a requested gain change.
 *
 * request: wanted gain in 0.25 dB relative to the PA code passed in.
 * The smallest table gain that is still at least the request is
 * chosen, so that the digital gain never has to make up a shortfall.
 * *pa_code is replaced by the chosen code; in Wi-Fi mode *bb_gain is
 * set to the one baseband gain Wi-Fi uses, in Bluetooth mode it is
 * left alone (the same PA serves both radios).  Returns the gain
 * actually obtained, same unit and reference as the request.
 *
 * off_table: the reference gain to assume when the PA code passed in
 * is not a table code (see pa_reference_gain).
 *
 * The reference has a further branch for a baseband gain of 0x30 with
 * 2 dB extra; its condition can never be true, so it is left out.
 */
CEDAR_RAM_ALWAYS
int16_t cedar_tx_analog_gain_select(int16_t request, uint16_t *pa_code,
                                    uint16_t *bb_gain, bool wifi_mode,
                                    int16_t off_table)
{
    int ref = pa_reference_gain(*pa_code, off_table);
    unsigned j = PA_LAST_SELECTABLE;

    for (unsigned i = 0; i < PA_TABLE_LEN; i++) {
        if (pa_table_gain[i] - ref < request) {
            j = i ? i - 1 : 0;
            break;
        }
    }
    *pa_code = pa_table_code[j];
    if (wifi_mode)
        *bb_gain = WIFI_BB_GAIN;
    return (int16_t)(pa_table_gain[j] - ref);
}

/* ------------------------------------------------------------------ */
/* Section 7: apply the gain table                                     */
/* ------------------------------------------------------------------ */

/* Park the radio so that no frame goes out with a mixture of old and
 * new gain settings. */
CEDAR_RAM_ALWAYS
void cedar_txrx_park(void)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_OFF,
                        FORCE_PARK_FIRST);
    cedar_hal_delay_us(FORCE_STEP_US);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_OFF,
                        FORCE_PARK_BOTH);
    cedar_hal_delay_us(FORCE_STEP_US);
}

/* Release it again, in the same order. */
CEDAR_RAM_ALWAYS
void cedar_txrx_unpark(void)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_OFF,
                        FORCE_RELEASE_FIRST);
    cedar_hal_delay_us(FORCE_STEP_US);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_OFF,
                        FORCE_RELEASE_BOTH);
    cedar_hal_delay_us(FORCE_STEP_US);
}

/* Four slot gains packed one byte each, first in the low byte. */
CEDAR_RAM_ALWAYS
static uint32_t pack_gains(const int8_t dg[4])
{
    return (uint32_t)(uint8_t)dg[0] | (uint32_t)(uint8_t)dg[1] << 8
           | (uint32_t)(uint8_t)dg[2] << 16 | (uint32_t)(uint8_t)dg[3] << 24;
}

/*
 * Split the slot gains into the analogue gain and eight digital gains
 * and write both to the hardware.
 *
 * "base" is how far all gains must move from their calibrated values:
 * the correction the power tracking loop has accumulated, minus an
 * accumulated attenuation correction.  The analogue gain is picked for
 * the lowest level plus a margin; whatever it does not provide is
 * left to the digital gains, clamped to their range.
 *
 * off_table: the reference gain for a current PA code that is not a
 * table code; it differs by caller (cedar_tx_analog_gain_select).
 *
 * spec/tx_power.md section 7.
 */
CEDAR_RAM_ALWAYS
void cedar_tx_apply_gain_table(struct cedar_phy *phy, int16_t off_table)
{
    int base = phy->cal.track_power - phy->cal.track_atten;
    int16_t request = (int16_t)(base + phy->slot_gain[LOWEST_LEVEL]
                                + ANALOG_GAIN_MARGIN);
    /* The selection works on a copy: the pair it returns is used for
     * the gain memory below and the stored current pair stays as it
     * is. */
    uint16_t pa_code = phy->cur_pa_code;
    uint16_t bb_gain = phy->cur_bb_gain;
    int16_t adjusted = cedar_tx_analog_gain_select(request, &pa_code,
                                                   &bb_gain, true,
                                                   off_table);
    /* The remainder and the sums are signed 16-bit in the reference. */
    int16_t delta = (int16_t)(uint16_t)(unsigned)(base - adjusted);
    int8_t dg[CEDAR_NUM_SLOTS];

    for (unsigned k = 0; k < CEDAR_NUM_SLOTS; k++) {
        int16_t sum = (int16_t)(uint16_t)(unsigned)(delta
                                                    + phy->slot_gain[k]);

        dg[k] = (int8_t)cedar_hal_rom11_get_data_sat(sum, DGAIN_MAX,
                                                     DGAIN_MIN);
    }

    /* "Gain forced" appears to be a test facility that freezes the
     * gain registers. */
    if (phy->gain_forced)
        return;
    /* Analogue and digital gains change together, with the radio
     * parked. */
    cedar_txrx_park();
    cedar_tx_gain_mem_write(phy, pa_code, bb_gain);
    cedar_hal_reg_write(CEDAR_REG_TX_DGAIN_0_3, pack_gains(&dg[0]));
    cedar_hal_reg_write(CEDAR_REG_TX_DGAIN_4_7, pack_gains(&dg[4]));
    cedar_txrx_unpark();
}

/* ------------------------------------------------------------------ */
/* Section 3: per-channel digital gain                                 */
/* ------------------------------------------------------------------ */

/* Digital gain of each level on this channel: the calibrated
 * attenuation, interpolated between the anchor channels and negated
 * to give a gain relative to digital full scale. */
CEDAR_RAM_ALWAYS
static void level_gains(const struct cedar_phy *phy, int8_t channel,
                        int8_t g[CEDAR_NUM_LEVELS])
{
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++) {
        int8_t column[NUM_ANCHORS];

        for (unsigned j = 0; j < NUM_ANCHORS; j++)
            column[j] = phy->cal.tx_atten[j][k];
        g[k] = (int8_t)(uint8_t)(0u - (unsigned)
                   cedar_rom90_chan_interp(column, (uint8_t)channel));
    }
}

/*
 * Recompute and write all TX gains for a channel.
 *
 * Leaves behind, for the power tracking loop: the level of each rate
 * class, each class's target power (what the loop compares the
 * detector reading against) and the slot gains.  Always returns 0.
 *
 * spec/tx_power.md section 3.
 */
CEDAR_RAM_ALWAYS
int cedar_tx_digital_gain(struct cedar_phy *phy, int8_t channel)
{
    uint8_t t[CEDAR_NUM_LEVELS];
    int8_t g[CEDAR_NUM_LEVELS];
    unsigned lvl_11b;

    target_per_level(phy, t);
    level_gains(phy, channel, g);
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
        phy->slot_gain[k] = g[k];

    level_per_class(phy);

    /* Slot 6 starts as a copy of the lowest level; only a regulatory
     * limit makes it differ. */
    phy->slot_gain[SLOT_HT40_LOW] = phy->slot_gain[LOWEST_LEVEL];
    /* A level above 5 for 802.11b is outside spec/state.md "Value
     * ranges"; the clamp is only for memory safety. */
    lvl_11b = phy->class_level[CLASS_11B];
    if (lvl_11b > SLOT_11B)
        lvl_11b = SLOT_11B;
    phy->slot_gain[SLOT_11B] =
        (int8_t)(uint8_t)((unsigned)phy->slot_gain[lvl_11b]
                          + DSSS_EXTRA_GAIN);

    for (unsigned i = 0; i < CEDAR_NUM_CLASSES; i++)
        phy->class_power[i] = level_power(t, phy->class_level[i]);

    if (phy->board.limit_mode == LIMIT_MODE_NIBBLES
        || phy->board.limit_mode == LIMIT_MODE_BYTES)
        apply_limits(phy, channel, t, g);

    cedar_tx_slot_select_normal(phy);
    /* On this path the reference library's stand-in for the gain of a
     * PA code outside the table is the floor level, left over from
     * the level computation above.  Such a code only arises together
     * with floor level 5, so the gains come out as if the code were
     * 0x6f (table gain 5).  (The reference's value could be disturbed
     * by an interrupt, or with "long range" set by the firmware's
     * register read; neither is reproduced.) */
    cedar_tx_apply_gain_table(phy, phy->floor_level);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Section 5: set the maximum TX power                                 */
/* ------------------------------------------------------------------ */

/*
 * The ceiling is below the lowest level.  Digital gain alone would
 * cost too much DAC resolution, so the PA itself is turned down.
 *
 * lowest: the lowest level's target, 0.25 dBm.  Returns the PA code
 * to use: the calibrated driver nibble with a reduced output nibble.
 * Power tracking is switched off, most likely because the power
 * detector is not accurate at such low output.
 */
CEDAR_RAM_ALWAYS
static uint16_t pa_backoff(struct cedar_phy *phy, int lowest)
{
    /* For each PA output nibble, how far the output drops below full
     * (nibble 0xf): 8, 18, 24, 32, 44, 56, 68 units, that is 2, 4.5,
     * 6, 8, 11, 14 and 17 dB, and 92 units (23 dB) for nibble 0.  Each
     * threshold is one more than the reduction, so the smallest
     * reduction that reaches the ceiling is chosen. */
    static const struct {
        int     below;      /* row applies when the shortfall < below */
        uint8_t pa_nibble;
        uint8_t reduction;  /* 0.25 dB */
    } rows[] = {
        { 9, 14, 8 }, { 19, 10, 18 }, { 25, 7, 24 }, { 33, 6, 32 },
        { 45, 5, 44 }, { 57, 2, 56 }, { 69, 1, 68 },
    };
    /* The shortfall is kept in eight bits, so it wraps at 256.  With
     * real targets (13 to 19.5 dBm) it cannot get that far; the wrap
     * only shows with nonsensical ones. */
    int diff = (uint8_t)(lowest - phy->max_power);
    unsigned pa_nibble = 0, reduction = 92;

    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        if (diff < rows[i].below) {
            pa_nibble = rows[i].pa_nibble;
            reduction = rows[i].reduction;
            break;
        }
    }
    phy->tracking_disabled = 1;
    phy->floor_level = LOWEST_LEVEL;
    phy->effective_max_power = (int8_t)(uint8_t)((unsigned)lowest
                                                 - reduction);
    return (uint16_t)((phy->cal.cal_pa_code & PA_DRIVER_MASK) | pa_nibble);
}

/*
 * The normal case: the ceiling is at or above the lowest level.  The
 * floor becomes the highest-power level whose target does not exceed
 * the ceiling; levels above it are simply not used, and the PA runs
 * at full output.  Returns the PA code to use.
 */
CEDAR_RAM_ALWAYS
static uint16_t pick_floor_level(struct cedar_phy *phy,
                                 const uint8_t t[CEDAR_NUM_LEVELS])
{
    unsigned level = 0;

    for (unsigned k = LOWEST_LEVEL; k >= 1; k--) {
        if (phy->max_power < t[k - 1]) {
            level = k;
            break;
        }
    }
    phy->tracking_disabled = 0;
    phy->floor_level = (uint8_t)level;
    phy->effective_max_power = (int8_t)t[level];
    return (uint16_t)((phy->cal.cal_pa_code & 0xffu) | PA_FULL_OUTPUT);
}

/*
 * Set the TX power ceiling and recompute everything that depends on
 * it.  This is the body of the public phy_set_most_tpw
 * (cedar_phy_set_most_tpw); on a channel change it is reached through
 * the channel-14 filter.
 *
 * power: ceiling in 0.25 dBm, signed.  The ceiling actually achieved
 * is kept in effective_max_power for reporting.
 *
 * spec/tx_power.md section 5.
 */
CEDAR_RAM_ALWAYS
void cedar_set_max_tx_power(struct cedar_phy *phy, int8_t power)
{
    uint8_t t[CEDAR_NUM_LEVELS];
    uint16_t pa_code;

    phy->max_power = power;
    target_per_level(phy, t);

    /* The ceiling is a signed byte and the targets unsigned bytes,
     * both widened to int for the comparison (which is what the C
     * promotions do here). */
    if (phy->max_power < t[LOWEST_LEVEL])
        pa_code = pa_backoff(phy, t[LOWEST_LEVEL]);
    else
        pa_code = pick_floor_level(phy, t);

    phy->cur_pa_code = pa_code;
    cedar_tx_gain_mem_write(phy, pa_code, phy->cur_bb_gain);
    (void)cedar_tx_digital_gain(phy, phy->cal.channel);
    /* For the tracking loop; our best guess is that it restarts its
     * averaging on this. */
    phy->limit_changed = 1;
}
