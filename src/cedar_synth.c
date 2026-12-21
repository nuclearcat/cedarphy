/*
 * RF synthesiser: getting the local oscillator onto a channel.
 *
 * How the hardware is organised, as far as the specifications have
 * established it (most of this is inferred from use rather than
 * documented):
 *
 * The synthesiser is a fractional-N PLL.  Its VCO appears to run at
 * 4/3 of the carrier (3216 MHz for channel 1) and is tuned coarsely by
 * a switched-capacitor bank, finely by the loop.  All of its settings
 * are written over the internal I2C bus.  Because Bluetooth hops far
 * too fast for software, the chip has a sequencer that can replay a
 * fixed list of eleven I2C writes (divider bytes, VCO capacitor code,
 * latch strobes, receive-tank capacitor codes) on its own, taking the
 * frequency-dependent bytes from a small "frequency memory": one
 * 12-byte record for every MHz from 2400 to 2484.  Initialisation
 * calibrates the VCO at each frequency and fills that memory.
 *
 * A Wi-Fi channel change is then mostly: point the sequencer at
 * another record and pull the trigger.  In detail (software retune):
 * take triggering away from the baseband, fold any change of crystal
 * correction into the stored divider words, copy this channel's record
 * into the channel data registers the sequencer uses in Wi-Fi mode,
 * write the channel code and fire.  Afterwards a comparator in the
 * synthesiser tells whether the VCO's capacitor code, found at init,
 * still suits the chip's present temperature; if not the code is
 * stepped by one and the sequence fired again.
 *
 * When the Bluetooth baseband owns the radio, software only puts the
 * Wi-Fi channel's data in place and the hardware applies it.
 *
 * No calibration runs here.  Until initialisation has filled the
 * frequency memory, tuning falls back to a ROM routine that calibrates
 * on the spot.
 *
 * spec/synthesiser.md (frequency memory and helpers) and
 * spec/channel_change.md sections 4, 5 and 6 (retune sequences,
 * hardware frequency switching).
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* ------------------------------------------------------------------ */
/* Channels and channel codes                                          */
/* ------------------------------------------------------------------ */

/* The sequencer names a frequency by its "channel code": whole MHz
 * above 2400.  Codes 0..84 cover 2400..2484 MHz in 1 MHz steps, which
 * is what Bluetooth needs; Wi-Fi uses fourteen of them. */
#define BAND_BASE_MHZ        2400
#define CHAN1_CENTRE_MHZ     2412   /* channel 1 */
#define CHAN_SPACING_MHZ     5      /* channels 1..13 */
#define CHAN14_CENTRE_MHZ    2484   /* Japan's channel 14, off the grid */
#define CHAN1_CODE           (CHAN1_CENTRE_MHZ - BAND_BASE_MHZ)     /* 12 */
#define CHAN13_CODE          (CHAN1_CODE + 12 * CHAN_SPACING_MHZ)   /* 72 */
#define CHAN14_CODE          (CHAN14_CENTRE_MHZ - BAND_BASE_MHZ)    /* 84 */
#define NUM_CHANNEL_CODES    85u    /* codes 0..84 */

/* The channel command written to the sequencer is twice the code: the
 * code appears to sit in bits [7:1].  What bit 0 selects is unknown
 * (our best guess: a TX or RX variant for Bluetooth). */
#define CHAN_COMMAND(code)   (2u * (code))

/* ------------------------------------------------------------------ */
/* Frequency memory layout                                             */
/* ------------------------------------------------------------------ */

/* Three 32-bit words per channel code, so 255 words and an 8-bit
 * address.  What the synthesiser calibration stores in a record
 * (cedar_cal_synth.c):
 *   word 0 [7:0]    VCO tuning-capacitor code calibrated for this
 *                   frequency
 *   word 0 [15:8]   a second VCO setting: bit 7 set, three bits and a
 *                   nibble read back after the search
 *   word 0 [31:24]  0 after calibration; the tracking below adds its
 *                   steps here too, so it ends up counting the net
 *                   drift since calibration
 *   word 1 [23:0]   fractional-N divider word (see FREQ_CORR below)
 *   word 2 [7:0]    the two receive-tank register bytes as Bluetooth
 *   word 2 [15:8]   wants them: bit 6 and the Wi-Fi code less 5, not
 *                   below 1
 *   word 2 [23:16]  a copy of a baseband PLL register and
 *   word 2 [31:24]  of a register of the block at 0x68; no sequencer
 *                   step uses them
 * Only the parts this file modifies are relied upon. */
