/*
 * Synthesiser: frequency memory, per-channel data, retune.
 *
 * spec/synthesiser.md (helpers) and spec/channel_change.md sections 4,
 * 5 and 6 (retune sequences, hardware frequency switching).
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

#define SYNTH_HOST         1u
#define FIRST_SOURCE_BYTE  16u   /* B[16..27] are the memory bytes */
#define NUM_SOURCE_BYTES   12u
#define MAX_LOCK_PASSES    12
#define NUM_CHANNEL_CODES  85u

/* ------------------------------------------------------------------ */
/* Frequency memory: spec/synthesiser.md section 1                     */
/* ------------------------------------------------------------------ */

/* Read: FSW[7:0] <- address, then read MRD. */
uint32_t cedar_freq_mem_read(uint8_t addr)
{
    cedar_reg_set_field(CEDAR_REG_FSW, 7, 0, addr);
    return cedar_hal_reg_read(CEDAR_REG_MRD);
}

/* Write: FSW[7:0] <- address, write MWR, strobe FSW bit 9. */
void cedar_freq_mem_write(uint8_t addr, uint32_t value)
{
    cedar_reg_set_field(CEDAR_REG_FSW, 7, 0, addr);
    cedar_hal_reg_write(CEDAR_REG_MWR, value);
    cedar_reg_set_field(CEDAR_REG_FSW, 9, 9, 1);
    cedar_reg_set_field(CEDAR_REG_FSW, 9, 9, 0);
}

