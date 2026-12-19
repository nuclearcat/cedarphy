/*
 * TX power: targets, limits, slot selection, digital and analogue
 * gain.  spec/tx_power.md.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define LOWEST_LEVEL   (CEDAR_NUM_LEVELS - 1)   /* level 5 */
#define SLOT_HT_LOW    6    /* second copy of level 5, classes 8..15 */
#define SLOT_CLASS16   7
#define CLASS16        16
#define LIMIT_CAP      25

struct limits {
    uint8_t l0;   /* classes 0..7 */
    uint8_t l1;   /* class 16 */
    uint8_t l2;   /* classes 8..15 */
};

/* Target power of a level.
 * SPEC-GAP: spec/tx_power.md sections 3 to 5 index T[] with level
 * numbers taken from init data (per-rate table, 11b override, limit
 * tables) without stating a bound; T has six entries.  A level above 5
 * is read as level 5 here so that the array is not overrun. */
static uint8_t level_power(const uint8_t t[CEDAR_NUM_LEVELS], unsigned level)
{
    return t[level > LOWEST_LEVEL ? LOWEST_LEVEL : level];
}

/* ------------------------------------------------------------------ */
/* Section 1: target power per level                                   */
/* ------------------------------------------------------------------ */

static void target_per_level(struct cedar_phy *phy,
                             uint8_t t[CEDAR_NUM_LEVELS])
{
    int8_t anchors[4];
    int8_t backoff;

    for (unsigned j = 0; j < 4; j++)
        anchors[j] = (int8_t)(phy->cal.backoff_anchor[j] & 0xff);
    backoff = cedar_rom90_chan_interp(anchors, (uint8_t)phy->cal.channel);

    cedar_hal_rom99_target_power_add_backoff(t, phy->cal.level_target,
                                             backoff);
    t[0] = (uint8_t)(t[0] + (unsigned)phy->vdd_offset
                     - ((unsigned)phy->user_backoff & 0xffu));
}

/* ------------------------------------------------------------------ */
/* Section 2: level per rate class                                     */
/* ------------------------------------------------------------------ */

static uint8_t at_least_floor(const struct cedar_phy *phy, uint8_t level)
{
    return level > phy->floor_level ? level : phy->floor_level;
}

static void level_per_class(struct cedar_phy *phy)
{
    /* SPEC-GAP: spec/tx_power.md section 2 speaks of one "11b override
     * value"; spec/init_data.md lists two bytes (59..60, "802.11b
     * power indexes").  Which one is the value is not stated.  The
     * first (byte 59) is used. */
    uint8_t override = phy->board.dsss_override_en
                       ? phy->board.dsss_override[0] : 0;

    for (unsigned i = 0; i < 16; i++)
        phy->class_level[i] = at_least_floor(phy,
                                             phy->board.rate_level[i % 8]);
    phy->class_level[CLASS16] = at_least_floor(phy, override);
}

/* ------------------------------------------------------------------ */
/* Section 4: regulatory limits                                        */
/* ------------------------------------------------------------------ */

static uint8_t cap_limit(uint8_t v)
{
    return v > LIMIT_CAP ? LIMIT_CAP : v;
}

/* Section 4.1: limits for a channel. */
static struct limits limits_for_channel(const struct cedar_board *b,
                                        int channel)
{
    struct limits lim = { 0, 0, 0 };
    int n = channel - 3;
    bool has_ht40 = channel >= 3 && channel <= 11;

    /* SPEC-GAP: spec/tx_power.md section 4.1 indexes the 20 MHz
     * tables by channel 1..14; other channels are not specified.  All
     * limits are 0 for them here. */
    if (channel < 1 || channel > 14)
        return lim;

    if (b->limit_mode == 2) {
        uint8_t v = b->limit_20_first[channel - 1];

        lim.l0 = v & 0x0fu;
        lim.l1 = v >> 4;
        if (has_ht40) {
            uint8_t w = b->limit_40_first[n / 2];

            lim.l2 = (n % 2 == 0) ? (w & 0x0fu) : (w >> 4);
        }
    } else if (b->limit_mode == 3) {
        lim.l1 = cap_limit(b->limit_20_first[channel - 1]);
        lim.l0 = cap_limit(b->limit_20_second[channel - 1]);
        if (has_ht40)
            lim.l2 = cap_limit(n <= 4 ? b->limit_40_first[n]
                                      : b->limit_40_second[n - 5]);
    }
    return lim;
}

/* Section 4.2 step 2: for 40 MHz the channel is the centre; L0 and L1
 * come from the primary. */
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

