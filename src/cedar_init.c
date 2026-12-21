/*
 * Bring-up: the init entry point, wake and close.
 *
 * register_chipv7_phy is called once per power-up with the board's
 * init data and the calibration data the firmware keeps in flash.  It
 * decides whether the stored calibration can be used, runs the two
 * halves of the hardware init and leaves the radio tuned and
 * receiving.  Every later call, and phy_wakeup_init, only redoes the
 * part of that work the hardware forgets while the RF is closed;
 * phy_close_rf is the way down.
 *
 * Also here: the hold put on the MAC around a channel change while it
 * may be transmitting, and the forced crystal frequency correction a
 * board can ask for in its init data.
 *
 * spec/init_entry.md, spec/init_overview.md sections 1, 5 and 6,
 * spec/cal_data.md section 6.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_hooks.h"
#include "cedar_reg.h"

/* Calibration modes (esp_phy_calibration_mode_t): 0 partial, 1 none,
 * 2 and above full. */
#define CAL_MODE_PARTIAL   0u
#define CAL_MODE_NONE      1u
#define CAL_MODE_FULL      2u

/* Flags a calibrating run starts from.  Bit 3 is set in advance
 * because the synthesiser calibration fills the frequency memory
 * itself; a partial calibration also keeps what bit 21 stands for. */
#define FLAGS_FULL         CEDAR_CAL_FLAG_FREQ_MEM
#define FLAGS_PARTIAL      (CEDAR_CAL_FLAG_FREQ_MEM | CEDAR_CAL_FLAG_NOISE)

/* Where the frequency memory image starts in the calibration data. */
#define CAL_DATA_RECORDS   12u

/* Detector offsets, 0.25 dB: 72.0 normally, 78.0 with the second
 * detector option of the init data. */
#define PWDET_OFFSET_NORMAL  0x120u
#define PWDET_OFFSET_OPTION  0x138u

/* Channel change "keep the bandwidth". */
#define BW_CFG_KEEP        10u

/* The forced frequency offset of the init data is in steps of 8 units
 * of 1/1024 MHz, about 7.8 kHz. */
#define FORCED_OFFSET_STEP 8

/* Transmitter and receiver both held off (spec/tx_power.md 7). */
#define TXRX_OFF_BOTH      0xau

#define MAC_BUSY_POLL_US   2u

#define FREQ_CH1_MHZ       2412u
#define FREQ_CH14_MHZ      2484u
#define FREQ_SPACING_MHZ   5

/* ------------------------------------------------------------------ */
/* MAC protection                                                     */
/* ------------------------------------------------------------------ */

/* Wait until the MAC reports no transmission in progress.  There is no
 * time-out: a MAC that never goes idle hangs here, as in the
 * reference. */
static void mac_wait_idle(void)
{
    while (cedar_hal_reg_read(CEDAR_REG_MAC_PROTECT)
           & CEDAR_MAC_PROTECT_BUSY)
        cedar_hal_delay_us(MAC_BUSY_POLL_US);
}

/*
 * Keep the MAC from transmitting: first one protection bit, then all
 * of them, each time waiting for the transmitter to go idle; then hold
 * the receiver.
 *
 * spec/init_entry.md section 3.2.
 */
void cedar_mac_protect_on(void)
{
    uint32_t v;

    v = cedar_hal_reg_read(CEDAR_REG_MAC_PROTECT);
    cedar_hal_reg_write(CEDAR_REG_MAC_PROTECT, v | CEDAR_MAC_PROTECT_FIRST);
    mac_wait_idle();
    v = cedar_hal_reg_read(CEDAR_REG_MAC_PROTECT);
    cedar_hal_reg_write(CEDAR_REG_MAC_PROTECT, v | CEDAR_MAC_PROTECT_ALL);
    mac_wait_idle();
    cedar_rom2_disable_agc();
}

/* Release the receiver, then the MAC (section 3.3). */
void cedar_mac_protect_off(void)
{
    uint32_t v;

    cedar_rom3_enable_agc();
    v = cedar_hal_reg_read(CEDAR_REG_MAC_PROTECT);
    cedar_hal_reg_write(CEDAR_REG_MAC_PROTECT, v & ~CEDAR_MAC_PROTECT_ALL);
}

/*
 * Channel change for a MAC that is running: the plain channel change
 * with the MAC held off around it.  A MAC that stops itself calls
 * cedar_set_channel() directly.
 *
 * spec/init_entry.md section 3.4.
 */
