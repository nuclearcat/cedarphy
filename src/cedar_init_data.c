/*
 * Board parameters from the init data.
 *
 * The firmware hands the PHY 128 bytes of board-specific parameters
 * (esp_phy_init_data_t; ESP-IDF's default table is in
 * components/esp_phy/esp32/phy_init_data.c).  They describe what the
 * chip cannot know about the board it sits on: the crystal, how much
 * the front end's gain varies over the band, the target output powers
 * and which power each modulation may use, regulatory limits per
 * channel, and any clock harmonics that need a notch.
 *
 * This file copies the bytes the PHY uses into struct cedar_board,
 * resolving the two fields that need it (crystal detection, the
 * big-endian spur words).  Bytes not mentioned are not read.
 *
 * spec/init_data.md.
 * Written from the specifications in spec/.
 */
#include <string.h>
#include "cedar_phy.h"
#include "cedar_hal.h"

/* Byte offsets in the init data.  Powers are in 0.25 dBm. */
#define INIT_VERSION            0    /* layout version; only copied */
#define INIT_XTAL_SEL           1    /* crystal select, see below */
#define INIT_RX_COMP            32   /* int8[3]: RX gain correction per
                                        third of the band; default -4,
                                        -4, -2 */
#define INIT_RX_COMP_SECOND     35   /* int8[3]: a second correction,
                                        relative to the first */
#define INIT_BT_RX_OFFSET       41   /* int8[3]: extra offset for
                                        Bluetooth reception; default 24 */
#define INIT_TARGET_POWER       44   /* u8[6]: target of each power level,
                                        highest first; default 78, 72,
                                        66, 60, 56, 52 = 19.5 .. 13 dBm */
#define INIT_RATE_LEVEL         50   /* u8[8]: level used by MCS0..7;
                                        default 0, 1, 1, 2, 2, 3, 4, 5 */
#define INIT_DSSS_OVERRIDE_EN   58   /* 802.11b has its own level */
#define INIT_DSSS_OVERRIDE      59   /* u8[2]: that level; the second
                                        byte's purpose is unknown */
#define INIT_LIMIT_MODE         61   /* regulatory tables: 0 none,
                                        2 nibbles, 3 bytes */
#define INIT_LIMIT_20_FIRST     62   /* u8[14]: per channel 1..14 */
#define INIT_LIMIT_40_FIRST     76   /* u8[5] */
#define INIT_PWDET_OPTION       81   /* a power detector option */
#define INIT_LIMIT_40_SECOND    82   /* u8[4] */
#define INIT_SPUR               90   /* 3 x 5 bytes: interfering clocks */
#define INIT_FORCE_FREQ_EN      105  /* forced crystal correction: */
#define INIT_FORCE_FREQ         106  /* enable, signed value */
#define INIT_LIMIT_20_SECOND    107  /* u8[14]: per channel 1..14 */

#define SPUR_DESCRIPTOR_BYTES   5
#define NUM_SPUR_DESCRIPTORS    3
#define SPUR_ENABLE_MASK        0x7fffu  /* 14 channels + master enable */

/* Crystal select as stored: the library's own encoding. */
#define XTAL_SEL_40MHZ          0
#define XTAL_SEL_26MHZ          1
#define XTAL_SEL_24MHZ          2
#define XTAL_SEL_DETECT         3    /* init data only: ask the firmware */

/* The third RX correction triple is not in the init data; it is this
 * constant for all three groups.  What it is for is unknown. */
#define RX_COMP_THIRD_FIXED     (-30)

/*
 * Resolve the crystal select.  "Detect" is the default so that one
 * firmware image suits boards with either crystal; the frequency then
 * comes from the firmware's clock code.  The crystal matters to the
 * PHY because the synthesiser's divider is VCO/crystal.
 */
static uint8_t resolve_xtal(uint8_t sel)
{
    int mhz;

    /* SPEC-GAP: spec/init_data.md "Crystal select" covers 0..3 only;
     * a byte above 3 is stored as given here. */
    if (sel != XTAL_SEL_DETECT)
        return sel;
    mhz = cedar_hal_rtc_get_xtal();
    if (mhz == 24)
        return XTAL_SEL_24MHZ;
    return mhz == 26 ? XTAL_SEL_26MHZ : XTAL_SEL_40MHZ;
}

/*
 * One interfering-clock descriptor: numerator (2 bytes), denominator,
 * enable mask (2 bytes).  Unusually for this block the 16-bit values
 * are stored high byte first.  The top bit of the mask is dropped,
 * leaving the 14 channel bits and the master enable.
 */
static void parse_spur(struct cedar_spur_source *src, const uint8_t *p)
{
    src->num = (uint16_t)((unsigned)p[0] << 8 | p[1]);
    src->den = p[2];
    src->en = (uint16_t)(((unsigned)p[3] << 8 | p[4]) & SPUR_ENABLE_MASK);
}

/*
 * Fill phy->board from the 128 bytes of init data.  The only hardware
 * access is the crystal query, and only when the board says "detect".
 */
void cedar_parse_init_data(struct cedar_phy *phy, const uint8_t *p)
{
    struct cedar_board *b = &phy->board;

    b->version = p[INIT_VERSION];
    b->xtal_sel = resolve_xtal(p[INIT_XTAL_SEL]);

    for (unsigned g = 0; g < CEDAR_NUM_GROUPS; g++) {
        b->rx_comp[g] = (int8_t)p[INIT_RX_COMP + g];
        /* Stored as the sum of the first and the second, 8-bit. */
        b->rx_comp_second[g] = (int8_t)(uint8_t)(p[INIT_RX_COMP + g]
                                   + p[INIT_RX_COMP_SECOND + g]);
        b->rx_comp_third[g] = RX_COMP_THIRD_FIXED;
        b->bt_rx_offset[g] = (int8_t)p[INIT_BT_RX_OFFSET + g];
    }

    memcpy(b->target_power, &p[INIT_TARGET_POWER], sizeof(b->target_power));
    memcpy(b->rate_level, &p[INIT_RATE_LEVEL], sizeof(b->rate_level));
    b->dsss_override_en = p[INIT_DSSS_OVERRIDE_EN];
    memcpy(b->dsss_override, &p[INIT_DSSS_OVERRIDE],
           sizeof(b->dsss_override));
    b->limit_mode = p[INIT_LIMIT_MODE];
    memcpy(b->limit_20_first, &p[INIT_LIMIT_20_FIRST],
           sizeof(b->limit_20_first));
    memcpy(b->limit_40_first, &p[INIT_LIMIT_40_FIRST],
           sizeof(b->limit_40_first));
    b->pwdet_option = p[INIT_PWDET_OPTION];
    memcpy(b->limit_40_second, &p[INIT_LIMIT_40_SECOND],
           sizeof(b->limit_40_second));

    for (unsigned k = 0; k < NUM_SPUR_DESCRIPTORS; k++)
        parse_spur(&b->spur[k], &p[INIT_SPUR + SPUR_DESCRIPTOR_BYTES * k]);

    b->force_freq_offset_en = p[INIT_FORCE_FREQ_EN];
    b->force_freq_offset = (int8_t)p[INIT_FORCE_FREQ];
    memcpy(b->limit_20_second, &p[INIT_LIMIT_20_SECOND],
           sizeof(b->limit_20_second));
}
