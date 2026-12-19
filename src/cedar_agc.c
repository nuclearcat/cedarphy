/*
 * AGC gating: spec/channel_change.md section 2.
 *
 * The same two procedures are installed in ROM-table entries 0 and 2
 * (disable) and 1 and 3 (enable).
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* spec/channel_change.md section 2, disable_wifi_agc */
void cedar_agc_disable(void)
{
    cedar_reg_set_field(CEDAR_REG_AGC_A, 23, 16, 0x7f);
    cedar_reg_set_field(CEDAR_REG_AGC_C, 26, 26, 1);
    cedar_reg_set_field(CEDAR_REG_AGC_B, 5, 4, 0);
    cedar_reg_set_field(CEDAR_REG_AGC_D, 0, 0, 1);
}

/* spec/channel_change.md section 2, enable_wifi_agc */
void cedar_agc_enable(void)
{
    cedar_reg_set_field(CEDAR_REG_AGC_D, 0, 0, 0);
    cedar_reg_set_field(CEDAR_REG_AGC_B, 5, 4, 1);
    cedar_reg_set_field(CEDAR_REG_AGC_A, 23, 16, 0x0c);
    cedar_reg_set_field(CEDAR_REG_AGC_C, 26, 26, 1);
}

/* ROM-table entry 0, void (void) */
void cedar_rom0_phy_disable_agc(void)
{
    cedar_agc_disable();
}

/* ROM-table entry 1, void (void) */
void cedar_rom1_phy_enable_agc(void)
{
    cedar_agc_enable();
}

/* ROM-table entry 2, void () */
void cedar_rom2_disable_agc(void)
{
    cedar_agc_disable();
}

/* ROM-table entry 3, void () */
void cedar_rom3_enable_agc(void)
{
    cedar_agc_enable();
}
