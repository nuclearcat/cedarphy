/*
 * Bandwidth configuration (spec/bandwidth.md) and the channel-14 TX
 * filter (spec/channel_change.md section 9).
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define BBFILT_HOST 1u

static void filt_write(uint8_t reg, unsigned value)
{
    cedar_hal_i2c_write(CEDAR_I2C_BBFILT, BBFILT_HOST, reg, (uint8_t)value);
}

/* spec/bandwidth.md section 2: ROM-table entry 28, void (int) */
void cedar_rom28_bss_cbw40_dig(int on)
{
    cedar_reg_set_field(CEDAR_REG_BBCFG, 3, 2, on ? 1 : 0);
}

/* spec/bandwidth.md section 5: ROM-table entry 29, void (bool) */
void cedar_rom29_cbw2040_cfg(bool on)
{
    cedar_reg_set_field(CEDAR_REG_BW_C, 27, 27, on ? 1 : 0);
    cedar_reg_set_field(CEDAR_REG_BB0, 6, 6, on ? 1 : 0);
}

/* spec/bandwidth.md section 3: analogue filter, six I2C writes */
void cedar_bw_analog_filter(struct cedar_phy *phy, bool ht40)
{
    const uint8_t *f = phy->cal.filter_cap;

    if (!ht40) {
        filt_write(3, (unsigned)f[0] - 2u);
        filt_write(4, f[0]);
        filt_write(10, 16);
        filt_write(1, ((unsigned)f[1] + 10u) | 0x80u);
        filt_write(2, ((unsigned)f[1] + 10u) | 0x80u);
        filt_write(9, 0x71);
    } else {
        filt_write(3, (unsigned)f[2] - 1u);
        filt_write(4, f[2]);
        filt_write(10, 16);
        filt_write(1, ((unsigned)f[3] - 9u) | 0x80u);
        filt_write(2, ((unsigned)f[3] - 4u) | 0x80u);
        filt_write(9, 0x31);
    }
}

/* spec/bandwidth.md section 4: TX delay and Bluetooth inter-frame
 * spacing */
void cedar_bw_tx_delay(bool ht40)
{
    uint32_t src;

    cedar_reg_set_field(CEDAR_REG_TXD_A, 9, 0, ht40 ? 135 : 100);
    cedar_reg_set_field(CEDAR_REG_TXD_B, 8, 0, ht40 ? 240 : 100);
    cedar_reg_set_field(CEDAR_REG_BB0, 28, 23, ht40 ? 20 : 30);

    src = cedar_hal_reg_read(CEDAR_REG_BT_IFS_SRC);
    cedar_reg_set_field(CEDAR_REG_BT_IFS, 20, 11,
                        (src & (1u << 30)) ? 1020 : 980);
}

/* spec/bandwidth.md section 1: apply a configuration */
void cedar_bw_apply(struct cedar_phy *phy, int8_t cfg)
{
    if (cfg == 0) {
        phy->cal.ht40 = 0;
        cedar_rom28_bss_cbw40_dig(0);
        cedar_bw_analog_filter(phy, false);
        cedar_bw_tx_delay(false);
        cedar_reg_set_field(CEDAR_REG_BW_A, 3, 2, 0);
        return;
    }

    phy->cal.ht40 = 1;
    cedar_rom28_bss_cbw40_dig(1);
    if (cfg == 1) {
        cedar_rom29_cbw2040_cfg(true);
        cedar_bw_analog_filter(phy, false);
    } else {
        cedar_rom29_cbw2040_cfg(false);
        cedar_bw_analog_filter(phy, true);
    }
    cedar_reg_set_field(CEDAR_REG_BW_B, 0, 0, cfg == 3 ? 1 : 0);
    cedar_bw_tx_delay(true);
    cedar_reg_set_field(CEDAR_REG_BW_A, 3, 2, 3);
}

static void filt_write_mask(uint8_t reg, unsigned value)
{
    cedar_hal_i2c_write_mask(CEDAR_I2C_BBFILT, BBFILT_HOST, reg, 6, 0,
                             (uint8_t)value);
}

/* spec/channel_change.md section 9: channel-14 filter */
void cedar_ch14_filter(struct cedar_phy *phy, bool on)
{
    const uint8_t *f = phy->cal.filter_cap;

    if (on) {
        cedar_reg_set_field(CEDAR_REG_CH14, 14, 13, 1);
        filt_write_mask(3, 76);
        filt_write_mask(4, 78);
        cedar_set_max_tx_power(phy, phy->ch14_max_power);
        return;
    }

    cedar_reg_set_field(CEDAR_REG_CH14, 14, 13, 3);
    /* SPEC-GAP: spec/channel_change.md section 9 says "in 20 MHz mode"
     * / "in 40 MHz mode" without naming the state consulted.  The
     * "40 MHz mode" flag of spec/bandwidth.md section 1 is used; note
     * that this flag is 1 for configuration 1, whose analogue filter is
     * the 20 MHz one. */
    if (!phy->cal.ht40) {
        filt_write_mask(3, (unsigned)f[0] - 2u);
        filt_write_mask(4, f[0]);
    } else {
        filt_write_mask(3, (unsigned)f[2] - 1u);
        filt_write_mask(4, f[2]);
    }
    cedar_set_max_tx_power(phy, phy->normal_max_power);
}
