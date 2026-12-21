/*
 * The gain memory: analogue settings for every receive and transmit
 * gain step.
 *
 * The analogue blocks' gain controls are not written by software one
 * by one.  The hardware holds a table, the gain memory, and applies
 * entry n to the analogue blocks' control lines (the "parallel bus" of
 * the ROM's rom_pbus_ names) whenever gain n is wanted.  The receiver's
 * AGC, for instance, computes no analogue settings at all: it moves an
 * index up and down this table.  Each entry is 64 bits and carries the
 * gain code together with the DC-offset and I/Q corrections that
 * belong to that gain.
 *
 * Layout of the table, as far as it is understood:
 *   0 upward     Wi-Fi receive gain steps, higher index = more gain
 *   110..117     transmit analogue gain, apparently one entry per TX
 *                gain slot
 *   128 upward   Bluetooth receive gain steps
 *
 * Two things are done here on a channel change.  The transmit entries
 * are rewritten whenever the analogue TX gain changes.  And the top
 * receive entries are rewritten on every channel change: they all use
 * the highest RF gain, where the RF stage's DC offset appears to
 * depend on the LO frequency, so its correction is kept per channel.
 *
 * spec/tx_power.md section 8 and spec/rx_gain.md.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Where the transmit entries live. */
#define TX_GAIN_FIRST_ADDR  110u
#define TX_GAIN_LAST_ADDR   117u

/* TX baseband amplifier gain codes: 9-bit control words.  The index is
 * only used to pick the row of DC corrections calibrated for that
 * gain. */
#define TX_BB_GAIN_CODE_1   0x20
#define TX_BB_GAIN_CODE_2   0xa0
#define TX_BB_GAIN_CODE_3   0x120   /* the one Wi-Fi operates at */
#define TX_BB_GAIN_CODE_4   0x30
#define TX_IQ_SPLIT_INDEX   4       /* index 4 has its own I/Q word */

/* Receive gain code: [2:0] fine step 0..5, [7:3] baseband stage code,
 * [15:8] RF gain setting. */
#define RX_FINE_STEPS       6u      /* fine steps per baseband stage; our
                                       best guess is 1 dB each */
#define RX_STAGE_SHIFT      3
#define RX_STAGE_MASK       0x1fu
#define RX_RF_GAIN_SHIFT    8
#define RX_MAX_DC_STAGE     3u      /* baseband DC words exist for stage
                                       counts 0..3 */
#define RX_IQ_MASK          0x7ffu  /* 11-bit I/Q correction */
/* Per-channel RF DC words follow the per-RF-gain ones in the table:
 * channel n is entry 19 + n. */
#define RF_DC_CHAN_BASE     19

/*
 * Write one 64-bit gain memory entry.
 *
 * The entry goes in as two halves through one data register: first the
 * half carrying word_b, then the half carrying word_a, each latched by
 * a command that combines the entry address, a byte-lane mask selecting
 * the half, and the write strobe.  The strobe bits are cleared at the
 * end.  (The roles of the command fields are inferred from this very
 * sequence.)
 *
 * spec/tx_power.md section 8, "One gain memory entry".  ROM-table
 * entry 13 (rom_write_gain_mem), void (uint32_t, uint32_t, uint8_t).
 */
CEDAR_RAM_ALWAYS
void cedar_rom13_write_gain_mem(uint32_t word_a, uint32_t word_b,
                                uint8_t addr)
{
    uint32_t base = (uint32_t)addr << CEDAR_GAIN_MEM_ADDR_SHIFT;

    cedar_hal_reg_write(CEDAR_REG_GAIN_MEM_DATA, word_b);
    cedar_reg_set_field(CEDAR_REG_GAIN_MEM_CTRL, CEDAR_GAIN_MEM_CMD,
                        base + CEDAR_GAIN_MEM_WRITE_B);
    cedar_hal_reg_write(CEDAR_REG_GAIN_MEM_DATA, word_a);
    cedar_reg_set_field(CEDAR_REG_GAIN_MEM_CTRL, CEDAR_GAIN_MEM_CMD,
                        base + CEDAR_GAIN_MEM_WRITE_A);
    cedar_reg_set_field(CEDAR_REG_GAIN_MEM_CTRL, CEDAR_GAIN_MEM_STROBES, 0);
}