/* Section 4.2 step 3 for one class i in 0..15. */
static void limit_class(struct cedar_phy *phy, unsigned i, uint8_t lim,
                        const uint8_t t[CEDAR_NUM_LEVELS],
                        const int8_t g[CEDAR_NUM_LEVELS])
{
    if (phy->class_level[i] < lim) {
        if (lim < 6) {
            phy->class_level[i] = lim;
            phy->class_power[i] = t[lim];
        } else {
            unsigned d = 4u * (lim - 5u);
            unsigned slot = i < 8 ? LOWEST_LEVEL : SLOT_HT_LOW;

            phy->class_power[i] = (uint8_t)(t[LOWEST_LEVEL] - d);
            phy->class_level[i] = (uint8_t)slot;
            phy->slot_gain[slot] =
                (int8_t)(uint8_t)((unsigned)g[LOWEST_LEVEL] - d);
        }
    }
    if (i >= 8 && phy->class_level[i] == LOWEST_LEVEL)
        phy->class_level[i] = SLOT_HT_LOW;
}

/* Section 4.2 step 4: class 16. */
static void limit_class16(struct cedar_phy *phy, uint8_t lim,
                          const uint8_t t[CEDAR_NUM_LEVELS],
                          const int8_t g[CEDAR_NUM_LEVELS])
{
    if (!(phy->class_level[CLASS16] < lim))
        return;
    if (lim < 6) {
        phy->class_level[CLASS16] = lim;
        phy->class_power[CLASS16] = t[lim];
        phy->slot_gain[SLOT_CLASS16] =
            (int8_t)(uint8_t)((unsigned)g[lim] + 6u);
    } else {
        unsigned d = 4u * (lim - 5u);

        phy->class_power[CLASS16] = (uint8_t)(t[LOWEST_LEVEL] - d);
        phy->slot_gain[SLOT_CLASS16] =
            (int8_t)(uint8_t)((unsigned)g[LOWEST_LEVEL] + 6u - d);
    }
}

/* Section 4.2: apply the limits. */
static void apply_limits(struct cedar_phy *phy, int channel,
                         const uint8_t t[CEDAR_NUM_LEVELS],
                         const int8_t g[CEDAR_NUM_LEVELS])
{
    struct limits lim = limits_with_primary(phy, channel);

    /* Ascending i: a later class may overwrite GT[5] or GT[6] set by
     * an earlier one, as the spec notes. */
    for (unsigned i = 0; i < 16; i++)
        limit_class(phy, i, i < 8 ? lim.l0 : lim.l2, t, g);
    limit_class16(phy, lim.l1, t, g);
}

/* ------------------------------------------------------------------ */
/* Section 6: per-rate slot selection registers                        */
/* ------------------------------------------------------------------ */

static uint32_t nibble(const struct cedar_phy *phy, unsigned cls)
{
    return phy->class_level[cls] & 0x0fu;
}

/* "Normal" */
void cedar_tx_slot_select_normal(struct cedar_phy *phy)
{
    static const uint8_t m[8] = { 5, 3, 1, 0, 6, 4, 2, 0 };

    for (unsigned q = 0; q < 4; q++) {
        uint32_t low = nibble(phy, m[2 * q]);
        uint32_t high = nibble(phy, m[2 * q + 1]);

        cedar_hal_reg_write(CEDAR_REG_SLOT_A0 + 4u * q,
                            low * 0x1111u | high * 0x11110000u);
    }

    if (phy->long_range) {
        cedar_reg_set_field(CEDAR_REG_SLOT_A0, 31, 16, 0x7777);
        cedar_reg_set_field(CEDAR_REG_SLOT_A0 + 4u, 15, 0, 0x7777);
    }

    for (unsigned q = 0; q < 4; q++) {
        uint32_t v = nibble(phy, 2 * q) * 0x111u
                     | nibble(phy, 2 * q + 8) << 12
                     | nibble(phy, 2 * q + 1) * 0x1110000u
                     | nibble(phy, 2 * q + 9) << 28;

        cedar_hal_reg_write(CEDAR_REG_SLOT_B0 + 4u * q, v);
    }
}

/* "Fixed": not on the channel-change path; provided for later use.
 * SPEC-GAP: spec/tx_power.md section 6 lists the eight writes of the
 * "fixed" form without saying whether the order written is the order
 * performed; they are done in the order listed. */
void cedar_tx_slot_select_fixed(void)
{
    cedar_hal_reg_write(0x3ff4506cu, 0xfedcba98u);
    cedar_hal_reg_write(0x3ff45070u, 0xffffffffu);
    cedar_hal_reg_write(0x3ff45074u, 0xffffffffu);
    cedar_hal_reg_write(0x3ff45078u, 0xffffffffu);
    cedar_hal_reg_write(0x3ff4503cu, 0x77777777u);
    cedar_hal_reg_write(0x3ff45040u, 0x77777777u);
    cedar_hal_reg_write(0x3ff45044u, 0x77777777u);
    cedar_hal_reg_write(0x3ff45048u, 0x77777777u);
}

