/*
 * Init data: board parameters.  spec/init_data.md.
 */
#include <string.h>
#include "cedar_phy.h"
#include "cedar_hal.h"

/* "Crystal select": 0, 1, 2 as given; 3 means detect. */
static uint8_t resolve_xtal(uint8_t sel)
{
    int mhz;

    /* SPEC-GAP: spec/init_data.md "Crystal select" covers 0..3 only;
     * a byte above 3 is stored as given here. */
    if (sel != 3)
        return sel;
    mhz = cedar_hal_rtc_get_xtal();
    if (mhz == 24)
        return 2;
    return mhz == 26 ? 1 : 0;
}

/* "Spur source fields": five bytes per source. */
static void parse_spur(struct cedar_spur_source *src, const uint8_t *p)
{
    src->num = (uint16_t)((unsigned)p[0] << 8 | p[1]);
    src->den = p[2];
    src->en = (uint16_t)(((unsigned)p[3] << 8 | p[4]) & 0x7fffu);
}

void cedar_parse_init_data(struct cedar_phy *phy, const uint8_t *p)
{
    struct cedar_board *b = &phy->board;

    b->version = p[0];
    b->xtal_sel = resolve_xtal(p[1]);

    for (unsigned g = 0; g < CEDAR_NUM_GROUPS; g++) {
        b->rx_comp[g] = (int8_t)p[32 + g];
        b->rx_comp_second[g] = (int8_t)(uint8_t)(p[32 + g] + p[35 + g]);
        b->rx_comp_third[g] = -30;      /* not from init data */
        b->bt_rx_offset[g] = (int8_t)p[41 + g];
    }

    memcpy(b->target_power, &p[44], sizeof(b->target_power));
    memcpy(b->rate_level, &p[50], sizeof(b->rate_level));
    b->dsss_override_en = p[58];
    memcpy(b->dsss_override, &p[59], sizeof(b->dsss_override));
    b->limit_mode = p[61];
    memcpy(b->limit_20_first, &p[62], sizeof(b->limit_20_first));
    memcpy(b->limit_40_first, &p[76], sizeof(b->limit_40_first));
    b->pwdet_option = p[81];
    memcpy(b->limit_40_second, &p[82], sizeof(b->limit_40_second));

    for (unsigned k = 0; k < 3; k++)
        parse_spur(&b->spur[k], &p[90 + 5 * k]);

    b->force_freq_offset_en = p[105];
    b->force_freq_offset = (int8_t)p[106];
    memcpy(b->limit_20_second, &p[107], sizeof(b->limit_20_second));
}