#define WORDS_PER_CODE       3u
#define WORD_VCO             0u     /* capacitor code and drift count */
#define WORD_DIVIDER         1u     /* divider word */
#define RECORD_BYTES         12u

#define VCO_CAP_MASK         0x000000ffu   /* word 0: capacitor code */
#define VCO_DRIFT_SHIFT      24            /* word 0: drift count */
#define VCO_KEPT_MASK        0x00ffff00u   /* word 0: left untouched */
#define DIVIDER_MASK         0x00ffffffu   /* word 1: divider word */
#define DIVIDER_KEPT_MASK    0xff000000u   /* word 1: left untouched */

/* ------------------------------------------------------------------ */
/* Channel data: what the sequencer writes in Wi-Fi mode               */
/* ------------------------------------------------------------------ */

/* The source map says, for each sequencer step, where its data byte
 * comes from: 0..15 one of sixteen constants held in the sequencer
 * (software leaves those bytes alone), 16..27 a byte of the selected
 * frequency memory record. */
#define SRC_FIRST_RECORD_BYTE  16u
#define SRC_THIRD_WORD         24u
/* Steps 9 and 10 appear to write the LNA and second-stage tank
 * capacitor registers of the receive front end; the capacitor code is
 * the low nibble, the high nibble holds other fields of the same
 * analogue registers. */
#define STEP_LNA_CAP           9
#define STEP_VGA_CAP           10
#define RX_CAP_NIBBLE          0x0fu
#define RX_KEPT_NIBBLE         0xf0u
#define RX_CAP_MAX             15

/* ------------------------------------------------------------------ */
/* Synthesiser I2C registers used by the tracking                      */
/* ------------------------------------------------------------------ */

#define SYNTH_REG_CTRL         0   /* bit 7: tracking comparator active */
#define SYNTH_CTRL_TRACK_BIT   7
#define SYNTH_REG_TRACK        5   /* comparator verdict: */
#define SYNTH_TRACK_CAP_HIGH   0x02u   /* capacitor code too high */
#define SYNTH_TRACK_CAP_LOW    0x01u   /* capacitor code too low */

/* ------------------------------------------------------------------ */
/* Timing of the software retune                                       */
/* ------------------------------------------------------------------ */

/* After withdrawing a request: appears to let an I2C transfer that had
 * just started finish.  After "start": most likely gives the hardware
 * time to drop the done flag of the previous run. */
#define SEQ_SETTLE_US          2
/* PLL settling time allowed before the comparator is read; unverified,
 * presumably a few loop time constants. */
#define PLL_SETTLE_US          40
/* Bound on capacitor steps per retune.  Twelve steps is far more drift
 * than temperature produces between two channel changes; the bound is
 * there to limit the time (about 45 us per pass). */
#define MAX_LOCK_PASSES        12

/* The level restored when hardware switching is re-enabled: 0x9c is
 * -100 as a signed byte.  What it sets is unknown; our best guess is a
 * receiver level in dBm that a Bluetooth-side step changes. */
#define AGC_LEVEL_RESTORE      0x9cu

/* ------------------------------------------------------------------ */
/* Frequency memory access: spec/synthesiser.md section 1              */
/* ------------------------------------------------------------------ */

/*
 * Select a memory word.  The address shares its register field with
 * the channel command, so the caller must put the channel command back
 * afterwards.
 */
CEDAR_RAM_ALWAYS
void cedar_freq_mem_select(uint8_t addr)
{
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_ADDR, addr);
}

