/*
 * Gain memory: one entry (ROM-table entry 13), the TX analogue gain
 * entries (spec/tx_power.md section 8) and the per-channel rewrite of
 * the top RX entries (spec/rx_gain.md).
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define TX_GAIN_FIRST_ADDR 110u
#define TX_GAIN_LAST_ADDR  117u

/* spec/tx_power.md section 8, "One gain memory entry".
 * ROM-table entry 13, void (uint32_t, uint32_t, uint8_t). */
void cedar_rom13_write_gain_mem(uint32_t word_a, uint32_t word_b,
                                uint8_t addr)
{
    uint32_t base = (uint32_t)addr << 8;

    cedar_hal_reg_write(CEDAR_REG_MD, word_b);
    cedar_reg_set_field(CEDAR_REG_MC, 17, 0, base + 0x100f0u);
    cedar_hal_reg_write(CEDAR_REG_MD, word_a);
    cedar_reg_set_field(CEDAR_REG_MC, 17, 0, base + 0x1000fu);
    cedar_reg_set_field(CEDAR_REG_MC, 17, 16, 0);
}

/* spec/tx_power.md section 8 step 2.
 * ROM-table entry 67, uint8_t (uint16_t). */
uint8_t cedar_rom67_txbbgain_to_index(uint16_t bb_gain)
{
    switch (bb_gain) {
    case 0x20:  return 1;
    case 0xa0:  return 2;
    case 0x120: return 3;
    case 0x30:  return 4;
    default:    return 0;
    }
}

/* spec/tx_power.md section 8: analogue gain memory */
void cedar_tx_gain_mem_write(struct cedar_phy *phy, uint16_t pa_code,
                             uint16_t bb_gain)
{
    const uint16_t *w;
    uint32_t iq, a, b;
    uint8_t g;

    cedar_reg_set_field(CEDAR_REG_GAIN_CTL, 25, 18, 110);

    g = cedar_rom67_txbbgain_to_index(bb_gain);
    w = phy->cal.tx_dc[g];
    iq = g < 4 ? phy->cal.tx_iq[0] : phy->cal.tx_iq[1];

    /* Deliberate, "reproduce as observed": 32-bit, fields are not
     * masked and overlapping bits OR together. */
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

/* spec/rx_gain.md "Rewrite on channel change", steps 1..8 for one
 * entry n; e = n - first. */
static void rewrite_rx_entry(const struct cedar_phy *phy, unsigned n,
                             unsigned e, uint32_t chan_dc)
{
    static const uint8_t stage_code[5] = { 0, 1, 5, 13, 29 };
    unsigned q = e / 6u, r = e % 6u;
    uint32_t code, hi, lo, bb, bh, bl, iq, a, b;
    unsigned c;

    /* SPEC-GAP: spec/rx_gain.md step 2 gives K for q = 0..4 only; q
     * reaches 5 or more when n_bb is 28 or more.  The last element is
     * reused so that the table is not overrun. */
    code = ((stage_code[q > 4 ? 4 : q] * 8u + r) & 0xffu)
           | ((uint32_t)phy->rx_top_rf_gain << 8);
    hi = chan_dc >> 16;
    lo = chan_dc & 0xffffu;
    bb = phy->bb_dc[q < 3 ? q : 3];
    bh = bb >> 16;
    bl = bb & 0xffffu;
    c = count_bits((code >> 3) & 0x1fu);
    iq = phy->cal.rx_iq[c < 3 ? c : 3] & 0x7ffu;

    a = (code << 17) + (hi << 8) + (bh >> 1);
    b = (lo << 22) + (bh << 31) + (bl << 13) + (iq << 2);
    cedar_rom13_write_gain_mem(a, b, (uint8_t)n);
}

/* spec/rx_gain.md "Rewrite on channel change" */
void cedar_rx_gain_rewrite_top(struct cedar_phy *phy)
{
    uint8_t n_total = (uint8_t)(phy->cal.rx_gain_max + 1u);
    uint8_t first = (uint8_t)(n_total - phy->rx_bb_entries - 2u);
    int channel = phy->cal.channel;
    uint32_t chan_dc;

    /* SPEC-GAP: spec/rx_gain.md defines CH[1..14] only (entries 20..33
     * of the RF DC table, spec/state.md); the word used for a current
     * channel outside 1..14 is not specified.  Zero is used. */
    chan_dc = (channel >= 1 && channel <= 14) ? phy->rf_dc[19 + channel] : 0;

    for (unsigned n = first; n < n_total; n++)
        rewrite_rx_entry(phy, n, n - first, chan_dc);
}
