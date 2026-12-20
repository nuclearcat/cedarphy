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

#define CAL_DATA_RECORDS      12u
#define CAL_DATA_SAVED_BLOCK  1036u
#define CAL_DATA_RF_DC        1232u
#define CAL_DATA_BB_DC        1368u
#define CAL_DATA_CHECKSUM     1384u  /* also the length that is summed */
#define INIT_DATA_LEN         128u
#define EXPORT_ALL_RECORDS    85u
#define EXPORT_WIFI_RECORDS   14u
/* A result counts as changed when it differs by this much. */
#define CAL_MOVED_THRESHOLD   5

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

/* The saved block as it stands now, in its stored layout: the image
 * last loaded, for the bytes that have no field, with the fields over
 * it. */
static void saved_block_image(const struct cedar_phy *phy, uint8_t *blk)
{
    memcpy(blk, phy->cal_image, CEDAR_SAVED_BLOCK_LEN);
    cedar_cal_block_store(&phy->cal, blk);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (unsigned)p[1] << 8);
}

/* Sign-extend the low "bits" bits of v. */
static int sext(unsigned v, unsigned bits)
{
    unsigned sign = 1u << (bits - 1);

    v &= (sign << 1) - 1u;
    return (int)(v ^ sign) - (int)sign;
}

/* 1 when two values are 5 or more apart. */
static unsigned moved(int old, int new)
{
    int d = old - new;

    return (d < 0 ? -d : d) >= CAL_MOVED_THRESHOLD;
}

/* An I/Q correction word holds two signed fields, of 5 and of 6 bits;
 * each is an item of its own. */
static unsigned moved_iq(const uint8_t *old, const uint8_t *new)
{
    unsigned a = get16(old), b = get16(new);

    return moved(sext(a >> 6, 5), sext(b >> 6, 5))
           + moved(sext(a, 6), sext(b, 6));
}

/*
 * How many transmitter results differ by 5 or more, each in its own
 * unit, from a reference copy of the saved block.
 *
 * The firmware stores the calibration data again only when this is
 * not 0, so a recalibration that lands within 4 of the stored results
 * leaves the flash alone.  Only transmitter results count: TX DC and
 * I/Q corrections for Wi-Fi and Bluetooth, the TX attenuations and the
 * TX capacitor values; 68 items at most.  Of each row of four DC
 * entries only the first two are looked at, and of the twelve
 * capacitor values the first nine, which loses nothing for the
 * capacitors (the last three repeat earlier ones) and looks like a
 * left-over from smaller tables for the DC entries.
 *
 * ref: 196 bytes laid out like the saved block.
 *
 * spec/cal_data.md section 5, spec/cal_synth_rc.md section 5.2.
 */
int cedar_cal_data_compare(const struct cedar_phy *phy, const uint8_t *ref)
{
    uint8_t now[CEDAR_SAVED_BLOCK_LEN];
    unsigned n = 0;

    saved_block_image(phy, now);

    for (unsigned row = 0; row < 5; row++)
        for (unsigned i = 0; i < 2; i++) {
            unsigned o = CAL_TX_DC + 8 * row + 2 * i;

            n += moved(get16(ref + o), get16(now + o));
        }
    for (unsigned row = 0; row < 3; row++)
        for (unsigned i = 0; i < 2; i++) {
            unsigned o = CAL_BT_TX_DC + 8 * row + 2 * i;

            n += moved(get16(ref + o), get16(now + o));
        }
    for (unsigned i = 0; i < 2; i++)
        n += moved_iq(ref + CAL_TX_IQ + 2 * i, now + CAL_TX_IQ + 2 * i);
    for (unsigned i = 0; i < 4; i++)
        n += moved_iq(ref + CAL_RX_IQ + 2 * i, now + CAL_RX_IQ + 2 * i);
    for (unsigned i = 0; i < 3; i++)
        n += moved_iq(ref + CAL_BT_TX_IQ + 2 * i,
                      now + CAL_BT_TX_IQ + 2 * i);
    for (unsigned i = 0; i < 24; i++)
        n += moved((int8_t)ref[CAL_TX_ATTEN + i],
                   (int8_t)now[CAL_TX_ATTEN + i]);
    n += moved(ref[CAL_BT_TX_ATTEN], now[CAL_BT_TX_ATTEN]);
    for (unsigned i = 0; i < 9; i++)
        n += moved(ref[CAL_TX_CAP + i], now[CAL_TX_CAP + i]);

    return (int)n;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/*
 * Write the results into the calibration data block.
 *
 * The frequency memory is read back from the hardware, the only place
 * its records exist; they are the records as they are now, with any
 * step the capacitor tracking has made since the calibration.  A
 * Wi-Fi-only firmware reads the fourteen records it calibrated and
 * leaves the other 71 in the block as they were.  Then the saved
 * block and the RX DC corrections follow.
 *
 * The version, the MAC address, the two holes and everything behind
 * the checksum are not written; the caller stamps the block
 * afterwards.
 *
 * spec/cal_data.md section 4.
 */
void cedar_cal_data_export(const struct cedar_phy *phy, uint8_t *cal_data)
{
    unsigned n = phy->wifi_channels_only ? EXPORT_WIFI_RECORDS
                                         : EXPORT_ALL_RECORDS;

    for (unsigned i = 0; i < n; i++) {
        unsigned c;

        if (!phy->wifi_channels_only)
            c = i;
        else if (i <= 12)
            c = 12 + 5 * i;
        else
            c = 84;
        for (unsigned k = 0; k < 3; k++)
            put32(cal_data + CAL_DATA_RECORDS + 12 * c + 4 * k,
                  cedar_freq_mem_read((uint8_t)(3 * c + k)));
    }

    saved_block_image(phy, cal_data + CAL_DATA_SAVED_BLOCK);
    for (unsigned i = 0; i < 34; i++)
        put32(cal_data + CAL_DATA_RF_DC + 4 * i, phy->rf_dc[i]);
    for (unsigned i = 0; i < 4; i++)
        put32(cal_data + CAL_DATA_BB_DC + 4 * i, phy->bb_dc[i]);
}