/* Read one memory word: select, then fetch the read data. */
CEDAR_RAM_ALWAYS
uint32_t cedar_freq_mem_read(uint8_t addr)
{
    cedar_freq_mem_select(addr);
    return cedar_hal_reg_read(CEDAR_REG_FREQ_MEM_RDATA);
}

/*
 * Store to the word already selected; it does not select again.  The
 * strobe is raised and lowered with two separate writes, which suggests
 * the memory latches on the edge.
 *
 * A "modify" in the comments below is cedar_freq_mem_read() followed by
 * this: one select, one read, one store.
 */
CEDAR_RAM_ALWAYS
void cedar_freq_mem_store(uint32_t value)
{
    cedar_hal_reg_write(CEDAR_REG_FREQ_MEM_WDATA, value);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MEM_STROBE, 1);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MEM_STROBE, 0);
}

/* Memory address of word 0..2 of the record for a channel code. */
CEDAR_RAM_ALWAYS
static uint8_t record_word_addr(uint8_t code, unsigned word)
{
    return (uint8_t)(WORDS_PER_CODE * code + word);
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 3: RX capacitor codes                   */
/* ------------------------------------------------------------------ */

/*
 * Derive the two receive-tank capacitor codes Wi-Fi uses from the VCO
 * capacitor code of the same frequency.
 *
 * The LNA and the stage after it appear to have tuned (LC) loads that
 * must resonate at the channel frequency.  Their capacitor banks would
 * be built from the same kind of unit capacitor as the VCO's, so the
 * VCO code calibration found already tells how far this chip's
 * capacitors are from nominal.  The two formulas are straight-line
 * fits from the 8-bit VCO code to a 4-bit code; the constants are fit
 * coefficients, not physical quantities (slope about 0.106 and 0.111
 * per VCO step).  "vga" names the second stage loosely: whether it is
 * a VGA or the mixer is not known.
 *
 * synth_cap: VCO capacitor code, 0..255.  Results: 0..15 each.
 */
void cedar_synth_rx_cap_codes(uint8_t synth_cap, uint8_t *lna, uint8_t *vga)
{
    int32_t x = synth_cap;
    /* C division truncates toward zero, as the spec requires. */
    int32_t first = (24 * x - 340) / 227;
    int32_t second = (23 * x + 29) / 207;

    *lna = (uint8_t)cedar_hal_rom11_get_data_sat(first, RX_CAP_MAX, 0);
    *vga = (uint8_t)cedar_hal_rom11_get_data_sat(second, RX_CAP_MAX, 0);
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 2: load per-channel data                */
/* ------------------------------------------------------------------ */

/* Step 1: fetch the record, three words, as twelve little-endian
 * bytes. */
static void read_record(uint8_t code, uint8_t bytes[RECORD_BYTES])
{
    for (unsigned word = 0; word < WORDS_PER_CODE; word++) {
        uint32_t m = cedar_freq_mem_read(record_word_addr(code, word));

        for (unsigned k = 0; k < 4; k++)
            bytes[4 * word + k] = (uint8_t)(m >> (8 * k));
    }
}

/* Step 3: for every step whose source is a record byte, take that
 * byte; steps with a constant source keep what initialisation put in
 * the image. */
static void resolve_step_sources(struct cedar_phy *phy,
                                 const uint8_t bytes[RECORD_BYTES])
{
    for (unsigned i = 0; i < CEDAR_SRC_MAP_LEN; i++) {
        unsigned src = phy->chan_src_map[i];

        if (src < SRC_FIRST_RECORD_BYTE)
            continue;
        if (src < SRC_THIRD_WORD)
            phy->chan_data[i] = bytes[src - SRC_FIRST_RECORD_BYTE];
        else    /* 24 and above wrap within the third word */
            phy->chan_data[i] = bytes[8u + src % 4u];
    }
}

/* Step 5: hand the image to the sequencer, one read-modify-write per
 * byte in ascending order. */
static void write_chan_data(const struct cedar_phy *phy)
{
    for (unsigned i = 0; i < CEDAR_SRC_MAP_LEN; i++) {
        uint32_t reg = CEDAR_REG_CHAN_DATA(i / 4u);
        unsigned lsb = 8u * (i % 4u);

        cedar_reg_set_field(reg, lsb + 7u, lsb, phy->chan_data[i]);
    }
}

/*
 * Put one channel's settings where the sequencer finds them in Wi-Fi
 * mode.  This does in software what the hardware does by itself when
 * Bluetooth hops: resolve each step's data source and deposit the
 * byte.
 *
 * code: channel code, MHz above 2400.
 */
void cedar_synth_load_channel(struct cedar_phy *phy, uint8_t code)
{
    uint8_t bytes[RECORD_BYTES];
    uint8_t lna, vga, t;

    read_record(code, bytes);
    cedar_synth_rx_cap_codes(bytes[0], &lna, &vga);
    resolve_step_sources(phy, bytes);

    /* The record carries Bluetooth's receive capacitor codes; Wi-Fi
     * substitutes its own in the low nibbles. */
    t = (uint8_t)((phy->chan_data[STEP_LNA_CAP] & RX_KEPT_NIBBLE) | lna);
    phy->chan_data[STEP_LNA_CAP] = t;
    /* Deliberate oddity, reproduced from the reference: the high nibble
     * of byte 10 is taken from byte 9, not from byte 10's own previous
     * value.  It looks like a slip, and appears harmless because both
     * analogue registers carry the same high nibble after init. */
    phy->chan_data[STEP_VGA_CAP] = (uint8_t)((t & RX_KEPT_NIBBLE) | vga);

    write_chan_data(phy);
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 4: tuning-capacitor correction          */
/* (runs from IRAM in the original; placement is the target's job)     */
/* ------------------------------------------------------------------ */

/*
 * VCO tracking, one step.
 *
 * The capacitor code calibrated at init most likely goes stale as the
 * chip warms up.  Once the PLL has settled, a window comparator on the VCO
 * control voltage appears to report whether the loop is being held
 * near one end of its range.  If so the code is moved one unit toward
 * the centre.  The caller fires the sequencer again and asks again, so
 * the code walks one unit at a time.
 *
 * The new code is written back into the frequency memory, so the
 * correction sticks for later visits to this channel and for the
 * hardware-driven path, and (for a Wi-Fi channel) into channel data
 * byte 1 so that the next trigger uses it.  Bluetooth tracking passes
 * wifi_channel false: it must not disturb the Wi-Fi channel data.
 *
 * code: channel code.  Returns the direction stepped, -1 or +1, or 0
 * when the comparator is off or content; *cap_out (optional) receives
 * the new capacitor code when a step was taken.
 */
CEDAR_RAM_ALWAYS
int cedar_synth_cap_correct(uint8_t code, bool wifi_channel,
                            uint8_t *cap_out)
{
    uint8_t status, lo, hi;
    uint32_t w;
    int step;

    if (cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                                SYNTH_REG_CTRL, SYNTH_CTRL_TRACK_BIT,
                                SYNTH_CTRL_TRACK_BIT) == 0)
        return 0;

    status = cedar_hal_i2c_read_mask(CEDAR_I2C_SYNTH, CEDAR_I2C_SYNTH_HOST,
                                     SYNTH_REG_TRACK, 7, 0);
    if (status & SYNTH_TRACK_CAP_HIGH)
        step = -1;
    else if (status & SYNTH_TRACK_CAP_LOW)
        step = 1;
    else
        return 0;

    /* Modify word 0: both the code and the drift count take the step,
     * each wrapping within its own byte. */
    w = cedar_freq_mem_read(record_word_addr(code, WORD_VCO));
    lo = (uint8_t)((w & VCO_CAP_MASK) + (uint32_t)step);
    hi = (uint8_t)((w >> VCO_DRIFT_SHIFT) + (uint32_t)step);
    cedar_freq_mem_store((w & VCO_KEPT_MASK) | lo
                         | ((uint32_t)hi << VCO_DRIFT_SHIFT));

    if (cap_out)
        *cap_out = lo;
    if (wifi_channel)
        cedar_reg_set_field(CEDAR_REG_CHAN_DATA(0),
                            CEDAR_CHAN_DATA0_VCO_CAP, lo);
    return step;
}

/* ------------------------------------------------------------------ */
/* spec/synthesiser.md section 5: frequency-offset correction          */
/* ------------------------------------------------------------------ */

/*
 * Convert a frequency offset to divider-word units.
 *
 * The offset appears to be the crystal's error as seen at the carrier,
 * in units of 1/1024 MHz (about 0.98 kHz).  With the VCO at 4/3 of the
 * carrier, one offset unit is 1302 Hz at the VCO, and one unit of the
 * divider word is crystal/65536 there: 610 Hz with a 40 MHz crystal,
 * 397 Hz with 26 MHz, 366 Hz with 24 MHz.  The exact ratios would be
 * 2.13, 3.28 and 3.56; the reference uses 9/4 for 40 MHz and 27/8 for
 * both other crystals, small-integer approximations a few percent off.
 * The offset itself is tens of kHz at most, so the error is of no
 * consequence, and it is reproduced as it is.
 *
 * xtal_sel: 0 = 40 MHz, 1 = 26 MHz, 2 = 24 MHz.
 */
static int16_t freq_corr_target(int16_t freq_offset, uint8_t xtal_sel)
{
    /* The reference shifts arithmetically (>> 2, >> 3); written as a
     * floor division so that it does not depend on how the compiler
     * shifts negative numbers. */
    int32_t product = (xtal_sel == 0 ? 9 : 27) * (int32_t)freq_offset;
    int32_t divisor = xtal_sel == 0 ? 4 : 8;
    int32_t q = product / divisor;

    if (product % divisor < 0)
        q--;
    return (int16_t)q;
}

/* True for the channel codes of the 14 Wi-Fi channels: 12, 17, ... 72
 * and 84. */
static bool is_wifi_channel_code(unsigned code)
{
    if (code == CHAN14_CODE)
        return true;
    return code >= CHAN1_CODE && code <= CHAN13_CODE
           && (code - CHAN1_CODE) % CHAN_SPACING_MHZ == 0;
}

/*
 * Apply the crystal frequency correction to the stored divider words.
 *
 * The correction lives in the frequency memory itself: every record's
 * divider word carries it.  Only the difference from the correction
 * already applied is added, so the routine can be called at any time
 * and costs nothing when the offset has not changed.  It runs before
 * the record is copied out for the sequencer, so the copy is already
 * corrected.
 *
 * With "Wi-Fi channels only" set (most likely when Bluetooth is not in
 * use and only those records were calibrated) just the fourteen Wi-Fi
 * records are touched, otherwise all 85.
 *
 * freq_offset: units of 1/1024 MHz at the carrier, positive tunes
 * higher (the unit is inferred, see above).
 */
void cedar_synth_freq_correct(struct cedar_phy *phy, int16_t freq_offset,
                              uint8_t xtal_sel)
{
    int16_t target = freq_corr_target(freq_offset, xtal_sel);
    uint32_t diff;

    if (target == phy->freq_corr_applied)
        return;
    diff = (uint32_t)(int32_t)(target - phy->freq_corr_applied);

    for (unsigned code = 0; code < NUM_CHANNEL_CODES; code++) {
        uint8_t addr = record_word_addr((uint8_t)code, WORD_DIVIDER);
        uint32_t w;

        /* The flag is consulted on every pass, as in the reference. */
        if (phy->wifi_channels_only && !is_wifi_channel_code(code))
            continue;
        w = cedar_freq_mem_read(addr);
        /* Deliberate oddity, reproduced from the reference: the sum is
         * not masked to 24 bits before the OR, so a carry or borrow
         * would spill into the top byte.  In practice the top byte is
         * 0 and the divider word is far from either end, so neither
         * can happen. */
        cedar_freq_mem_store(((w & DIVIDER_MASK) + diff)
                             | (w & DIVIDER_KEPT_MASK));
    }
    phy->freq_corr_applied = target;
}

/* ------------------------------------------------------------------ */
/* spec/channel_change.md section 6: hardware frequency switching      */
/* ------------------------------------------------------------------ */

/*
 * Stop the baseband from triggering the sequencer (exported as
 * phy_dis_hw_set_freq).
 *
 * This appears to be needed before software uses the sequencer or the
 * shared I2C masters by hand.  It first waits until no hardware-triggered switch is in
 * flight, or until it sees that software itself has a request pending,
 * then sets the inhibit and withdraws any pending request.  There is
 * no timeout: a stuck sequencer would hang here, as it would in the
 * reference.
 */
CEDAR_RAM_ALWAYS
void cedar_hw_freq_switch_off(void)
{
    /* Read the status; only if still busy read the control word. */
    for (;;) {
        if (cedar_reg_get_field(CEDAR_REG_SEQ_STATUS, CEDAR_SEQ_BUSY) == 0)
            break;
        if (cedar_reg_get_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START) == 1)
            break;
    }
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_HW_INHIBIT, 1);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    cedar_hal_delay_us(SEQ_SETTLE_US);
}

