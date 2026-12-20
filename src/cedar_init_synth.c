/*
 * Synthesiser primitives used at every boot.
 *
 * Calibrating the VCO at all 85 frequencies is the slowest part of a
 * full calibration, so its results travel in the calibration data: 85
 * records of three words, one per 1 MHz step from 2400 MHz, the image
 * of the hardware's frequency memory.  At boot they only have to be
 * written back.
 *
 * The other routines here are the pieces the ROM's "set a frequency
 * and calibrate the VCO for it" routine (ROM-table entry 63) is made
 * of.  The ROM calls them through its function table, and the firmware
 * replaces four of them: reset (emptied), divider computation, restart
 * of the calibration, and the wait for its end.
 *
 * spec/init_entry.md section 2, spec/cal_data.md sections 3.2 and 3.3.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Records in the frequency memory, and the ones a Wi-Fi-only firmware
 * uses: channels 1..13 are records 12, 17, ..., 72 (2412..2472 MHz)
 * and channel 14 is record 84 (2484 MHz). */
#define FREQ_RECORDS        85u
#define WIFI_RECORDS        14u
#define WIFI_FIRST_RECORD   12u
#define WIFI_RECORD_STEP    5u
#define WIFI_CH14_RECORD    84u
#define RECORD_WORDS        3u
#define RECORD_BYTES        12u

/* Synthesiser block: register 0 controls the VCO's automatic capacitor
 * search, register 7 bit 7 reports its end.  A rising edge of bit 5
 * most likely starts the search; bit 6 appears to hold the loop while
 * it is restarted. */
#define SYNTH_REG_CAL_CTRL  0u
#define SYNTH_CAL_HOLD_BIT  6u
#define SYNTH_CAL_START_BIT 5u
#define SYNTH_REG_CAL_STAT  7u
#define SYNTH_CAL_DONE_BIT  7u
/* 100 polls 20 us apart: 2 ms. */
#define CAL_POLL_US         20u
#define CAL_POLLS           100u

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

/*
 * Write one record of three words into the frequency memory.  Word k
 * of record c lives at address 3c + k.
 *
 * spec/cal_data.md section 3.3.
 */
void cedar_freq_mem_store_record(uint8_t record, const uint32_t *words)
{
    uint8_t addr = (uint8_t)(RECORD_WORDS * record);

    for (unsigned k = 0; k < RECORD_WORDS; k++) {
        cedar_freq_mem_select(addr);
        cedar_freq_mem_store(words[k]);
        addr++;
    }
}

/*
 * Load the frequency memory from the records in the calibration data.
 *
 * It runs only when the records are calibrated (flag bit 4) and the
 * memory does not hold them yet (flag bit 3), and marks the memory as
 * loaded.  A firmware that never uses Bluetooth restores only the 14
 * records of the Wi-Fi channels.
 *
 * records: the first record, 12 bytes each, little-endian words.
 *
 * spec/cal_data.md section 3.2.
 */
void cedar_freq_mem_reload(struct cedar_phy *phy, const uint8_t *records)
{
    unsigned n;

    if ((phy->cal.done_flags
         & (CEDAR_CAL_FLAG_SYNTH_DATA | CEDAR_CAL_FLAG_FREQ_MEM))
        != CEDAR_CAL_FLAG_SYNTH_DATA)
        return;

    n = phy->wifi_channels_only ? WIFI_RECORDS : FREQ_RECORDS;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *src;
        uint32_t words[RECORD_WORDS];
        unsigned c;

        if (!phy->wifi_channels_only)
            c = i;
        else if (i <= 12)
            c = WIFI_FIRST_RECORD + WIFI_RECORD_STEP * i;
        else
            c = WIFI_CH14_RECORD;

        src = records + RECORD_BYTES * c;
        for (unsigned k = 0; k < RECORD_WORDS; k++)
            words[k] = get32(src + 4 * k);
        cedar_freq_mem_store_record((uint8_t)c, words);
    }
    phy->cal.done_flags |= CEDAR_CAL_FLAG_FREQ_MEM;
}