/* Address of word n (0..2) of channel code c. */
static uint8_t mem_addr(uint8_t code, unsigned word)
{
    return (uint8_t)(3u * code + word);
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 3: RX capacitor codes                   */
/* ------------------------------------------------------------------ */

void cedar_synth_rx_cap_codes(uint8_t synth_cap, uint8_t *lna, uint8_t *vga)
{
    int32_t x = synth_cap;
    /* C division truncates toward zero, as the spec requires. */
    int32_t first = (24 * x - 340) / 227;
    int32_t second = (23 * x + 29) / 207;

    *lna = (uint8_t)cedar_hal_rom11_get_data_sat(first, 15, 0);
    *vga = (uint8_t)cedar_hal_rom11_get_data_sat(second, 15, 0);
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 2: load per-channel data                */
/* ------------------------------------------------------------------ */

/* Step 1: three memory words as twelve little-endian bytes. */
static void read_channel_bytes(uint8_t code, uint8_t bytes[NUM_SOURCE_BYTES])
{
    for (unsigned word = 0; word < 3; word++) {
        uint32_t m = cedar_freq_mem_read(mem_addr(code, word));

        for (unsigned k = 0; k < 4; k++)
            bytes[4 * word + k] = (uint8_t)(m >> (8 * k));
    }
}

/* Step 3: refresh the image bytes that have a source in the memory. */
static void map_channel_bytes(struct cedar_phy *phy,
                              const uint8_t bytes[NUM_SOURCE_BYTES])
{
    for (unsigned i = 0; i < CEDAR_SRC_MAP_LEN; i++) {
        unsigned src = phy->chan_src_map[i];

        if (src <= 15)
            continue;
        /* SPEC-GAP: spec/synthesiser.md section 2 step 3 defines
         * B[16..27] only; a source index above 27 is not specified.
         * Such an entry is left unchanged here. */
        if (src >= FIRST_SOURCE_BYTE + NUM_SOURCE_BYTES)
            continue;
        phy->chan_data[i] = bytes[src - FIRST_SOURCE_BYTE];
    }
}

/* Step 5: one read-modify-write per byte, ascending. */
static void write_channel_bytes(const struct cedar_phy *phy)
{
    for (unsigned i = 0; i < CEDAR_SRC_MAP_LEN; i++) {
        uint32_t reg = CEDAR_REG_CHD0 + 4u * (i / 4u);
        unsigned lsb = 8u * (i % 4u);

        cedar_reg_set_field(reg, lsb + 7u, lsb, phy->chan_data[i]);
    }
}

void cedar_synth_load_channel(struct cedar_phy *phy, uint8_t code)
{
    uint8_t bytes[NUM_SOURCE_BYTES];
    uint8_t lna, vga, t;

    read_channel_bytes(code, bytes);
    cedar_synth_rx_cap_codes(bytes[0], &lna, &vga);
    map_channel_bytes(phy, bytes);

    t = (uint8_t)((phy->chan_data[9] & 0xf0u) | lna);
    phy->chan_data[9] = t;
    /* Deliberate, "reproduce as observed": the high nibble of byte 10
     * comes from byte 9, not from byte 10's own previous value. */
    phy->chan_data[10] = (uint8_t)((t & 0xf0u) | vga);

    write_channel_bytes(phy);
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 4: tuning-capacitor correction          */
/* (runs from IRAM in the original; placement is the target's job)     */
/* ------------------------------------------------------------------ */

int cedar_synth_cap_correct(uint8_t code, bool wifi_channel,
                            uint8_t *cap_out)
{
    uint8_t status, lo, hi;
    uint32_t w;
    int step;

    if (cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH, SYNTH_HOST, 0, 7, 7) == 0)
        return 0;

    /* SPEC-GAP: spec/synthesiser.md section 4 step 2 says "whole
     * byte" while the file's header says internal I2C goes through
     * the masked read (entry 41).  Whether this is entry 41 with
     * msb 7, lsb 0 or the plain read (entry 38) is not stated.  The
     * masked read is used, following the header. */
    status = cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH, SYNTH_HOST, 5, 7, 0);
    if (status & 0x02u)
        step = -1;
    else if (status & 0x01u)
        step = 1;
    else
        return 0;

    w = cedar_freq_mem_read(mem_addr(code, 0));
    lo = (uint8_t)((w & 0xffu) + (uint32_t)step);
    hi = (uint8_t)((w >> 24) + (uint32_t)step);
    cedar_freq_mem_write(mem_addr(code, 0),
                         (w & 0x00ffff00u) | lo | ((uint32_t)hi << 24));

    if (cap_out)
        *cap_out = lo;
    if (wifi_channel)
        cedar_reg_set_field(CEDAR_REG_CHD0, 15, 8, lo);
    return step;
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 5: frequency-offset correction          */
/* ------------------------------------------------------------------ */

/* Step 1.  Arithmetic shift written as floor division by a power of
 * two so that it does not depend on the compiler's shift of negatives. */
static int16_t freq_corr_target(int16_t freq_offset, uint8_t xtal_sel)
{
    int32_t product = (xtal_sel == 0 ? 9 : 27) * (int32_t)freq_offset;
    int32_t divisor = xtal_sel == 0 ? 4 : 8;
    int32_t q = product / divisor;

    if (product % divisor < 0)
        q--;
    return (int16_t)q;
}

/* True when channel code c belongs to one of the 14 Wi-Fi channels
 * (word-1 addresses 37 + 15k, k = 0..12, and 253). */
static bool is_wifi_channel_code(unsigned code)
{
    if (code == 84)
        return true;
    return code >= 12 && code <= 72 && (code - 12) % 5 == 0;
}

void cedar_synth_freq_correct(struct cedar_phy *phy, int16_t freq_offset,
                              uint8_t xtal_sel)
{
    int16_t target = freq_corr_target(freq_offset, xtal_sel);
    uint32_t diff;

    if (target == phy->freq_corr_applied)
        return;
    diff = (uint32_t)(int32_t)(target - phy->freq_corr_applied);

    for (unsigned code = 0; code < NUM_CHANNEL_CODES; code++) {
        uint8_t addr = mem_addr((uint8_t)code, 1);
        uint32_t w;

        /* The flag is consulted on every pass, as the spec notes. */
        if (phy->wifi_channels_only && !is_wifi_channel_code(code))
            continue;
        w = cedar_freq_mem_read(addr);
        /* Deliberate, "reproduce as observed": the sum is not masked
         * to 24 bits before the OR. */
        cedar_freq_mem_write(addr, ((w & 0x00ffffffu) + diff)
                                   | (w & 0xff000000u));
    }
    phy->freq_corr_applied = target;
}

/* ------------------------------------------------------------------ */
/* spec/channel_change.md section 6: hardware frequency switching      */
/* ------------------------------------------------------------------ */

/* phy_dis_hw_set_freq */
void cedar_hw_freq_switch_off(void)
{
    /* SPEC-GAP: spec/channel_change.md section 6 "Off" step 1 gives
     * the exit condition (FST bit 31 is 0, or FSW bit 8 is 1) but not
     * the order of the two reads within a poll, nor whether the second
     * register is read when the first already satisfies the condition.
     * Here FST is read first and FSW only if FST is still busy. */
    for (;;) {
        if (cedar_reg_get_field(CEDAR_REG_FST, 31, 31) == 0)
            break;
        if (cedar_reg_get_field(CEDAR_REG_FSW, 8, 8) == 1)
            break;
    }
    cedar_reg_set_field(CEDAR_REG_FSW, 25, 25, 1);
    cedar_reg_set_field(CEDAR_REG_FSW, 8, 8, 0);
    cedar_hal_delay_us(2);
}

/* phy_en_hw_set_freq */
void cedar_hw_freq_switch_on(struct cedar_phy *phy)
{
    if (!phy->keep_hw_switch_off)
        cedar_reg_set_field(CEDAR_REG_FSW, 25, 25, 0);
    cedar_reg_set_field(CEDAR_REG_AGC_E, 23, 16, 0x9c);
}

/* ------------------------------------------------------------------ */
/* spec/channel_change.md section 5: software retune                   */
/* ------------------------------------------------------------------ */

/* Step 10.2: wait until FSW bit 31 is 1 or FSW bit 8 reads 0. */
static void wait_tune_done(void)
{
    /* SPEC-GAP: spec/channel_change.md section 5 step 10.2 does not
     * say whether both bits are tested on one read of FSW or on two.
     * One read per poll is used here. */
    for (;;) {
        uint32_t fsw = cedar_hal_reg_read(CEDAR_REG_FSW);

        if ((fsw & (1u << 31)) != 0 || (fsw & (1u << 8)) == 0)
            break;
    }
}

/* Step 10: lock loop. */
static void lock_loop(uint8_t code)
{
    int prev = 0;

    for (int pass = 0; pass < MAX_LOCK_PASSES; pass++) {
        int dir;

        cedar_reg_set_field(CEDAR_REG_FSW, 8, 8, 1);
        cedar_hal_delay_us(2);
        wait_tune_done();
        cedar_reg_set_field(CEDAR_REG_FSW, 8, 8, 0);
        cedar_hal_delay_us(40);
        dir = cedar_synth_cap_correct(code, true, NULL);
        if (dir == 0 || dir == -prev)
            break;
        prev = dir;
    }
}

void cedar_synth_sw_retune(struct cedar_phy *phy, uint8_t code,
                           int16_t freq_offset, uint8_t xtal_sel)
{
    uint32_t saved_lo, saved_hi;

    phy->sw_retune_active = true;

    /* SPEC-GAP: spec/channel_change.md section 5 step 2 does not say
     * whether the two fields are saved from one read of FSW or two.
     * Two reads are made, [19:16] first, mirroring steps 6 and 12
     * which treat the fields one at a time. */
    saved_lo = cedar_reg_get_field(CEDAR_REG_FSW, 19, 16);
    saved_hi = cedar_reg_get_field(CEDAR_REG_FSW, 23, 20);

    cedar_hw_freq_switch_off();
    cedar_reg_set_field(CEDAR_REG_FSW, 8, 8, 0);
    cedar_reg_set_field(CEDAR_REG_FSW, 28, 27, 2);
    cedar_reg_set_field(CEDAR_REG_FSW, 19, 16, 0);
    cedar_reg_set_field(CEDAR_REG_FSW, 23, 20, 0);

    cedar_synth_freq_correct(phy, freq_offset, xtal_sel);
    cedar_synth_load_channel(phy, code);
    cedar_reg_set_field(CEDAR_REG_FSW, 7, 0, 2u * code);

    lock_loop(code);

    phy->sw_retune_active = false;
    cedar_reg_set_field(CEDAR_REG_FSW, 19, 16, saved_lo);
    cedar_reg_set_field(CEDAR_REG_FSW, 23, 20, saved_hi);
    cedar_reg_set_field(CEDAR_REG_FSW, 28, 27, 0);
    if (!phy->hold_wifi_channel)
        cedar_hw_freq_switch_on(phy);
}

/* ------------------------------------------------------------------ */
/* spec/channel_change.md section 4: synthesiser retune                */
/* ------------------------------------------------------------------ */

/* Step 3: hardware-driven retune. */
static void hw_retune(struct cedar_phy *phy, uint8_t code)
{
    while (cedar_reg_get_field(CEDAR_REG_FST, 31, 31) != 0)
        ;
    cedar_synth_load_channel(phy, code);
    cedar_reg_set_field(CEDAR_REG_FSW, 7, 0, 2u * code);
}

uint16_t cedar_synth_retune(struct cedar_phy *phy, int8_t channel,
                            uint8_t xtal_sel, int16_t freq_offset)
{
    uint8_t code;
    uint16_t freq;

    /* Per-channel data not prepared: the ROM routine does the work. */
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_SYNTH_DATA))
        return cedar_hal_rom61_set_channel_freq(channel, xtal_sel,
                                                freq_offset);

    if (channel >= 1 && channel <= 13) {
        code = (uint8_t)(12 + 5 * (channel - 1));
        freq = (uint16_t)(2412 + 5 * (channel - 1));
    } else if (channel == 14) {
        code = 84;
        freq = 2484;
    } else {
        /* SPEC-GAP: spec/channel_change.md section 4 step 1 says "log
         * an error" without giving the message text or arguments. */
        cedar_hal_log("cedarphy: invalid channel, using channel 1");
        code = 12;
        freq = 2412;
    }

    if (cedar_reg_get_field(CEDAR_REG_BBSEL, 29, 29) == 0)
        cedar_synth_sw_retune(phy, code, freq_offset, xtal_sel);
    else
        hw_retune(phy, code);
    return freq;
}
