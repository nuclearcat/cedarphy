/*
 * Host model of the HAL for the cedarphy tests: a sparse register map,
 * a model of the frequency memory and internal I2C, and a log of every
 * HAL call in order.
 */
#ifndef FAKE_HAL_H
#define FAKE_HAL_H

#include <stdint.h>
#include <stddef.h>

enum fake_op {
    OP_READ, OP_READ_RAW, OP_WRITE, OP_DELAY,
    OP_I2C_READ, OP_I2C_WRITE, OP_I2C_READ_MASK, OP_I2C_WRITE_MASK,
    OP_ROM11, OP_ROM24, OP_ROM61, OP_ROM99,
    OP_CRIT_ENTER, OP_CRIT_EXIT, OP_XTAL, OP_LOG,
    OP_PRINTF, OP_XPD_SAR, OP_HOOK, OP_ROM,
};

struct fake_call {
    enum fake_op op;
    uint32_t a[6];   /* arguments, in call order */
};

void fake_reset(void);
size_t fake_count(void);
const struct fake_call *fake_at(size_t index);
size_t fake_count_op(enum fake_op op);

uint32_t fake_reg(uint32_t addr);
void fake_set_reg(uint32_t addr, uint32_t value);
uint32_t fake_mem(uint8_t addr);
void fake_set_mem(uint8_t addr, uint32_t value);
uint8_t fake_i2c(uint8_t block, uint8_t reg);
void fake_set_i2c(uint8_t block, uint8_t reg, uint8_t value);
void fake_set_xtal(int mhz);
/* The text of the most recent cedar_hal_printf call. */
const char *fake_last_print(void);
/* The free-running counter at 0x60033c00: the next read returns start,
 * and every read advances it by step. */
void fake_set_timer(uint32_t start, uint32_t step);
/* FSW shows "done" only from the n-th read after "start" was set. */
void fake_set_fsw_done_after(unsigned n_reads);

/* OP_HOOK calls carry the flag bit of the calibration in a[0]; the
 * two that have none use these.  OP_ROM calls carry the ROM-table
 * entry number, or this for the table install. */
#define FAKE_HOOK_COMPARE      100
#define FAKE_HOOK_EXPORT       101
#define FAKE_ROM_TABLE_INSTALL 255
/* The firmware's temperature read is logged as OP_ROM with this. */
#define FAKE_TEMP_SENS_READ    254
void fake_set_temp_sens(uint32_t value);
/* Every register read then returns what fn makes of the address and
 * the stored value: a test's model of the detector, say. */
void fake_set_read_hook(uint32_t (*fn)(uint32_t addr, uint32_t value));
/* Every register write is shown to fn after it is stored.  Both hooks
 * get the 0x3ff4xxxx form of a peripheral address. */
void fake_set_write_hook(void (*fn)(uint32_t addr, uint32_t value));
/* What the comparison hook returns. */
void fake_set_compare_result(int n);

#endif /* FAKE_HAL_H */
