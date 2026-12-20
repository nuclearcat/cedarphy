/*
 * RX gain tables at init.
 *
 * The receiver's AGC does not set gains directly: it walks an index
 * through a table in the gain memory, and each entry holds a complete
 * setting, RF gain and baseband gain, together with the DC and I/Q
 * corrections that belong to it.  There are two tables, one for Wi-Fi
 * at entries 0.. and one for Bluetooth at entries 128...
 *
 * The tables are built here in two steps.  First the list of gain
 * codes is generated so that the gain rises in equal steps along it:
 * the baseband gain is walked up until it has covered the distance to
 * the next RF gain setting, then the RF gain takes over and the
 * baseband starts again.  Then each code is packed with its
 * corrections and written to the memory.
 *
 * A gain code has the RF setting in its high byte, a baseband stage
 * code in bits [7:3] and a fine step in bits [2:0].  The stage codes
 * are thermometer-like (0, 1, 5, 13, 29), which is why the number of
 * set bits recovers the stage.
 *
 * spec/init_baseband.md section 6.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_hooks.h"
#include "cedar_reg.h"

#define FINE_STEPS_PER_STAGE 6u
#define NUM_STAGE_CODES      5u
/* What the generator reports when it fills all 127 entries.  Our best
 * guess is a marker value; the constant tables never get there. */
#define TABLE_FULL_RESULT    85u

/* Bluetooth entries follow the Wi-Fi ones in the gain memory. */
#define BT_TABLE_OFFSET      128u
/* Bluetooth entries carry the neutral value in both baseband DC
 * fields and no I/Q correction. */
#define BT_NEUTRAL_A         128u
#define BT_NEUTRAL_B         0x200000u

/* Where the per-setting and per-channel words sit in rf_dc[]. */
#define RF_DC_BT_FIRST       0u
#define RF_DC_WIFI_FIRST     9u
#define RF_DC_CHANNEL_FIRST  20u
#define RF_DC_WORDS          34u

/* The Bluetooth table always uses nine RF settings and starts its
 * last one a full baseband stage up. */
#define BT_NUM_RF            9u
#define BT_LPF_MAX           28u
#define BT_LAST_START        6u
/* Where a rerun of the set-up tunes to, as init does. */
#define RERUN_FREQ_MHZ       2437u

static const uint16_t stage_code[NUM_STAGE_CODES] = { 0, 1, 5, 13, 29 };

/* RF gain settings, lowest first. */
static const uint8_t wifi_rf[12] = {
    0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x48, 0x50, 0x54, 0x58, 0x5c
};
static const uint8_t bt_rf[9] = {
    0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x50, 0x54
};
/* Table entries spent at each RF setting before the next one takes
 * over: most likely the gain difference to the next setting, in fine
 * steps.  0 leaves a setting out. */
static const int8_t wifi_step[12] = { 5, 9, 6, 5, 3, 6, 5, 4, 6, 4, 5, 0 };
static const int8_t bt_step[12] = { 5, 9, 6, 5, 3, 6, 9, 12, 0, 0, 0, 0 };

static unsigned popcount(uint32_t v)
{
    unsigned n = 0;

    for (; v; v >>= 1)
        n += v & 1u;
    return n;
}

/* The stage code for a fine-step count.  Counts of 30 and more are
 * outside the value range (the reference reads past its table there);
 * they give 0 here. */
static uint32_t stage_code_of(uint8_t g)
{
    unsigned stage = g / FINE_STEPS_PER_STAGE;

    return stage < NUM_STAGE_CODES ? stage_code[stage] : 0;
}

/*
 * Generate one table of gain codes.
 *
 * Every RF setting but the last gets baseband steps 0 .. step - 1; the
 * last one gets last_start .. lpf_max + 1.  Returns the index of the
 * last code.  codes must have room for CEDAR_RX_CODES_MAX entries.
 *
 * Section 6.3.
 */
static uint8_t generate_codes(uint16_t *codes, uint8_t lpf_max,
                              const uint8_t *rf, const int8_t *step,
                              uint8_t n_rf, uint8_t last_start)
{
    int last = (int)n_rf - 1;
    int s = 0;
    uint8_t g = 0;
    unsigned i = 0;

    for (;;) {
        if ((int)g == step[s] && s < last) {
            s++;
            while (step[s] == 0 && s < last)
                s++;
            g = s < last ? 0 : last_start;
        }
        codes[i] = (uint16_t)((stage_code_of(g) << 3)
                              + g % FINE_STEPS_PER_STAGE
                              + ((uint32_t)rf[s] << 8));
        if (g > lpf_max)
            return (uint8_t)i;
        g++;
        i++;
        if (i == CEDAR_RX_CODES_MAX)
            return TABLE_FULL_RESULT;
    }
}

