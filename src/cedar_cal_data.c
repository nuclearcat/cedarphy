/*
 * The calibration data block the firmware keeps in flash.
 *
 * 1904 bytes (esp_phy_calibration_data_t), of which this library
 * version uses the first 1388:
 *
 *      0  version, always ff 12 00 00
 *      4  station MAC address, written by the caller
 *     10  two unused bytes
 *     12  frequency memory image: 85 records of 12 bytes
 *   1032  four unused bytes
 *   1036  the saved calibration block, 196 bytes
 *   1232  RX DC corrections of the RF stage, 34 words
 *   1368  RX DC corrections of the baseband stage, 4 words
 *   1384  checksum
 *
 * Everything is little-endian and accessed bytewise.  The block is
 * valid only together with the init data it was stamped with: both go
 * into the checksum, so a change of board parameters forces a new
 * calibration, and so does a block from another chip (the MAC address
 * is summed too).
 *
 * spec/cal_data.md.
 * Written from the specifications in spec/.
 */
#include <string.h>
#include "cedar_phy.h"
#include "cedar_cal_block.h"

#define CAL_DATA_SAVED_BLOCK  1036u
#define CAL_DATA_RF_DC        1232u
#define CAL_DATA_BB_DC        1368u
#define CAL_DATA_CHECKSUM     1384u  /* also the length that is summed */
#define INIT_DATA_LEN         128u

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

static uint32_t sum_words(const uint8_t *p, unsigned len)
{
    uint32_t sum = 0;

    for (unsigned i = 0; i < len; i += 4)
        sum += get32(p + i);
    return sum;
}

/*
 * Check the block's checksum, or stamp the block.
 *
 * The checksum is the complement of the 32-bit sum of all words before
 * it and of the 32 words of the init data.  The version field is
 * forced first, in both forms, so the caller's version bytes never
 * matter and are always 0x12ff afterwards.  There is no other validity
 * test: no magic number, no length, no range check of the contents.
 *
 * check true: returns 1 when the stored checksum does not fit, else 0.
 * check false: writes the checksum and returns 0.
 *
 * spec/cal_data.md section 2.
 */
int cedar_cal_data_check(bool check, uint8_t *cal_data,
                         const uint8_t *init_data)
{
    uint32_t sum;

    cal_data[0] = 0xff;
    cal_data[1] = 0x12;
    cal_data[2] = 0;
    cal_data[3] = 0;

    sum = ~(sum_words(cal_data, CAL_DATA_CHECKSUM)
            + sum_words(init_data, INIT_DATA_LEN));

    if (check)
        return sum != get32(cal_data + CAL_DATA_CHECKSUM);

    cal_data[CAL_DATA_CHECKSUM] = (uint8_t)sum;
    cal_data[CAL_DATA_CHECKSUM + 1] = (uint8_t)(sum >> 8);
    cal_data[CAL_DATA_CHECKSUM + 2] = (uint8_t)(sum >> 16);
    cal_data[CAL_DATA_CHECKSUM + 3] = (uint8_t)(sum >> 24);
    return 0;
}

/*
 * Take over everything a calibration produced: the saved block and the
 * two sets of RX DC corrections.  The saved block comes whole, with
 * the run-time fields it happened to hold when it was written (current
 * channel, tracking state); that looks like a side effect of copying
 * it in one piece rather than an intention.  The frequency memory
 * image is not touched here.
 *
 * spec/cal_data.md section 3.1.
 */
void cedar_cal_data_restore(struct cedar_phy *phy, const uint8_t *cal_data)
{
    memcpy(phy->cal_image, cal_data + CAL_DATA_SAVED_BLOCK,
           CEDAR_SAVED_BLOCK_LEN);
    cedar_cal_block_load(&phy->cal, phy->cal_image);
    for (unsigned i = 0; i < 34; i++)
        phy->rf_dc[i] = get32(cal_data + CAL_DATA_RF_DC + 4 * i);
    for (unsigned i = 0; i < 4; i++)
        phy->bb_dc[i] = get32(cal_data + CAL_DATA_BB_DC + 4 * i);
}

/*
 * The saved block as it stands in the calibration data, for the
 * comparison that follows a recalibration.
 *
 * spec/cal_data.md section 5, the "take a copy" form.
 */
void cedar_cal_data_reference(const uint8_t *cal_data, uint8_t *ref)
{
    memcpy(ref, cal_data + CAL_DATA_SAVED_BLOCK, CEDAR_SAVED_BLOCK_LEN);
}
