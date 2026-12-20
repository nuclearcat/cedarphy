/*
 * The saved calibration block in its stored layout: 196 bytes,
 * little-endian, the form in which it travels in the calibration data
 * the firmware keeps in flash (and in which the reference library
 * holds it in memory).
 *
 * spec/state.md, spec/cal_data.md section 1.1.
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_CAL_BLOCK_H
#define CEDAR_CAL_BLOCK_H

#include "cedar_phy.h"

/* Offsets.  The meaning of each field is with the matching member of
 * struct cedar_cal. */
#define CAL_DONE_FLAGS      0    /* u32 */
#define CAL_BACKOFF_ANCHOR  4    /* i16[4] */
#define CAL_TX_DC           12   /* u16[5][4] */
#define CAL_TX_IQ           52   /* u16[2] */
#define CAL_RX_IQ           56   /* u16[4] */
#define CAL_TX_CAP          64   /* u8[12] */
#define CAL_LOOPBACK_IQ     76   /* u16 */
#define CAL_RX_NOISE        78   /* i16 */
#define CAL_RC_RAW          80   /* u8 */
#define CAL_CHANNEL         81   /* i8 */
#define CAL_HT40            82   /* u8 */
#define CAL_BW_CFG          83   /* i8 */
#define CAL_FILTER_CAP      84   /* u8[4] */
#define CAL_BT_FILTER_CAP   88   /* u8[2] */
#define CAL_LEVEL_TARGET    90   /* u8[6] */
#define CAL_TX_ATTEN        96   /* i8[4][6] */
#define CAL_BT_PA_LEVEL     120  /* u8[8] */
#define CAL_BT_ATTEN_LEVEL  129  /* u8[8] */
#define CAL_BT_TX_ATTEN     138  /* u8 */
#define CAL_BT_ATTEN_DIFF   139  /* i8[5] */
#define CAL_BT_BB_GAIN      144  /* u16 */
#define CAL_BT_TX_IQ        146  /* u16[3] */
#define CAL_BT_TX_DC        152  /* u16[3][4] */
#define CAL_RX_GAIN_MAX     176  /* u8 */
#define CAL_RX_GAIN_MAX_BT  177  /* u8 */
#define CAL_NOISE_EST       178  /* i16 */
#define CAL_TRACK_ACC       180  /* i16 */
#define CAL_TRACK_ATTEN     182  /* i16 */
#define CAL_TRACK_POWER     184  /* i8 */
#define CAL_TRACK_POWER2    185  /* i8 */
#define CAL_ANALOG_GAIN     188  /* u16[2]: PA code, baseband gain */
#define CAL_TEMP_CODE       192  /* u8 */
#define CAL_SUPPLY_CORR     193  /* i8 */
#define CAL_SUPPLY_READING  194  /* u16 */

/* Unpack a stored block into the working structure. */
void cedar_cal_block_load(struct cedar_cal *cal, const uint8_t *blk);

/* Pack the working structure into a stored block.  Only the fields
 * the structure has are written; every other byte of blk keeps what
 * it held. */
void cedar_cal_block_store(const struct cedar_cal *cal, uint8_t *blk);

#endif /* CEDAR_CAL_BLOCK_H */