/* A word of a correction table.  An index beyond the table is outside
 * the value range (the reference reads whatever lies there); it gives
 * 0 here. */
static uint32_t dc_word(const uint32_t *table, unsigned len, unsigned idx)
{
    return idx < len ? table[idx] : 0;
}

/*
 * Write one table to the gain memory.
 *
 * The RF DC correction of an entry belongs to its RF setting; the
 * list of settings is followed alongside the codes.  For Wi-Fi the top
 * entries, the ones a channel change rewrites, take the word of the
 * current channel instead.  The baseband DC correction goes by
 * baseband stage, the I/Q correction by the number of stages in use.
 *
 * rf_dc_first: index in rf_dc[] of the word for the first RF setting.
 *
 * Section 6.4, the form used at init.  The per-channel form is
 * cedar_rx_gain_rewrite_top().
 */
static void write_table(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                        unsigned n_rf_list, unsigned rf_dc_first,
                        uint8_t n_total, const uint16_t *codes)
{
    uint8_t first = (uint8_t)(n_total - phy->rx_bb_entries - 2u);
    uint8_t j = 0;

    for (uint8_t n = 0; n < n_total; n++) {
        uint32_t code = codes[n];
        uint8_t e = (uint8_t)(FINE_STEPS_PER_STAGE
                              * popcount((code >> 3) & 0x3fu)
                              + (code & 7u));
        uint32_t w, hi, lo, ta, tb, iq;

        if (n < first || bt) {
            uint32_t listed = j < n_rf_list ? rf[j] : 0u;

            if ((code & 0xff00u) != listed << 8)
                j++;
            w = dc_word(phy->rf_dc + rf_dc_first,
                        RF_DC_WORDS - rf_dc_first, j);
        } else {
            unsigned ch = (uint16_t)(phy->cal.channel - 1);

            w = dc_word(phy->rf_dc + RF_DC_CHANNEL_FIRST,
                        RF_DC_WORDS - RF_DC_CHANNEL_FIRST, ch);
        }
        hi = w >> 16;
        lo = w & 0xffffu;

        if (bt) {
            ta = BT_NEUTRAL_A;
            tb = BT_NEUTRAL_B;
            iq = 0;
        } else {
            unsigned stage = e / FINE_STEPS_PER_STAGE;
            uint32_t b = phy->bb_dc[stage < 3 ? stage : 3];
            uint32_t bh = b >> 16;
            uint32_t bl = b & 0xffffu;
            unsigned cn = popcount((code >> 3) & 0x1fu);

            if (cn > 3)
                cn = 3;
            ta = bh >> 1;
            tb = (bh << 31) + (bl << 13);
            iq = ((uint32_t)phy->cal.rx_iq[cn] & 0x7ffu) << 2;
        }

        cedar_rom13_write_gain_mem((code << 17) + (hi << 8) + ta,
                                   (lo << 22) + tb + iq,
                                   (uint8_t)(n + (bt ? BT_TABLE_OFFSET : 0u)));
    }
}

/*
 * Build both RX gain tables and tell the AGC how long they are.
 *
 * freq_mhz: frequency to tune to first (2437 at init).
 * drop: how many of the twelve Wi-Fi RF settings to leave unused at
 * the top, 0..11 (3 at init: nine settings, the top one 0x50).
 *
 * Each part is guarded by its flag: the tables are generated when
 * flag bit 9 is clear, the RX DC calibrations run when bits 8 and 17
 * are clear, the gain memory is written when bit 5 is clear.  Bits 9
 * and 5 are cleared together at every boot, so a table is always
 * generated before it is written.
 *
 * Section 6.2.
 */