/* ------------------------------------------------------------------ */
/* Section 9: analogue gain selection                                  */
/* ------------------------------------------------------------------ */

#define PA_TABLE_LEN 17

static const uint8_t pa_table_code[PA_TABLE_LEN] = {
    0x7f, 0x6f, 0x5f, 0x7a, 0x5a, 0x69, 0x75, 0x55, 0x74,
    0x54, 0x44, 0x60, 0x40, 0x20, 0x10, 0x00, 0x00,
};

static const int16_t pa_table_gain[PA_TABLE_LEN] = {
    10, 5, 0, -8, -18, -25, -34, -44, -55,
    -65, -71, -84, -96, -113, -127, -151, -159,
};

/* Step 1: gain of the first entry with this PA code. */
static int pa_reference_gain(uint16_t pa_code)
{
    for (unsigned i = 0; i < PA_TABLE_LEN; i++)
        if (pa_table_code[i] == pa_code)
            return pa_table_gain[i];
    /* SPEC-GAP: spec/tx_power.md section 9 step 1: with no matching
     * entry the original uses an uninitialised value, so the result is
     * not specified.  The spec says callers always pass a table code,
     * but section 5 step 3 produces codes such as 0x5e that are not in
     * the table.  A reference of 0 is used. */
    return 0;
}

/* The pair is updated in place; bb_gain only in Wi-Fi mode.  The
 * branch the spec says cannot be taken (baseband gain 0x30) is
 * omitted, as the spec directs. */
int16_t cedar_tx_analog_gain_select(int16_t request, uint16_t *pa_code,
                                    uint16_t *bb_gain, bool wifi_mode)
{
    int ref = pa_reference_gain(*pa_code);
    unsigned j = 15;

    for (unsigned i = 0; i < PA_TABLE_LEN; i++) {
        if (pa_table_gain[i] - ref < request) {
            j = i ? i - 1 : 0;
            break;
        }
    }
    *pa_code = pa_table_code[j];
    if (wifi_mode)
        *bb_gain = 0x120;
    return (int16_t)(pa_table_gain[j] - ref);
}

/* ------------------------------------------------------------------ */
/* Section 7: apply the gain table                                     */
/* ------------------------------------------------------------------ */

/* TX/RX force off, enter. */
static void txrx_force_enter(void)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, 11, 8, 8);
    cedar_hal_delay_us(1);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, 11, 8, 0xa);
    cedar_hal_delay_us(1);
}

/* TX/RX force off, leave. */
static void txrx_force_leave(void)
{
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, 11, 8, 2);
    cedar_hal_delay_us(1);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, 11, 8, 0);
    cedar_hal_delay_us(1);
}

/* Four slot gains packed one byte each, first in the low byte. */
static uint32_t pack_gains(const int8_t dg[4])
{
    return (uint32_t)(uint8_t)dg[0] | (uint32_t)(uint8_t)dg[1] << 8
           | (uint32_t)(uint8_t)dg[2] << 16 | (uint32_t)(uint8_t)dg[3] << 24;
}

static void apply_gain_table(struct cedar_phy *phy)
{
    int base = phy->cal.track_power - phy->cal.track_atten;
    int16_t request = (int16_t)(base + phy->slot_gain[LOWEST_LEVEL] + 20);
    /* SPEC-GAP: spec/tx_power.md section 7 step 3 says the selection
     * "returns ... a new pair" and step 6.2 writes it to the gain
     * memory, but does not say whether the new pair also becomes the
     * current analogue gain pair.  It is not stored here. */
    uint16_t pa_code = phy->cur_pa_code;
    uint16_t bb_gain = phy->cur_bb_gain;
    int16_t adjusted = cedar_tx_analog_gain_select(request, &pa_code,
                                                   &bb_gain, true);
    int delta = base - adjusted;
    int8_t dg[CEDAR_NUM_SLOTS];

    for (unsigned k = 0; k < CEDAR_NUM_SLOTS; k++)
        dg[k] = (int8_t)cedar_hal_rom11_get_data_sat(
                    delta + phy->slot_gain[k], 30, -127);

    if (phy->gain_forced)
        return;
    txrx_force_enter();
    cedar_tx_gain_mem_write(phy, pa_code, bb_gain);
    cedar_hal_reg_write(CEDAR_REG_DGAIN_LO, pack_gains(&dg[0]));
    cedar_hal_reg_write(CEDAR_REG_DGAIN_HI, pack_gains(&dg[4]));
    txrx_force_leave();
}

