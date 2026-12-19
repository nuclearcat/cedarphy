/*
 * Register addresses and bit-field helpers.
 *
 * Addresses are hardware facts taken from the "Registers" tables of the
 * specs named beside each group.  The helpers implement the conventions
 * of spec/channel_change.md: a field update is one read (through the
 * DPORT-safe read) followed by one plain store.
 */
#ifndef CEDAR_REG_H
#define CEDAR_REG_H

#include <stdint.h>
#include "cedar_hal.h"

/* spec/channel_change.md "Registers used" */
#define CEDAR_REG_BBRST   0x3ff00024u
#define CEDAR_REG_AGC_A   0x3ff5c01cu
#define CEDAR_REG_AGC_B   0x3ff5c030u
#define CEDAR_REG_AGC_C   0x3ff5c038u
#define CEDAR_REG_AGC_D   0x3ff5c080u
#define CEDAR_REG_AGC_E   0x3ff5c07cu
#define CEDAR_REG_BBSEL   0x3ff5d008u
#define CEDAR_REG_FSW     0x3ff4e0c4u
#define CEDAR_REG_FST     0x3ff4e168u
#define CEDAR_REG_PROBE   0x60033c00u   /* section 1 step 1, plain load */
#define CEDAR_REG_NOISE   0x3ff5c018u   /* section 7.1 */
#define CEDAR_REG_RXCOMP1 0x3ff5c02cu   /* section 7.2 */
#define CEDAR_REG_RXCOMP2 0x3ff5c0a0u
#define CEDAR_REG_RXCOMP3 0x3ff5c0d0u
#define CEDAR_REG_CH14    0x3ff5c400u   /* section 9 */

/* spec/synthesiser.md "Registers" */
#define CEDAR_REG_MRD     0x3ff4e0c0u
#define CEDAR_REG_MWR     0x3ff4e148u
#define CEDAR_REG_CHD0    0x3ff4e130u

/* spec/bandwidth.md "Registers" */
#define CEDAR_REG_BBCFG   0x3ff00024u
#define CEDAR_REG_BW_A    0x3ff5c450u
#define CEDAR_REG_BW_B    0x3ff5cc0cu
#define CEDAR_REG_BW_C    0x60033c6cu
#define CEDAR_REG_BB0     0x3ff5d000u
#define CEDAR_REG_TXD_A   0x3ff5d030u
#define CEDAR_REG_TXD_B   0x3ff450f0u
#define CEDAR_REG_BT_IFS_SRC 0x3ff450d0u
#define CEDAR_REG_BT_IFS  0x3ff5103cu

/* spec/spur.md "Registers" */
#define CEDAR_REG_SPUR0   0x3ff5d014u
#define CEDAR_REG_SPUR1   0x3ff5d018u
#define CEDAR_REG_SPUR_SCALE 0x3ff5cc48u

/* spec/tx_power.md sections 6, 7, 8 */
#define CEDAR_REG_SLOT_A0 0x3ff4504cu
#define CEDAR_REG_SLOT_B0 0x3ff4505cu
#define CEDAR_REG_GAIN_CTL 0x3ff46000u
#define CEDAR_REG_DGAIN_LO 0x3ff46004u
#define CEDAR_REG_DGAIN_HI 0x3ff46008u
#define CEDAR_REG_TXRX_FORCE 0x3ff460a0u
#define CEDAR_REG_MC      0x3ff45034u
#define CEDAR_REG_MD      0x3ff45038u

/* Internal I2C blocks: (block, host) */
#define CEDAR_I2C_BBFILT  0x67u   /* host 1, spec/bandwidth.md */
#define CEDAR_I2C_SYNTH   0x62u   /* host 1, spec/synthesiser.md */
#define CEDAR_I2C_TXCAP   0x6bu   /* host 2, spec/channel_change.md 7.3 */

/* Mask covering bits msb..lsb. */
static inline uint32_t cedar_field_mask(unsigned msb, unsigned lsb)
{
    return (0xffffffffu >> (31u - msb)) & (0xffffffffu << lsb);
}

/* R[msb:lsb] <- v: one read, one write, always. */
static inline void cedar_reg_set_field(uint32_t addr, unsigned msb,
                                       unsigned lsb, uint32_t v)
{
    uint32_t mask = cedar_field_mask(msb, lsb);
    uint32_t old = cedar_hal_reg_read(addr);

    cedar_hal_reg_write(addr, (old & ~mask) | ((v << lsb) & mask));
}

/* One read, returning R[msb:lsb]. */
static inline uint32_t cedar_reg_get_field(uint32_t addr, unsigned msb,
                                           unsigned lsb)
{
    return (cedar_hal_reg_read(addr) & cedar_field_mask(msb, lsb)) >> lsb;
}

#endif /* CEDAR_REG_H */