/*
 * ROM-table entry 56 (rom_rfpll_reset), void (void).
 *
 * The ROM's version resets the synthesiser.  The replacement does
 * nothing; presumably the reset is not wanted on this chip revision.
 * It has to exist because the ROM's entry 63 calls it.
 */
void cedar_rom56_rfpll_reset(void)
{
}

/*
 * ROM-table entry 60 (rom_rfpll_set_freq),
 * void (uint32_t, uint8_t, int16_t, uint8_t *).
 *
 * Divider bytes for a carrier frequency.  The VCO runs at 4/3 of the
 * carrier, so the division ratio is N = (4/3) * (f + offset/1024) / X
 * with the crystal frequency X; the bytes are the integer part of
 * N - 32 and two bytes of fraction.  freq_mhz in MHz, offset in
 * 1/1024 MHz.
 *
 * The arithmetic is floating point and has to be: the last byte
 * depends on how the intermediate values round, so the precisions
 * below (one double division, then single precision) are part of the
 * definition.  Ratios below 32 do not occur.
 *
 * spec/init_entry.md section 2.3.
 */
void cedar_rom60_rfpll_set_freq(uint32_t freq_mhz, uint8_t xtal,
                                int16_t offset, uint8_t *out)
{
    float xtal_mhz;
    uint32_t x;
    float s, d, q, r;

    /* This code is the argument as the ROM defines it; it agrees with
     * the crystal selection of the init data for the values that one
     * can take (0: 40 MHz, 1: 26 MHz, 2: 24 MHz). */
    switch (xtal) {
    case 1:
        xtal_mhz = 26.0f;
        break;
    case 2:
        xtal_mhz = 24.0f;
        break;
    case 4:
        xtal_mhz = 32.0f;
        break;
    default:
        xtal_mhz = 40.0f;
        break;
    }

    /* 4 * f in 1/1024 MHz; the division by 3 below makes it 4/3. */
    x = ((freq_mhz << 10) + (uint32_t)(int32_t)offset) << 2;
    s = (float)((double)x / 3.0);
    d = xtal_mhz * 1024.0f;
    q = s / d;
    r = q - 32.0f;

    out[0] = (uint8_t)(uint32_t)r;
    r = (r - (float)out[0]) * 256.0f;
    out[1] = (uint8_t)(uint32_t)r;
    r = (r - (float)out[1]) * 256.0f;
    out[2] = (uint8_t)(uint32_t)r;
}

/*
 * ROM-table entry 57 (rom_restart_cal), void (void).
 *
 * Restart the VCO's capacitor search: hold, a falling and a rising
 * edge on the start bit, release.
 *
 * spec/init_entry.md section 2.4.
 */
void cedar_rom57_restart_cal(void)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_CAL_CTRL, SYNTH_CAL_HOLD_BIT,
                             SYNTH_CAL_HOLD_BIT, 1);
    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_CAL_CTRL, SYNTH_CAL_START_BIT,
                             SYNTH_CAL_START_BIT, 0);
    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_CAL_CTRL, SYNTH_CAL_START_BIT,
                             SYNTH_CAL_START_BIT, 1);
    cedar_hal_i2c_write_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                             SYNTH_REG_CAL_CTRL, SYNTH_CAL_HOLD_BIT,
                             SYNTH_CAL_HOLD_BIT, 0);
}

/*
 * ROM-table entry 59 (rom_wait_rfpll_cal_end), void (void).
 *
 * Wait for the capacitor search to finish.  A time-out leaves nothing
 * but a log line: the caller cannot tell.
 *
 * spec/init_entry.md section 2.5.
 */
void cedar_rom59_wait_rfpll_cal_end(void)
{
    for (unsigned n = CAL_POLLS; ; n--) {
        cedar_hal_delay_us(CAL_POLL_US);
        if (cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                                    SYNTH_REG_CAL_STAT, SYNTH_CAL_DONE_BIT,
                                    SYNTH_CAL_DONE_BIT) != 0)
            return;
        if (n == 1) {
            cedar_hal_log("cedarphy: synthesiser calibration not "
                          "finished after 2 ms");
            return;
        }
    }
}