void cedar_set_channel_protected(struct cedar_phy *phy, uint8_t channel,
                                 uint8_t bw_cfg)
{
    cedar_mac_protect_on();
    cedar_set_channel(phy, channel, bw_cfg);
    cedar_mac_protect_off();
}

/* ------------------------------------------------------------------ */
/* Frequency offset                                                   */
/* ------------------------------------------------------------------ */

/*
 * Baseband side of a crystal frequency correction.
 *
 * The baseband clock comes from the same crystal as the carrier, so
 * its error is the same number of ppm; the ROM routine sets the TX
 * resampler and the receivers' corrections accordingly.  The two
 * fields written afterwards go with it; their meaning is not known.
 *
 * spec/init_entry.md section 4.2.
 */
CEDAR_RAM_WAKE
static void freq_offset_baseband(struct cedar_phy *phy)
{
    cedar_hal_rom62_phy_freq_correct(true, phy->freq_offset);
    cedar_reg_set_field(CEDAR_REG_TX_FILTER, CEDAR_TX_FILTER_OFFSET_MODE, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_TX_LEAD, CEDAR_SEQ_TX_LEAD_VALUE, 200);
}

/*
 * Apply a crystal frequency correction on the current channel.
 *
 * offset: 1/1024 MHz at the carrier.  A correction forced by the init
 * data is added to it.  The synthesiser is retuned, which rewrites
 * its divider words with the correction; this is not a channel
 * change: no receiver gating, no baseband reset, no per-channel
 * settings.
 *
 * The bandwidth is applied again at the end, most likely because its
 * TX delay step depends on a bit the baseband side has just changed.
 * As a side effect the two delay fields end up with the bandwidth's
 * values instead of the ones the correction wrote; the reference
 * behaves the same.
 *
 * spec/init_entry.md section 4.1.
 */
void cedar_apply_freq_offset(struct cedar_phy *phy, int16_t offset)
{
    uint32_t key = cedar_hal_enter_critical();

    phy->freq_offset = offset;
    if (phy->board.force_freq_offset_en != 0)
        phy->freq_offset = (int16_t)(offset + FORCED_OFFSET_STEP
                                     * phy->board.force_freq_offset);
    freq_offset_baseband(phy);
    (void)cedar_synth_retune(phy, phy->cal.channel, phy->board.xtal_sel,
                             phy->freq_offset);
    cedar_bw_apply(phy, phy->cal.bw_cfg);

    cedar_hal_exit_critical(key);
}

/* ------------------------------------------------------------------ */
/* Wake and close                                                     */
/* ------------------------------------------------------------------ */

/*
 * Centre frequency of a Wi-Fi channel in MHz.  Channels outside 1..14
 * are a caller's error; they are logged and treated as channel 1,
 * except that negative numbers run through the formula unnoticed, as
 * in the reference.
 *
 * spec/init_entry.md section 5.3.
 */
CEDAR_RAM_ALWAYS
static uint16_t channel_to_mhz(int8_t channel)
{
    if (channel == 0 || channel > 14) {
        cedar_hal_printf("cedarphy: invalid channel %d, using channel 1\n",
                         (int)channel);
        return FREQ_CH1_MHZ;
    }
    if (channel == 14)
        return FREQ_CH14_MHZ;
    return (uint16_t)(FREQ_CH1_MHZ + FREQ_SPACING_MHZ * (channel - 1));
}

/*
 * Put the current channel back after a wake.
 *
 * The frequency memory, the gain memory, the sequencer's configuration
 * and the channel data registers appear to survive a close; the
 * baseband's registers do not.  So the sequencer is asked to replay
 * the channel from what it still holds (one software-started run in
 * "Wi-Fi channel" mode), and the per-channel baseband settings are
 * written again while it works.  Compared with a channel change there
 * is no receiver gating (the caller holds the radio off), no reload of
 * the channel data, no tracking pass and no baseband reset.
 *
 * spec/init_entry.md section 5.2.
 */
