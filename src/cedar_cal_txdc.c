/*
 * TX DC calibration, Wi-Fi and Bluetooth.
 *
 * A DC offset in the I or Q path of the transmit baseband leaves the
 * antenna as carrier leakage.  Four 9-bit correction words null it,
 * two per arm at two points of the chain; 0x100 is no correction.  A
 * pair of comparators, one per arm, tells on which side of zero the
 * offset is, and each word is found by walking towards the point where
 * its comparator flips.  No test tone is on.
 *
 * The offsets depend on the baseband gain setting, so the search runs
 * once per setting: five for Wi-Fi, three for Bluetooth.  The gain
 * memory writers later copy the row of the gain in use into every
 * entry.
 *
 * spec/cal_tx_dc_iq.md sections 1 to 4.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Control and result register of the DC comparators.  Bit 0 is up for
 * the whole measurement, bit 1 goes 0 then 1 to start one comparison,
 * bit 24 says it is finished; the other control bits are fixed and
 * look like settling and averaging times.  Bit 31 answers for the
 * words of bus 2, bit 30 for those of bus 3: set means "lower the
 * word". */
#define REG_DC_COMPARE        (CEDAR_BASE_SEQ + 0x04cu)
#define DC_COMPARE_KEPT       0xff000000u
#define DC_COMPARE_IDLE       0x00113cf0u
#define DC_COMPARE_ARMED      0x00113cf1u
#define DC_COMPARE_START      0x00113cf3u
#define DC_COMPARE_DONE       (1u << 24)
#define DC_COMPARE_HIGH_A     (1u << 31)
#define DC_COMPARE_HIGH_B     (1u << 30)

#define DC_BUS_A              2u    /* perhaps the I arm */
#define DC_BUS_B              3u    /* and the Q arm */
#define DC_WORD_NEUTRAL       0x100
#define DC_WORD_MAX           511
#define DC_FIRST_STEP         124
#define DC_PASSES             12
#define DC_AVERAGED_FROM      8     /* the last four passes */
#define DC_SETTLE_US          2

/* Parallel bus words (bus, word). */
#define PBUS_ENABLES_2        1, 1
#define PBUS_BB_GAIN          1, 2
#define PBUS_BT_PATH          2u    /* in the second enable word: set by
                                       everything Bluetooth, most likely
                                       its transmit filter or path */

/*
 * The five baseband gain settings the transmitter uses, by index: the
 * inverse of cedar_rom67_txbbgain_to_index().  They are 2 dB apart,
 * 4 to 12 dB.
 *
 * Section 1.1.
 */
uint16_t cedar_rom68_index_to_txbbgain(uint8_t index)
{
    static const uint16_t gain[4] = { 0x20, 0xa0, 0x120, 0x30 };

    if (index >= 1 && index <= 4)
        return gain[index - 1];
    return 0x100;
}

static void dc_compare_control(uint32_t control)
{
    uint32_t v = cedar_hal_reg_read(REG_DC_COMPARE);

    cedar_hal_reg_write(REG_DC_COMPARE, (v & DC_COMPARE_KEPT) | control);
}

static int dc_step(int word, int step, bool high)
{
    if (high) {
        word -= step;
        return word < 0 ? 0 : word;
    }
    word += step;
    return word > DC_WORD_MAX ? DC_WORD_MAX : word;
}

/*
 * Find the four DC correction words at the baseband gain that is
 * forced now.  The caller has put the bus in forced mode and powered
 * the transmit chain.
 *
 * out[0..3]: the words in the order the bus takes them, (2, 1),
 * (3, 1), (2, 2), (3, 2).  The pair of index 1 is searched with the
 * pair of index 2 neutral, then the second pair with the first in
 * place.
 *
 * Each search starts in the middle and moves by a shrinking step in
 * the direction its comparator asks for; every step is a little more
 * than half the one before, so that one wrong answer can still be
 * made good.  The steps reach both ends of the range.  The last four
 * values, one code apart, are averaged: with a quiet comparator they
 * alternate around the flip point.
 *
 * Nothing is tested for failure: a comparator stuck one way gives 0
 * or 511.  The wait for a comparison has no time limit, as in the
 * reference.
 *
 * Section 2.
 */