void cedar_rx_gain_init(struct cedar_phy *phy, uint16_t freq_mhz,
                        uint8_t drop)
{
    uint8_t n_rf = (uint8_t)(12u - drop);

    phy->rx_bb_entries = drop < 3 ? 22 : 28;
    phy->rx_top_rf_gain = wifi_rf[n_rf - 1];

    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_RX_TABLES)) {
        /* Tune, and calibrate the VCO, for the frequency the tables
         * and the RX calibrations are made at. */
        cedar_hal_rom63_set_rf_freq_offset(phy->board.xtal_sel, freq_mhz, 0);
        phy->cal.rx_gain_max_bt =
            generate_codes(phy->rx_codes_bt, BT_LPF_MAX, bt_rf, bt_step,
                           BT_NUM_RF, BT_LAST_START);
        phy->cal.rx_gain_max =
            generate_codes(phy->rx_codes_wifi, phy->rx_bb_entries, wifi_rf,
                           wifi_step, n_rf, 0);
        phy->cal.done_flags |= CEDAR_CAL_FLAG_RX_TABLES;
    }

    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_BT_RX_DC)) {
        cedar_cal_run_rx_dc(phy, true, bt_rf,
                            (uint8_t)(phy->cal.rx_gain_max_bt + 1u),
                            phy->rx_codes_bt, BT_NUM_RF);
        phy->cal.done_flags |= CEDAR_CAL_FLAG_BT_RX_DC;
    }
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_RX_DC)) {
        cedar_cal_run_rx_dc(phy, false, wifi_rf,
                            (uint8_t)(phy->cal.rx_gain_max + 1u),
                            phy->rx_codes_wifi, n_rf);
        phy->cal.done_flags |= CEDAR_CAL_FLAG_RX_DC;
    }

    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_RX_GAIN_MEM)) {
        write_table(phy, true, bt_rf, sizeof(bt_rf), RF_DC_BT_FIRST,
                    (uint8_t)(phy->cal.rx_gain_max_bt + 1u),
                    phy->rx_codes_bt);
        write_table(phy, false, wifi_rf, sizeof(wifi_rf), RF_DC_WIFI_FIRST,
                    (uint8_t)(phy->cal.rx_gain_max + 1u),
                    phy->rx_codes_wifi);
        phy->cal.done_flags |= CEDAR_CAL_FLAG_RX_GAIN_MEM;
    }

    cedar_reg_set_field(CEDAR_REG_RX_OFFSET_OFDM, CEDAR_RX_GAIN_MAX_WIFI,
                        phy->cal.rx_gain_max & 0x7fu);
    cedar_reg_set_field(CEDAR_REG_RX_GAIN_BT, CEDAR_RX_GAIN_MAX_BT,
                        phy->cal.rx_gain_max_bt & 0x7fu);
    /* Both I/Q corrections on, and each taken from the gain memory
     * entry in use.  The RX DC calibration had switched the RX one
     * off for its measurements. */
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_ENABLE, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_TXIQ_FROM_GAIN_MEM, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_RXIQ_ENABLE, 1);
    cedar_reg_set_field(CEDAR_REG_FE2_DC, CEDAR_RXIQ_FROM_GAIN_MEM, 1);
}

/*
 * Build the RX gain tables again with another number of top RF gain
 * settings left out (0..11): the tables are generated, the Wi-Fi RX DC
 * calibration runs and the gain memory is written anew.  The RX I/Q
 * step keeps its own flag and does not run again; the Bluetooth RX DC
 * calibration runs only if it never ran.
 *
 * No critical section, no receiver gating, and the synthesiser stays
 * at 2437 MHz: all left to the caller.  A facility of RF test
 * firmware as far as we can tell, not something for a running link.
 *
 * spec/cal_bt_tx.md section 3.1.
 */
void cedar_rx_gain_rerun(struct cedar_phy *phy, uint8_t drop)
{
    phy->cal.done_flags &= ~(CEDAR_CAL_FLAG_RX_GAIN_MEM
                             | CEDAR_CAL_FLAG_RX_TABLES
                             | CEDAR_CAL_FLAG_RX_DC);
    cedar_rx_gain_init(phy, RERUN_FREQ_MHZ, drop);
}

/*
 * rx_gain_level: non-zero is what init does (RF gain up to 0x50, 28
 * baseband steps on top), zero the full RF gain range (up to 0x5c, 22
 * steps).  Perhaps a choice between tolerating strong off-channel
 * signals and the best sensitivity.
 *
 * spec/cal_bt_tx.md section 3.2.
 */
void cedar_rx_gain_level(struct cedar_phy *phy, bool level)
{
    cedar_rx_gain_rerun(phy, level ? 3 : 0);
}