CEDAR_RAM_WAKE
static void channel_registers_restore(struct cedar_phy *phy)
{
    int8_t c = phy->cal.channel;
    uint16_t freq = channel_to_mhz(c);
    uint8_t code = (uint8_t)(2 * (freq - 2400));
    uint32_t timing_a, timing_b;

    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MODE,
                        CEDAR_SEQ_MODE_WIFI);
    timing_a = cedar_reg_get_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_A);
    timing_b = cedar_reg_get_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_B);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_A, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_B, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_ADDR, code);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 1);

    /* While the sequencer runs.  The frequency is looked up a second
     * time, so a bad channel is logged twice. */
    freq = channel_to_mhz(c);
    (void)cedar_rom25_spur_coef_cfg(phy, c, freq, phy->cal.bw_cfg);
    cedar_rom33_set_noise_floor(phy, phy->cal.rx_noise);
    cedar_rx_gain_compensate(phy, 0);
    cedar_rom91_set_txcap_reg(phy->cal.tx_cap, (uint8_t)c);

    cedar_synth_wait_sequence_done();
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    cedar_bw_apply(phy, phy->cal.bw_cfg);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_A, timing_a);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_TIMING_B, timing_b);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MODE,
                        CEDAR_SEQ_MODE_MEMORY);

    /* The synthesiser words in the frequency memory still carry a
     * forced correction; only its baseband side was lost. */
    if (phy->board.force_freq_offset_en != 0)
        freq_offset_baseband(phy);
}

/* What "Wi-Fi is not used" asks for (phy_init_param_set before init):
 * the same as phy_wifi_enable_set(0). */
CEDAR_RAM_WAKE
static void apply_init_option(struct cedar_phy *phy)
{
    if (phy->init_option != 0)
        cedar_reg_set_field(CEDAR_REG_AGC_HOLD, CEDAR_AGC_WIFI_RX_IDLE, 3);
}

/*
 * phy_wakeup_init: bring the radio back after phy_close_rf.
 *
 * Only valid after one complete init.  Transmitter and receiver are
 * held off while the analogue blocks get their supplies, clocks and
 * I2C defaults back, the baseband its registers and the sequencer its
 * channel.
 *
 * spec/init_entry.md section 5.1.
 */
CEDAR_RAM_WAKE
void cedar_phy_wakeup_init(struct cedar_phy *phy)
{
    uint32_t key = cedar_hal_enter_critical();

    phy->initialised = true;
    phy->keep_hw_switch_off = 1;
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_OFF,
                        TXRX_OFF_BOTH);
    cedar_hw_freq_switch_off();
    cedar_i2c_master_reset();
    cedar_rf_power_up(true);
    cedar_i2c_defaults(phy);
    cedar_init_registers(phy);
    channel_registers_restore(phy);
    cedar_reg_set_field(CEDAR_REG_TXRX_FORCE, CEDAR_TXRX_FORCE_OFF, 0);
    /* A read of the divider block whose value is not used; perhaps a
     * dummy access before hardware switching resumes. */
    (void)cedar_hal_i2c_read(CEDAR_I2C_DIVIDER, CEDAR_I2C_DIVIDER_HOST, 0);
    cedar_agc_enable();
    phy->initialised = false;
    phy->keep_hw_switch_off = 0;
    cedar_hw_freq_switch_on(phy);
    apply_init_option(phy);

    cedar_hal_exit_critical(key);
}

/*
 * phy_close_rf: switch the radio off.
 *
 * A last noise floor reading is stored for the next wake, the receiver
 * is stopped, the baseband disabled, one word of the parallel bus
 * forced to 0 (which appears to switch off an analogue stage the gain
 * memory would leave on), and the supplies of the RF blocks' control
 * interfaces are removed.
 *
 * spec/init_entry.md section 6.
 */
CEDAR_RAM_ALWAYS
void cedar_phy_close_rf(struct cedar_phy *phy)
{
    uint32_t key = cedar_hal_enter_critical();
    uint32_t v;

    cedar_noise_check_loop(phy, 1, 1);
    cedar_agc_disable();
    cedar_reg_set_field(CEDAR_REG_WIFI_BB_CFG, CEDAR_BB_CFG_ENABLE, 0);
    cedar_rom48_pbus_debugmode();
    cedar_rom46_pbus_force_test(1, 1, 0);
    cedar_hal_rom49_pbus_workmode();
    v = cedar_hal_reg_read(CEDAR_REG_RTC_ANA_CONF);
    cedar_hal_reg_write(CEDAR_REG_RTC_ANA_CONF,
                        v & CEDAR_RTC_ANA_IF_POWER_OFF_MASK);
    cedar_hal_set_xpd_sar(false);

    cedar_hal_exit_critical(key);
}

/* ------------------------------------------------------------------ */
/* The entry point                                                    */
/* ------------------------------------------------------------------ */

