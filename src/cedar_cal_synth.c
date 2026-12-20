/*
 * Synthesiser calibration.
 *
 * The VCO covers the band with a bank of switched capacitors, and for
 * every carrier frequency one setting of the bank lets the PLL lock
 * with its tuning voltage near the middle.  The synthesiser block can
 * search for that setting by itself.  This calibration asks it to, at
 * every 1 MHz step from 2400 to 2484 MHz, and stores what it found in
 * the frequency memory, one record per step, so that a later channel
 * change only replays a record instead of searching.
 *
 * A record also gets the divider bytes for its frequency and the
 * settings of the two receive-tank capacitors that go with the VCO
 * code, in the form Bluetooth reception uses (Wi-Fi recomputes its
 * own from the code).
 *
 * A firmware that never uses Bluetooth calibrates only the fourteen
 * Wi-Fi channel frequencies.  The other 71 records are then not
 * written at all and keep whatever the memory held.
 *
 * spec/cal_synth_rc.md sections 2 and 3.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define ALL_RECORDS         85u
#define WIFI_RECORDS        14u
#define FIRST_FREQ_MHZ      2400u
#define WIFI_FIRST_RECORD   12u     /* channel 1, 2412 MHz */
#define WIFI_RECORD_STEP    5u
#define WIFI_CH14_RECORD    84u     /* 2484 MHz */

/* Synthesiser block.  Register 0 bit 7 is most likely the enable of
 * the tracking comparator, switched off while the engine searches.
 * Register 2 bit 7 appears to mean "use the setting written here
 * instead of the engine's": cleared for the search, and set in every
 * stored record so that a channel change replays the stored value. */
#define SYNTH_REG_CTRL      0u
#define SYNTH_REG_CAP_START 1u      /* capacitor code in force until the
                                       search ends */
#define SYNTH_REG_SECOND    2u
#define SYNTH_REG_CAP       5u      /* capacitor code found */
#define SYNTH_REG_SECOND_LO 6u      /* [3:0]: a second result of the
                                       search, perhaps a bias code */
#define SYNTH_OVERRIDE_BIT  7u
#define SECOND_KEPT_BITS    0xf0u
#define SECOND_OVERRIDE     0x80u
/* A typical code for the bottom of the band, the starting point of the
 * first search.  Each later search starts from the code found one
 * step below. */
#define CAP_START_CODE      110u

/* Receive-tank capacitor registers of the RF receive block: bit 6 set,
 * the code in the low nibble. */
#define RXRF_REG_TANK_A     4u
#define RXRF_REG_TANK_B     7u
#define TANK_REG_BIT6       0x40u
#define TANK_CODE_MASK      0x0fu
#define TANK_HALF_RANGE     8u
/* Bluetooth uses the Wi-Fi code less 5, and never 0. */
#define BT_TANK_OFFSET      5
#define BT_TANK_MIN         1
#define BT_TANK_MAX         15

/* Registers copied into every record: one of the baseband PLL (the
 * one the clock code sets up for the crystal) and one of the block at
 * 0x68.  Nothing is known to use the copies; they look like a
 * fingerprint of the clock configuration. */
#define ADC_REG_COPIED      0u
#define BBPLL_REG_COPIED    5u

/* A code moved by half the range. */
static uint8_t tank_flip(uint8_t code)
{
    return (uint8_t)(code < TANK_HALF_RANGE ? code + TANK_HALF_RANGE
                                            : code - TANK_HALF_RANGE);
}

/*
 * Set the two receive-tank capacitors from the VCO capacitor code the
 * synthesiser currently reports.
 *
 * level: 0 and 1 use the codes as computed; 2 moves the second and 3
 * both by half their range, presumably to detune a stage on purpose.
 * The calibration only ever asks for level 0.
 *
 * Section 3.4.
 */
void cedar_synth_rx_cap_write(uint8_t level)
{
    uint8_t x = cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH,
                                        CEDAR_I2C_SYNTH_HOST,
                                        SYNTH_REG_CAP, 7, 0);
    uint8_t c1, c2;

    cedar_synth_rx_cap_codes(x, &c1, &c2);
    if (level == 2) {
        c2 = tank_flip(c2);
    } else if (level >= 3) {
        c1 = tank_flip(c1);
        c2 = tank_flip(c2);
    }
    cedar_hal_i2c_write(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST,
                        RXRF_REG_TANK_A, (uint8_t)(c1 | TANK_REG_BIT6));
    cedar_hal_i2c_write(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST,
                        RXRF_REG_TANK_B, (uint8_t)(c2 | TANK_REG_BIT6));
}