/* ------------------------------------------------------------------ */
/* Section 3: per-channel digital gain                                 */
/* ------------------------------------------------------------------ */

/* Step 2: G[k] = -interp(A[.][k], channel). */
static void level_gains(const struct cedar_phy *phy, int8_t channel,
                        int8_t g[CEDAR_NUM_LEVELS])
{
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++) {
        int8_t column[4];

        for (unsigned j = 0; j < 4; j++)
            column[j] = phy->cal.tx_atten[j][k];
        g[k] = (int8_t)(uint8_t)(0u - (unsigned)
                   cedar_rom90_chan_interp(column, (uint8_t)channel));
    }
}

int cedar_tx_digital_gain(struct cedar_phy *phy, int8_t channel)
{
    uint8_t t[CEDAR_NUM_LEVELS];
    int8_t g[CEDAR_NUM_LEVELS];
    unsigned lvl16;

    target_per_level(phy, t);
    level_gains(phy, channel, g);
    for (unsigned k = 0; k < CEDAR_NUM_LEVELS; k++)
        phy->slot_gain[k] = g[k];

    level_per_class(phy);

    phy->slot_gain[SLOT_HT_LOW] = phy->slot_gain[LOWEST_LEVEL];
    /* SPEC-GAP: spec/tx_power.md section 3 step 4 reads GT[IDX[16]];
     * GT has eight entries and IDX[16] comes from an init-data byte
     * with no stated bound.  An index above 7 reads GT[7] here. */
    lvl16 = phy->class_level[CLASS16];
    if (lvl16 > SLOT_CLASS16)
        lvl16 = SLOT_CLASS16;
    phy->slot_gain[SLOT_CLASS16] =
        (int8_t)(uint8_t)((unsigned)phy->slot_gain[lvl16] + 6u);

    for (unsigned i = 0; i < CEDAR_NUM_CLASSES; i++)
        phy->class_power[i] = level_power(t, phy->class_level[i]);

    if (phy->board.limit_mode == 2 || phy->board.limit_mode == 3)
        apply_limits(phy, channel, t, g);

    cedar_tx_slot_select_normal(phy);
    apply_gain_table(phy);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Section 5: set the maximum TX power                                 */
/* ------------------------------------------------------------------ */

/* Step 3: Pmax is below the lowest level; back off with the PA. */
static uint16_t pa_backoff(struct cedar_phy *phy, int lowest)
{
    static const struct {
        int     below;      /* row applies when diff < below */
        uint8_t pa_nibble;
        uint8_t reduction;
    } rows[] = {
        { 9, 14, 8 }, { 19, 10, 18 }, { 25, 7, 24 }, { 33, 6, 32 },
        { 45, 5, 44 }, { 57, 2, 56 }, { 69, 1, 68 },
    };
    int diff = lowest - phy->max_power;
    unsigned pa_nibble = 0, reduction = 92;

    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        if (diff < rows[i].below) {
            pa_nibble = rows[i].pa_nibble;
            reduction = rows[i].reduction;
            break;
        }
    }
    phy->tracking_disabled = true;
    phy->floor_level = LOWEST_LEVEL;
    phy->effective_max_power = (int8_t)(uint8_t)((unsigned)lowest
                                                 - reduction);
    return (uint16_t)((phy->cal.cal_pa_code & 0xf0u) | pa_nibble);
}

/* Step 4: the highest level whose target does not exceed Pmax. */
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
    phy->tracking_disabled = false;
    phy->floor_level = (uint8_t)level;
    phy->effective_max_power = (int8_t)t[level];
    return (uint16_t)((phy->cal.cal_pa_code & 0xffu) | 0x0fu);
}

void cedar_set_max_tx_power(struct cedar_phy *phy, int8_t power)
{
    uint8_t t[CEDAR_NUM_LEVELS];
    uint16_t pa_code;

    phy->max_power = power;
    target_per_level(phy, t);

    /* SPEC-GAP: spec/tx_power.md section 5 compares Pmax (int8_t)
     * with T[] without stating the signedness of T.  T is taken as
     * unsigned 8-bit, the element type of ROM-table entry 99's output
     * and of TP[] in spec/state.md. */
    if (phy->max_power < t[LOWEST_LEVEL])
        pa_code = pa_backoff(phy, t[LOWEST_LEVEL]);
    else
        pa_code = pick_floor_level(phy, t);

    phy->cur_pa_code = pa_code;
    cedar_tx_gain_mem_write(phy, pa_code, phy->cur_bb_gain);
    (void)cedar_tx_digital_gain(phy, phy->cal.channel);
    phy->limit_changed = true;
}