/*
 * register_chipv7_phy.
 *
 * init_data: the 128 bytes of board data, or null.
 * cal_data: the 1904-byte calibration data block; read, and in the
 * calibrating modes rewritten.
 * cal_mode: 0 partial, 1 none, 2.. full; only the low 8 bits count.
 *
 * Returns 1 when cal_data now holds results the firmware should store
 * (a calibration ran and either the stored block was unusable or the
 * new results differ from it), else 0.
 *
 * Stored results are either all trusted or all discarded: a block
 * whose checksum does not fit turns "none" and "partial" into a full
 * calibration.
 *
 * On any call after the first complete one, and with null init data,
 * this is phy_wakeup_init.  (With null init data before a first init
 * the reference runs wake on an unprepared chip and crashes; here the
 * call does nothing.)
 *
 * spec/init_entry.md section 1.
 */
int cedar_register_chipv7_phy(struct cedar_phy *phy, const uint8_t *init_data,
                              uint8_t *cal_data, int cal_mode)
{
    uint8_t mode = (uint8_t)cal_mode;
    uint8_t reference[CEDAR_SAVED_BLOCK_LEN];
    bool use_stored, calibrate;
    uint32_t old;
    int chk, ret;

    /* A left-over time stamp: the MAC's microsecond counter is read
     * and the value dropped. */
    (void)cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER);

    if (init_data == NULL || phy->reentry) {
        if (phy->reentry)
            cedar_phy_wakeup_init(phy);
        return 0;
    }

    /* These two bracket the whole of init: while they are set the I2C
     * accessors do not pause the channel sequencer themselves and
     * nothing re-enables it. */
    phy->initialised = true;
    phy->keep_hw_switch_off = 1;
    cedar_hal_rom_table_install();
    cedar_rf_digital_reset();

    /* The sequencer shares the I2C masters with software: stop it,
     * withdraw any pending software start, reset the masters. */
    cedar_hw_freq_switch_off();
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    cedar_i2c_master_reset();

    chk = cedar_cal_data_check(true, cal_data, init_data);
    use_stored = mode < CAL_MODE_FULL;
    if (use_stored && chk) {
        use_stored = false;
        mode = CAL_MODE_FULL;
        calibrate = true;
    } else {
        calibrate = mode != CAL_MODE_NONE;
    }
    if (!chk && calibrate) {
        cedar_cal_data_reference(cal_data, reference);
        /* Without effect: every path below stores the whole word
         * before anything reads it. */
        phy->cal.done_flags = 0;
    }

    cedar_parse_init_data(phy, init_data);
    phy->pwdet_offset = phy->board.pwdet_option == 1 ? PWDET_OFFSET_OPTION
                                                     : PWDET_OFFSET_NORMAL;
    phy->max_power = (int8_t)phy->board.target_power[0];

    if (use_stored)
        cedar_cal_data_restore(phy, cal_data);

    old = phy->cal.done_flags;
    phy->cal.done_flags = old & ~CEDAR_CAL_FLAGS_VOLATILE;
    if (mode == CAL_MODE_PARTIAL)
        phy->cal.done_flags = FLAGS_PARTIAL;
    else if (mode >= CAL_MODE_FULL)
        phy->cal.done_flags = FLAGS_FULL;
    else if (old & CEDAR_CAL_FLAG_SYNTH_DATA)
        cedar_freq_mem_reload(phy, cal_data + CAL_DATA_RECORDS);
    else
        phy->cal.done_flags = (old & ~CEDAR_CAL_FLAGS_VOLATILE)
                              | CEDAR_CAL_FLAG_FREQ_MEM;

    cedar_init_rf_half(phy);
    cedar_init_bb_half(phy);

    if (calibrate) {
        if (!chk)
            ret = cedar_cal_run_compare(phy, reference) != 0;
        else
            ret = 1;
        cedar_cal_run_export(phy, cal_data);
        (void)cedar_cal_data_check(false, cal_data, init_data);
    } else {
        ret = chk;
    }

    /* A second tune, to the channel the init has just tuned to (the
     * stored channel is gone by now), this time keeping the bandwidth. */
    if (use_stored)
        cedar_set_channel(phy, (uint8_t)phy->cal.channel, BW_CFG_KEEP);
    if (phy->board.force_freq_offset_en != 0)
        cedar_apply_freq_offset(phy, 0);

    (void)cedar_hal_i2c_read(CEDAR_I2C_DIVIDER, CEDAR_I2C_DIVIDER_HOST, 0);

    /* The temperature the power and frequency tracking refer to, and
     * the starting point of the Bluetooth side's own tracking. */
    phy->ref_temp_code = cedar_temp_read();
    phy->temp_code_at_init = phy->ref_temp_code;

    phy->initialised = false;
    phy->keep_hw_switch_off = 0;
    phy->reentry = true;
    cedar_hw_freq_switch_on(phy);
    cedar_agc_enable();
    apply_init_option(phy);
    return ret;
}