/*
 * A receive-tank register as Bluetooth wants it: the register as it
 * stands with its code lowered by 5, not below 1.
 *
 * Section 3.5.
 */
uint8_t cedar_synth_bt_rx_cap_byte(uint8_t reg)
{
    uint8_t v = cedar_hal_i2c_read(CEDAR_I2C_RXRF, CEDAR_I2C_RXRF_HOST, reg);
    int32_t k = cedar_hal_rom11_get_data_sat(
        (int32_t)(v & TANK_CODE_MASK) - BT_TANK_OFFSET,
        BT_TANK_MAX, BT_TANK_MIN);

    return (uint8_t)((v & (uint8_t)~TANK_CODE_MASK) | (uint8_t)k);
}

/*
 * Calibrate the VCO at one frequency.
 *
 * divider: receives the three divider bytes.  result: receives the
 * capacitor code found and the second setting.  A search that does
 * not finish in time goes unnoticed here, as in the reference: the
 * results are then whatever the registers read.
 *
 * The capacitor code register is read twice, once for the receive
 * tanks and once for the result.
 *
 * Section 3.3.
 */
void cedar_synth_calibrate_one(struct cedar_phy *phy, uint16_t freq_mhz,
                               int16_t offset, uint8_t *divider,
                               uint8_t *result)
{
    uint8_t v, q;

    cedar_rom56_rfpll_reset();
    cedar_rom60_rfpll_set_freq(freq_mhz, phy->board.xtal_sel, offset,
                               divider);
    cedar_hal_rom58_write_rfpll_sdm(divider);
    cedar_rom57_restart_cal();
    cedar_rom59_wait_rfpll_cal_end();
    cedar_synth_rx_cap_write(0);

    result[0] = cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH,
                                        CEDAR_I2C_SYNTH_HOST,
                                        SYNTH_REG_CAP, 7, 0);
    v = cedar_hal_i2c_read(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                           SYNTH_REG_SECOND);
    q = cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                                SYNTH_REG_SECOND_LO, 3, 0);
    result[1] = (uint8_t)((v & SECOND_KEPT_BITS) | q | SECOND_OVERRIDE);
}

/*
 * Calibrate every record and fill the frequency memory; sets flag
 * bit 4.  The caller tests the flag.
 *
 * Section 3.2.
 */
void cedar_synth_calibrate_all(struct cedar_phy *phy)
{
    unsigned n = phy->wifi_channels_only ? WIFI_RECORDS : ALL_RECORDS;
    uint8_t start = CAP_START_CODE;
    uint32_t top;
    uint8_t a, b;

    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_CTRL, SYNTH_OVERRIDE_BIT,
                             SYNTH_OVERRIDE_BIT, 0);
    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_SECOND, SYNTH_OVERRIDE_BIT,
                             SYNTH_OVERRIDE_BIT, 0);
    a = cedar_hal_i2c_read(CEDAR_I2C_ADC, CEDAR_I2C_ADC_HOST,
                           ADC_REG_COPIED);
    b = cedar_hal_i2c_read(CEDAR_I2C_BBPLL, CEDAR_I2C_BBPLL_HOST,
                           BBPLL_REG_COPIED);
    top = (uint32_t)a << 24 | (uint32_t)b << 16;

    for (unsigned i = 0; i < n; i++) {
        uint8_t divider[3];
        uint8_t found[2];
        uint32_t words[3];
        unsigned freq, record;
        uint8_t b1, b2;

        /* The choice follows the flag as it is now; the number of
         * passes was decided once. */
        if (!phy->wifi_channels_only) {
            record = i;
        } else if (i <= 12) {
            record = WIFI_FIRST_RECORD + WIFI_RECORD_STEP * i;
        } else {
            record = WIFI_CH14_RECORD;
        }
        freq = FIRST_FREQ_MHZ + record;

        cedar_hal_i2c_write(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                            SYNTH_REG_CAP_START, start);
        cedar_synth_calibrate_one(phy, (uint16_t)freq, 0, divider, found);
        start = found[0];
        b1 = cedar_synth_bt_rx_cap_byte(RXRF_REG_TANK_A);
        b2 = cedar_synth_bt_rx_cap_byte(RXRF_REG_TANK_B);

        words[0] = (uint32_t)found[1] << 8 | found[0];
        words[1] = (uint32_t)divider[0] << 16 | (uint32_t)divider[1] << 8
                   | divider[2];
        words[2] = top | (uint32_t)b2 << 8 | b1;
        cedar_freq_mem_store_record((uint8_t)record, words);
    }

    phy->cal.done_flags |= CEDAR_CAL_FLAG_SYNTH_DATA;
}