/*
 * Index 0..4 of a TX baseband gain code; any unknown code gives 0.
 *
 * spec/tx_power.md section 8 step 2.  ROM-table entry 67
 * (rom_txbbgain_to_index), uint8_t (uint16_t).
 */
CEDAR_RAM_ALWAYS
uint8_t cedar_rom67_txbbgain_to_index(uint16_t bb_gain)
{
    switch (bb_gain) {
    case TX_BB_GAIN_CODE_1: return 1;
    case TX_BB_GAIN_CODE_2: return 2;
    case TX_BB_GAIN_CODE_3: return 3;
    case TX_BB_GAIN_CODE_4: return 4;
    default:                return 0;
    }
}

/*
 * Program the transmit analogue gain: PA code and baseband gain,
 * together with the carrier-leak (DC) and I/Q corrections calibrated
 * for that baseband gain.
 *
 * All eight transmit entries get the same contents.  The hardware
 * could apparently use a different analogue setting per gain slot; the
 * slots are told apart by their digital gain only.
 *
 * Seen as one 64-bit entry (word b low, word a high) the packing is:
 *   [8:0]    baseband gain code, rotated left by 3
 *   [16:10]  PA code
 *   [25:17]  TX DC word 3     [34:26]  TX DC word 2
 *   [43:35]  TX DC word 1     [52:44]  TX DC word 0
 *   [63:53]  TX I/Q word
 * four 9-bit DC corrections (most likely I and Q offsets at two points
 * of the chain) and an 11-bit I/Q correction.
 *
 * spec/tx_power.md section 8.
 */
CEDAR_RAM_ALWAYS
void cedar_tx_gain_mem_write(struct cedar_phy *phy, uint16_t pa_code,
                             uint16_t bb_gain)
{
    const uint16_t *w;
    uint32_t iq, a, b;
    uint8_t g;

    /* Tell the hardware where the TX entries start. */
    cedar_reg_set_field(CEDAR_REG_TX_GAIN_BASE, CEDAR_TX_GAIN_BASE_ADDR,
                        TX_GAIN_FIRST_ADDR);

    g = cedar_rom67_txbbgain_to_index(bb_gain);
    w = phy->cal.tx_dc[g];
    iq = g < TX_IQ_SPLIT_INDEX ? phy->cal.tx_iq[0] : phy->cal.tx_iq[1];

    /* Deliberate oddity, reproduced from the reference: nothing is
     * masked to its field width, so an out-of-range value would spill
     * into its neighbour and the bits would OR together.  The field
     * widths add up to exactly 64 and in-range values never collide. */
    a = ((uint32_t)w[0] << 12) | ((uint32_t)w[1] << 3)
        | ((uint32_t)w[2] >> 6) | (iq << 21);
    b = ((uint32_t)w[3] << 17) | ((uint32_t)w[2] << 26)
        | ((uint32_t)pa_code << 10)
        | (((uint32_t)bb_gain >> 6) & 0xffu)
        | (((uint32_t)bb_gain & 0x3fu) << 3);

    for (unsigned addr = TX_GAIN_FIRST_ADDR; addr <= TX_GAIN_LAST_ADDR;
         addr++)
        cedar_rom13_write_gain_mem(a, b, (uint8_t)addr);
}

/* Number of set bits in v. */
static unsigned count_bits(unsigned v)
{
    unsigned n = 0;

    for (; v; v >>= 1)
        n += v & 1u;
    return n;
}