void cedar_rom70_txdc_cal_v70(uint16_t *out)
{
    cedar_rom46_pbus_force_test(DC_BUS_A, 2, DC_WORD_NEUTRAL);
    cedar_rom46_pbus_force_test(DC_BUS_B, 2, DC_WORD_NEUTRAL);

    for (uint8_t n = 1; n <= 2; n++) {
        int a = DC_WORD_NEUTRAL, b = DC_WORD_NEUTRAL;
        int step = DC_FIRST_STEP;
        int sum_a = 0, sum_b = 0;

        for (unsigned it = 0; it < DC_PASSES; it++) {
            uint32_t r1, r2;

            cedar_rom46_pbus_force_test(DC_BUS_B, n, (uint16_t)b);
            cedar_rom46_pbus_force_test(DC_BUS_A, n, (uint16_t)a);
            cedar_hal_delay_us(DC_SETTLE_US);
            dc_compare_control(DC_COMPARE_ARMED);
            dc_compare_control(DC_COMPARE_START);
            while (!(cedar_hal_reg_read(REG_DC_COMPARE) & DC_COMPARE_DONE))
                ;
            r1 = cedar_hal_reg_read(REG_DC_COMPARE);
            r2 = cedar_hal_reg_read(REG_DC_COMPARE);
            a = dc_step(a, step, (r1 & DC_COMPARE_HIGH_A) != 0);
            b = dc_step(b, step, (r2 & DC_COMPARE_HIGH_B) != 0);
            step = step == 2 ? 1 : (step >> 1) + 1;
            if (it >= DC_AVERAGED_FROM) {
                sum_a += a;
                sum_b += b;
            }
        }
        a = (sum_a + 2) >> 2;
        b = (sum_b + 2) >> 2;
        cedar_rom46_pbus_force_test(DC_BUS_B, n, (uint16_t)b);
        cedar_rom46_pbus_force_test(DC_BUS_A, n, (uint16_t)a);
        out[2 * n - 2] = (uint16_t)a;
        out[2 * n - 1] = (uint16_t)b;
    }

    dc_compare_control(DC_COMPARE_IDLE);
}

/*
 * Step B3 of init: the Wi-Fi TX DC table, one row per baseband gain
 * index.  The caller tests and sets flag bit 19.
 *
 * The ROM has the driver: it powers the chain with the analogue gain
 * in use, runs the search above (through the function table) at each
 * of the five gains and hands the bus back to the gain memory.  It
 * does not touch the sample clocks, the tone or the detector.
 *
 * Section 3.
 */
void cedar_tx_dc_calibrate(struct cedar_phy *phy)
{
    cedar_hal_rom69_txdc_cal_init(&phy->cal.tx_dc[0][0], phy->cur_pa_code,
                                  phy->cur_bb_gain, false);
}

/*
 * The Bluetooth TX DC table: three rows, for baseband gains of 0, 6
 * and 12 dB; sets flag bit 12.  The caller tests the flag.
 *
 * The same search as for Wi-Fi with the Bluetooth path selected, and
 * a driver of its own because the gains differ.  The chain is powered
 * with the Wi-Fi analogue gain pair.
 *
 * Section 4.
 */
void cedar_bt_tx_dc_calibrate(struct cedar_phy *phy)
{
    static const uint16_t gain[3] = { 0, 0x20, 0x30 };
    uint16_t r;

    cedar_rom48_pbus_debugmode();
    cedar_rom54_pbus_xpd_tx_on(phy->cur_pa_code, phy->cur_bb_gain);
    r = cedar_hal_rom47_pbus_rd(PBUS_ENABLES_2);
    cedar_rom46_pbus_force_test(PBUS_ENABLES_2, (uint16_t)(r | PBUS_BT_PATH));
    for (unsigned i = 0; i < 3; i++) {
        uint16_t words[4];

        cedar_rom46_pbus_force_test(PBUS_BB_GAIN, gain[i]);
        cedar_rom70_txdc_cal_v70(words);
        for (unsigned k = 0; k < 4; k++)
            phy->cal.bt_tx_dc[i][k] = words[k];
    }
    cedar_hal_rom52_pbus_xpd_rx_on(0);
    cedar_hal_rom49_pbus_workmode();
    phy->cal.done_flags |= CEDAR_CAL_FLAG_BT_TX_DC;
}