/*
 * Give triggering back to the baseband (exported as
 * phy_en_hw_set_freq), unless Bluetooth-side code has asked for it to
 * stay off.  The last write restores a receiver level to -100; why it
 * needs restoring here is not known.
 */
CEDAR_RAM_ALWAYS
void cedar_hw_freq_switch_on(struct cedar_phy *phy)
{
    if (!phy->keep_hw_switch_off)
        cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_HW_INHIBIT, 0);
    cedar_reg_set_field(CEDAR_REG_AGC_LEVEL, CEDAR_AGC_LEVEL_VALUE,
                        AGC_LEVEL_RESTORE);
}

/* ------------------------------------------------------------------ */
/* spec/channel_change.md section 5: software retune                   */
/* ------------------------------------------------------------------ */

/*
 * Wait for the sequence to finish.  Read the control word: done if the
 * done flag is up.  Otherwise read it again: done if the start bit has
 * dropped (hardware that clears the request itself).  Two reads per
 * pass, exactly as the reference does; no timeout.
 */
CEDAR_RAM_ALWAYS
void cedar_synth_wait_sequence_done(void)
{
    for (;;) {
        if (cedar_reg_get_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_DONE) == 1)
            break;
        if (cedar_reg_get_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START) == 0)
            break;
    }
}