/*
 * Rebuild one of the top receive entries.
 *
 * n: table index; e: its position among the top entries, 0 for the
 * first; chan_dc: the RF DC word of the current channel.
 *
 * The top entries step through the baseband gain only: RX_FINE_STEPS
 * fine steps per stage, then one more stage.  Seen as one 64-bit entry
 * the packing is:
 *   [12:2]   I/Q correction, 11 bits
 *   [21:13]  baseband DC, low half      [30:22]  RF DC, low half
 *   [39:31]  baseband DC, high half     [48:40]  RF DC, high half
 *   [63:49]  gain code, low 15 bits (the top bit does not fit; it is 0
 *            for every RF gain in use)
 * A DC word holds two 9-bit corrections, most likely the I and the Q
 * one; which half is which is not established.
 *
 * spec/rx_gain.md "Rewrite on channel change", steps 1..8.
 */
static void rewrite_rx_entry(const struct cedar_phy *phy, unsigned n,
                             unsigned e, uint32_t chan_dc)
{
    /* Baseband stage code by number of stages: binary 00000, 00001,
     * 00101, 01101, 11101.  Each step switches one more gain stage on,
     * which is why the number of set bits identifies the stage count
     * and with it the I/Q correction to use. */
    static const uint8_t stage_code[5] = { 0, 1, 5, 13, 29 };
    unsigned q = e / RX_FINE_STEPS, r = e % RX_FINE_STEPS;
    uint32_t code, hi, lo, bb, bh, bl, iq, a, b;
    unsigned c;

    /* q stays within 0..4 for n_bb in the range of spec/state.md
     * "Value ranges" (0..28); the clamp is only for memory safety. */
    code = ((stage_code[q > 4 ? 4 : q] * 8u + r) & 0xffu)
           | ((uint32_t)phy->rx_top_rf_gain << RX_RF_GAIN_SHIFT);
    hi = chan_dc >> 16;
    lo = chan_dc & 0xffffu;
    /* A fifth stage has no DC word of its own and reuses the last. */
    bb = phy->bb_dc[q < RX_MAX_DC_STAGE ? q : RX_MAX_DC_STAGE];
    bh = bb >> 16;
    bl = bb & 0xffffu;
    c = count_bits((code >> RX_STAGE_SHIFT) & RX_STAGE_MASK);
    iq = phy->cal.rx_iq[c < 3 ? c : 3] & RX_IQ_MASK;

    /* 32-bit sums that wrap, as in the reference. */
    a = (code << 17) + (hi << 8) + (bh >> 1);
    b = (lo << 22) + (bh << 31) + (bl << 13) + (iq << 2);
    cedar_rom13_write_gain_mem(a, b, (uint8_t)n);
}

/*
 * Rewrite the top of the Wi-Fi receive gain table for the current
 * channel.
 *
 * The top n_bb + 2 entries (24 by default: four baseband stages of six
 * fine steps) all use the highest RF gain and differ only in baseband
 * gain.  They are the ones whose RF DC correction is per channel;
 * entries below them carry a per-RF-gain correction that does not
 * change with the channel and are left alone.
 *
 * Not run when the PHY wakes from sleep: the gain memory keeps its
 * contents and the PHY wakes on the channel it slept on.
 *
 * spec/rx_gain.md "Rewrite on channel change".
 */
void cedar_rx_gain_rewrite_top(struct cedar_phy *phy)
{
    uint8_t n_total = (uint8_t)(phy->cal.rx_gain_max + 1u);
    /* Table index where the highest RF gain begins. */
    uint8_t first = (uint8_t)(n_total - phy->rx_bb_entries - 2u);
    int channel = phy->cal.channel;
    uint32_t chan_dc;

    /* A current channel outside 1..14 is outside spec/state.md "Value
     * ranges"; zero is used only for memory safety. */
    chan_dc = (channel >= 1 && channel <= 14)
              ? phy->rf_dc[RF_DC_CHAN_BASE + channel] : 0;

    for (unsigned n = first; n < n_total; n++)
        rewrite_rx_entry(phy, n, n - first, chan_dc);
}