/*
 * Fire the sequence and trim the VCO until it sits comfortably.
 *
 * Each pass: trigger, wait for the I2C writes to go out, let the PLL
 * settle, then ask the comparator.  Stop when no step was needed, when
 * the direction reverses (the code is hunting between two neighbours),
 * or after MAX_LOCK_PASSES.
 */
static void lock_loop(uint8_t code)
{
    int prev = 0;

    for (int pass = 0; pass < MAX_LOCK_PASSES; pass++) {
        int dir;

        cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 1);
        cedar_hal_delay_us(SEQ_SETTLE_US);
        cedar_synth_wait_sequence_done();
        cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
        cedar_hal_delay_us(PLL_SETTLE_US);
        dir = cedar_synth_cap_correct(code, true, NULL);
        if (dir == 0 || dir == -prev)
            break;
        prev = dir;
    }
}

/*
 * Retune with software driving the sequencer: the normal path when
 * Bluetooth is not in charge of the radio.
 *
 * code: channel code (MHz above 2400); freq_offset: crystal correction
 * in 1/1024 MHz; xtal_sel: 0, 1, 2 for 40, 26, 24 MHz.
 */
void cedar_synth_sw_retune(struct cedar_phy *phy, uint8_t code,
                           int16_t freq_offset, uint8_t xtal_sel)
{
    uint32_t saved_timing_a, saved_timing_b;

    /* Tells the background capacitor tracking to keep its hands off
     * the sequencer meanwhile. */
    phy->sw_retune_active = 1;

    /* The two timing fields are zeroed while software steps the
     * sequencer by hand and put back afterwards.  One read of the
     * control word for each, as in the reference. */
    saved_timing_a = cedar_reg_get_field(CEDAR_REG_SEQ_CTRL,
                                         CEDAR_SEQ_TIMING_A);
    saved_timing_b = cedar_reg_get_field(CEDAR_REG_SEQ_CTRL,
                                         CEDAR_SEQ_TIMING_B);

    cedar_hw_freq_switch_off();
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MODE,
                        CEDAR_SEQ_MODE_WIFI);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_A, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_B, 0);

    /* Correct the stored divider words first, so the record copied out
     * next is already corrected.  Both use the address field, so the
     * channel command is written last. */
    cedar_synth_freq_correct(phy, freq_offset, xtal_sel);
    cedar_synth_load_channel(phy, code);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_ADDR,
                        CHAN_COMMAND(code));

    lock_loop(code);

    phy->sw_retune_active = 0;
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_A,
                        saved_timing_a);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_B,
                        saved_timing_b);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MODE,
                        CEDAR_SEQ_MODE_MEMORY);
    /* Bluetooth-side code may have pinned the radio to the Wi-Fi
     * channel; then hopping must not be re-enabled behind its back. */
    if (!phy->hold_wifi_channel)
        cedar_hw_freq_switch_on(phy);
}

/* ------------------------------------------------------------------ */
/* spec/channel_change.md section 4: synthesiser retune                */
/* ------------------------------------------------------------------ */

/*
 * Retune while the Bluetooth baseband drives channel selection: wait
 * for any hop in progress, put the Wi-Fi channel's data in place and
 * leave the channel command; the sequencer applies it when the radio
 * is next given to Wi-Fi.  The status is polled with no delay and no
 * timeout, as in the reference.
 */
static void hw_retune(struct cedar_phy *phy, uint8_t code)
{
    while (cedar_reg_get_field(CEDAR_REG_SEQ_STATUS, CEDAR_SEQ_BUSY) != 0)
        ;
    cedar_synth_load_channel(phy, code);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_ADDR,
                        CHAN_COMMAND(code));
}

/*
 * Tune the synthesiser to a Wi-Fi channel.
 *
 * channel: 1..14 (for a 40 MHz channel, the centre channel);
 * xtal_sel: 0, 1, 2 for a 40, 26, 24 MHz crystal; freq_offset: crystal
 * correction in 1/1024 MHz at the carrier.  Returns the centre
 * frequency in MHz.
 */
uint16_t cedar_synth_retune(struct cedar_phy *phy, int8_t channel,
                            uint8_t xtal_sel, int16_t freq_offset)
{
    uint8_t code;
    uint16_t freq;

    /* The frequency memory has no calibrated records yet (during
     * init): the ROM routine tunes and calibrates in one go. */
    if (!(phy->cal.done_flags & CEDAR_CAL_FLAG_SYNTH_DATA))
        return cedar_hal_rom61_set_channel_freq(channel, xtal_sel,
                                                freq_offset);

    if (channel >= 1 && channel <= 13) {
        code = (uint8_t)(CHAN1_CODE + CHAN_SPACING_MHZ * (channel - 1));
        freq = (uint16_t)(CHAN1_CENTRE_MHZ
                          + CHAN_SPACING_MHZ * (channel - 1));
    } else if (channel == 14) {
        code = CHAN14_CODE;
        freq = CHAN14_CENTRE_MHZ;
    } else {
        /* SPEC-GAP: spec/channel_change.md section 4 step 1 says "log
         * an error" without giving the message text or arguments. */
        cedar_hal_log("cedarphy: invalid channel, using channel 1");
        code = CHAN1_CODE;
        freq = CHAN1_CENTRE_MHZ;
    }

    if (cedar_reg_get_field(CEDAR_REG_BB_OWNER, CEDAR_BB_OWNER_BT) == 0)
        cedar_synth_sw_retune(phy, code, freq_offset, xtal_sel);
    else
        hw_retune(phy, code);
    return freq;
}
