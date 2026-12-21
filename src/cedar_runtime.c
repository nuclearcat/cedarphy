/*
 * Run-time entry points: the small services the MAC, the Bluetooth
 * controller and the ESP-IDF glue call between channel changes.
 *
 *  - noise floor tracking and readout
 *  - baseband watchdog interrupt control
 *  - antenna selection
 *  - holding the radio on the Wi-Fi channel for Bluetooth-side code
 *  - long-range mode off, receiver enable, init option
 *  - version information
 *  - TX power ceiling, set and read back
 *  - receiver sensitivity
 *
 * Every function here takes the state first, used or not, so that all
 * entry points have one shape.  Units: power and noise in 0.25 dBm
 * unless a comment says otherwise.
 *
 * spec/runtime.md; section numbers below refer to it.
 * Written from the specifications in spec/.
 */
#include <string.h>
#include "cedar_phy.h"
#include "cedar_reg.h"
#include "cedar_hal.h"

/* ------------------------------------------------------------------ */
/* Section 1: noise floor                                              */
/* ------------------------------------------------------------------ */

/* The noise fields are 10-bit two's complement numbers that are
 * always negative in practice; the reference extends the sign by
 * subtracting 1024, which would be wrong for a non-negative field
 * value.  We do the same. */
#define NOISE_FIELD_BIAS        1024

/* A raw reading is accepted as noise only inside this window of field
 * values, -100.75 to -85.25 dBm.  Anything else most likely means a
 * frame was on the air or the measurement had not finished. */
#define NOISE_RAW_MIN           621
#define NOISE_RAW_MAX           683

/* Limits of the noise floor itself, -98 and -88 dBm: the same ones the
 * noise floor setter applies. */
#define NOISE_MIN               (-392)
#define NOISE_MAX               (-352)

/* A reading more than this far below the estimate (4 dB) pulls the
 * estimate down by a fixed step (3 dB) instead of by averaging. */
#define NOISE_FAST_DROP_WINDOW  16
#define NOISE_FAST_DROP_STEP    12

/* The receiver is given a new noise floor only when the estimate has
 * moved more than this (1 dB) from the one in force. */
#define NOISE_HYSTERESIS        4

/* Alternate mapping: estimates from this value up are replaced by the
 * midpoint between the estimate and -96 dBm (-384). */
#define NOISE_ALT_KNEE          (-383)
#define NOISE_ALT_ANCHOR        (-384)

/* Division by four rounding toward minus infinity, written out
 * because C leaves the right shift of a negative number to the
 * implementation. */
static int floor_div4(int v)
{
    return v >= 0 ? v / 4 : -((-v + 3) / 4);
}

/*
 * The noise floor the receiver currently assumes, in 0.25 dBm
 * (-1024..-1).  The MAC reads it after a noise check to report it.
 *
 * Section 1.1.
 */
int cedar_read_hw_noisefloor(struct cedar_phy *phy)
{
    (void)phy;
    return (int)cedar_reg_get_field(CEDAR_REG_NOISE_FLOOR,
                                    CEDAR_NOISE_FLOOR_VALUE)
           - NOISE_FIELD_BIAS;
}

/*
 * Move the smoothed estimate toward a new reading m (already clamped).
 *
 * The filter is deliberately lopsided.  A reading above the estimate
 * moves it a quarter of the way up; a reading below moves it three
 * quarters of the way down, or a flat 3 dB when it is more than 4 dB
 * below.  Interference can only raise a reading, so a low reading is
 * believed quickly and a high one slowly.
 *
 * The "+ 1" before the division is the rounding the reference uses
 * for negative sums, which is all that can occur while the estimate
 * is a real noise level.  An equal reading leaves the estimate alone
 * (it is not even stored again).
 */
static void noise_estimate_update(struct cedar_cal *cal, int m)
{
    int p = cal->noise_est;

    if (p < m)
        cal->noise_est = (int16_t)floor_div4(3 * p + m + 1);
    else if (p == m)
        return;
    else if (m >= p - NOISE_FAST_DROP_WINDOW)
        cal->noise_est = (int16_t)floor_div4(3 * m + p + 1);
    else
        cal->noise_est = (int16_t)(p - NOISE_FAST_DROP_STEP);
}

/*
 * Derive the noise floor from the estimate.  Returns false when the
 * floor in force is close enough and nothing is to be done.
 *
 * The alternate mapping is selected by a flag that nothing in this
 * code sets; our best guess is that the vendor's MAC raises it while
 * scanning to get a more conservative floor.  It has no hysteresis.
 */
static bool noise_floor_from_estimate(struct cedar_phy *phy)
{
    int est = phy->cal.noise_est;
    int nf = phy->cal.rx_noise;

    if (phy->alt_noise_mapping != 0) {
        if (est < NOISE_ALT_KNEE)
            phy->cal.rx_noise = (int16_t)est;
        else    /* C division truncates toward zero, as required */
            phy->cal.rx_noise = (int16_t)((est + NOISE_ALT_ANCHOR) / 2);
        return true;
    }
    if (nf + NOISE_HYSTERESIS < est || est < nf - NOISE_HYSTERESIS) {
        phy->cal.rx_noise = (int16_t)est;
        return true;
    }
    return false;
}

/*
 * One step of noise floor tracking; the MAC calls it periodically
 * while associated.
 *
 * The hardware measures noise by itself.  Here the measurement is
 * gated off, the estimator restarted, the last result read, and the
 * gate opened again; the reading then feeds a smoothing filter and,
 * through a 1 dB hysteresis, the receiver's noise floor.  The roles
 * given to the gate, arm and restart bits are a best guess; their
 * order is what is established.
 *
 * enable: not used (most likely a leftover of an older interface).
 * update: zero keeps the bookkeeping but does not touch the receiver.
 *         Only its low eight bits count.
 *
 * Section 1.2.
 */
void cedar_noise_check_loop(struct cedar_phy *phy, int enable, int update)
{
    uint32_t raw;
    int meas;

    (void)enable;

    cedar_reg_set_field(CEDAR_REG_NOISE_GATE, CEDAR_NOISE_GATE_OPEN, 0);
    cedar_reg_set_field(CEDAR_REG_NOISE_ARM, CEDAR_NOISE_ARM_BIT, 1);
    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, CEDAR_NOISE_FLOOR_RESTART,
                        1);
    cedar_reg_set_field(CEDAR_REG_NOISE_FLOOR, CEDAR_NOISE_FLOOR_RESTART,
                        0);

    raw = cedar_reg_get_field(CEDAR_REG_NOISE_MEASURED,
                              CEDAR_NOISE_MEASURED_VALUE);
    meas = (int)raw - NOISE_FIELD_BIAS;
    phy->last_noise_meas = (int16_t)meas;

    if (raw >= NOISE_RAW_MIN && raw <= NOISE_RAW_MAX) {
        int m = meas;

        if (m < NOISE_MIN)
            m = NOISE_MIN;
        else if (m > NOISE_MAX)
            m = NOISE_MAX;
        noise_estimate_update(&phy->cal, m);

        if (noise_floor_from_estimate(phy) && (update & 0xff) != 0)
            cedar_rom33_set_noise_floor(phy, phy->cal.rx_noise);
    }

    cedar_reg_set_field(CEDAR_REG_NOISE_GATE, CEDAR_NOISE_GATE_OPEN, 1);
}

/* ------------------------------------------------------------------ */
/* Section 2: baseband watchdog                                        */
/* ------------------------------------------------------------------ */

/*
 * The baseband appears to have a watchdog on its receive state
 * machine.  The MAC enables its interrupt at radio setup and
 * acknowledges it from its handler.
 *
 * enable: only bit 0 counts, so 2 disables.
 *
 * Section 2.1.
 */
CEDAR_RAM_ALWAYS
void cedar_bb_wdt_int_enable(struct cedar_phy *phy, uint8_t enable)
{
    (void)phy;
    cedar_reg_set_field(CEDAR_REG_BB_WDT_INT, CEDAR_BB_WDT_INT_ENABLE,
                        enable & 1u);
}

/*
 * bb_wdt_get_status: a status word of the baseband, read as it is.
 * The MAC's interrupt handler fetches it when the watchdog fires,
 * before it acknowledges; it is most likely a snapshot of the receive
 * state machine at the moment it hung.  No bit of it is interpreted
 * here.
 *
 * spec/standalone.md 1.4.1.
 */
CEDAR_RAM_ALWAYS
uint32_t cedar_bb_wdt_get_status(struct cedar_phy *phy)
{
    (void)phy;
    return cedar_hal_reg_read(CEDAR_REG_BB_OWNER);
}

/* Acknowledge a pending watchdog interrupt.  Section 2.2. */
CEDAR_RAM_ALWAYS
void cedar_bb_wdt_timeout_clear(struct cedar_phy *phy)
{
    (void)phy;
    cedar_reg_set_field(CEDAR_REG_BB_WDT_INT, CEDAR_BB_WDT_INT_ACK, 1);
}

/*
 * Let the watchdog reset the baseband by itself, or not.  Used only
 * while the radio is held on the Wi-Fi channel; our best guess at the
 * reason is that with hopping inhibited the next hop no longer clears
 * a stuck receive state machine.
 *
 * Section 2.3.
 */
CEDAR_RAM_ALWAYS
static void bb_wdt_reset_enable(uint8_t on)
{
    cedar_reg_set_field(CEDAR_REG_BB_WDT_RESET, CEDAR_BB_WDT_RESET_EN_A,
                        on & 1u);
    cedar_reg_set_field(CEDAR_REG_BB_WDT_INT, CEDAR_BB_WDT_RESET_EN_B,
                        on & 1u);
}

/* ------------------------------------------------------------------ */
/* Section 3: antenna selection                                        */
/* ------------------------------------------------------------------ */

/*
 * The antenna arguments below are not antenna numbers.  They are the
 * 4-bit patterns for the external antenna-switch lines that the
 * public antenna configuration holds for "antenna 0" and "antenna 1";
 * the caller picks them according to the antenna mode.  Each pattern
 * is stored twice per situation, for Wi-Fi and again for Bluetooth,
 * as separate updates even where two fields share a register.
 */

/* Which antenna is used when selection is not automatic.
 * Section 3.1. */
void cedar_ant_dft_cfg(struct cedar_phy *phy, bool default_ant)
{
    (void)phy;
    cedar_reg_set_field(CEDAR_REG_ANT_CTRL, CEDAR_ANT_CTRL_DEFAULT,
                        default_ant ? 1u : 0u);
}

/* Pattern to drive while transmitting.  Section 3.2. */
void cedar_ant_tx_cfg(struct cedar_phy *phy, uint8_t ant0)
{
    uint32_t a = ant0 & 0x0fu;

    (void)phy;
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(0), CEDAR_ANT0_WIFI_TX_A, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(0), CEDAR_ANT0_WIFI_TX_B, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_BT_TX_A, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(2), CEDAR_ANT2_BT_TX_B, a);
}

/*
 * ant_wifitx_cfg: the Wi-Fi half of the transmit pattern alone, with
 * a pattern for each of two antennas.  The stock Wi-Fi library's own
 * antenna API uses this and the next.
 *
 * spec/standalone.md 1.4.6.
 */
void cedar_ant_wifitx_cfg(struct cedar_phy *phy, uint8_t ant0, uint8_t ant1)
{
    (void)phy;
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(0), CEDAR_ANT0_WIFI_TX_A,
                        ant0 & 0x0fu);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(0), CEDAR_ANT0_WIFI_TX_B,
                        ant1 & 0x0fu);
}

/*
 * ant_wifirx_cfg: the Wi-Fi half of cedar_ant_rx_cfg().
 *
 * spec/standalone.md 1.4.7.
 */
void cedar_ant_wifirx_cfg(struct cedar_phy *phy, bool auto_en, uint8_t ant0,
                          uint8_t ant1)
{
    uint32_t a = ant0 & 0x0fu;
    uint32_t b = ant1 & 0x0fu;

    (void)phy;
    cedar_reg_set_field(CEDAR_REG_ANT_CTRL, CEDAR_ANT_CTRL_WIFI_AUTO,
                        auto_en ? 1u : 0u);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(0), CEDAR_ANT0_WIFI_RX0_A, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_WIFI_RX0_B, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_WIFI_RX1_A, b);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_WIFI_RX1_B, b);
}

/*
 * Patterns to drive while receiving on antenna 0 and on antenna 1,
 * and whether the receiver may choose between them by itself.
 *
 * Section 3.3.
 */
void cedar_ant_rx_cfg(struct cedar_phy *phy, bool auto_en, uint8_t ant0,
                      uint8_t ant1)
{
    uint32_t e = auto_en ? 1u : 0u;
    uint32_t a = ant0 & 0x0fu;
    uint32_t b = ant1 & 0x0fu;

    (void)phy;
    /* Wi-Fi */
    cedar_reg_set_field(CEDAR_REG_ANT_CTRL, CEDAR_ANT_CTRL_WIFI_AUTO, e);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(0), CEDAR_ANT0_WIFI_RX0_A, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_WIFI_RX0_B, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_WIFI_RX1_A, b);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(1), CEDAR_ANT1_WIFI_RX1_B, b);
    /* Bluetooth */
    cedar_reg_set_field(CEDAR_REG_ANT_CTRL, CEDAR_ANT_CTRL_BT_AUTO, e);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(2), CEDAR_ANT2_BT_RX0_A, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(2), CEDAR_ANT2_BT_RX0_B, a);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(2), CEDAR_ANT2_BT_RX1_A, b);
    cedar_reg_set_field(CEDAR_REG_ANT_PATTERN(3), CEDAR_ANT3_BT_RX1_B, b);
}

/* ------------------------------------------------------------------ */
/* Section 4: holding the radio on the Wi-Fi channel                   */
/* ------------------------------------------------------------------ */

/* How long Bluetooth is given to hand the radio back, in ticks of the
 * MAC's free-running counter; most likely microseconds. */
#define BT_RELEASE_TIMEOUT      100u

/*
 * Wait for Bluetooth to stop driving channel selection.  Returns true
 * if it did, false on timeout.
 *
 * The loop does not pause; the counter is read with a plain load,
 * once before the loop and once per pass after the ownership test.
 * The unsigned subtraction keeps the comparison right when the
 * counter wraps.
 */
CEDAR_RAM_ALWAYS
static bool wait_bt_release(void)
{
    uint32_t start = cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER);

    for (;;) {
        if (cedar_reg_get_field(CEDAR_REG_BB_OWNER, CEDAR_BB_OWNER_BT)
            == 0)
            return true;
        if (cedar_hal_reg_read_raw(CEDAR_REG_MAC_USEC_TIMER) - start
            > BT_RELEASE_TIMEOUT)
            return false;
    }
}

/*
 * Run the sequencer once by hand in Wi-Fi mode, which retunes the
 * synthesiser from the channel data registers that the last channel
 * change left.  Unlike the retune itself there is no pause between
 * raising the start bit and polling, and the mode is left at "Wi-Fi"
 * until the release.
 */
CEDAR_RAM_ALWAYS
static void run_wifi_sequence(void)
{
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MODE,
                        CEDAR_SEQ_MODE_WIFI);
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 1);
    cedar_synth_wait_sequence_done();
    cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START, 0);
}

/*
 * Pin the radio to the Wi-Fi channel: Bluetooth-side code asks for
 * this when it needs the radio to stop hopping for a while.
 *
 * Two interlocks are raised first so that nobody re-enables hardware
 * frequency switching behind our back: a software retune will not do
 * so at its end, and the "switching on" procedure will not clear the
 * inhibit.  Bluetooth is then given a short time to let go.  If it
 * does, the sequencer still holds the Wi-Fi channel and inhibiting
 * hardware switching is enough.  If it does not, the synthesiser is
 * put back on the Wi-Fi channel by hand, unless a software retune is
 * under way: that retune is doing the same and owns the sequencer.
 *
 * Section 4.1.
 */
CEDAR_RAM_ALWAYS
void cedar_phy_force_wifi_chan(struct cedar_phy *phy)
{
    uint32_t key = cedar_hal_enter_critical();
    bool released;

    phy->hold_wifi_channel = 1;
    phy->keep_hw_switch_off = 1;
    bb_wdt_reset_enable(1);
    cedar_reg_set_field(CEDAR_REG_BT_HOP, CEDAR_BT_HOP_ALLOWED, 0);

    released = wait_bt_release();
    cedar_hw_freq_switch_off();
    if (!released && phy->sw_retune_active == 0)
        run_wifi_sequence();

    cedar_hal_exit_critical(key);
}

/*
 * Wait until no hardware-triggered switch is in flight, or until a
 * software request is seen pending.  Same polling as at the start of
 * "switching off": the control word is read only while the status
 * says busy.  No timeout.
 */
CEDAR_RAM_ALWAYS
static void wait_hw_switch_idle(void)
{
    for (;;) {
        if (cedar_reg_get_field(CEDAR_REG_SEQ_STATUS, CEDAR_SEQ_BUSY) == 0)
            break;
        if (cedar_reg_get_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_START) == 1)
            break;
    }
}

/*
 * Release the hold taken by cedar_phy_force_wifi_chan().
 *
 * The sequencer goes back to its memory-driven mode, but only once
 * any switch in flight has finished, and not while a software retune
 * is running, which restores the mode itself.  The interlocks were
 * dropped at the start, so "switching on" always lifts the inhibit
 * here.
 *
 * Section 4.2.
 */
CEDAR_RAM_ALWAYS
void cedar_phy_unforce_wifi_chan(struct cedar_phy *phy)
{
    uint32_t key = cedar_hal_enter_critical();

    phy->hold_wifi_channel = 0;
    phy->keep_hw_switch_off = 0;
    bb_wdt_reset_enable(0);

    if (phy->sw_retune_active == 0) {
        wait_hw_switch_idle();
        cedar_reg_set_field(CEDAR_REG_SEQ_CTRL, CEDAR_SEQ_MODE,
                            CEDAR_SEQ_MODE_MEMORY);
    }
    cedar_hw_freq_switch_on(phy);
    cedar_reg_set_field(CEDAR_REG_BT_HOP, CEDAR_BT_HOP_ALLOWED, 1);

    cedar_hal_exit_critical(key);
}

/* ------------------------------------------------------------------ */
/* Section 5: front-end TX delay                                       */
/* ------------------------------------------------------------------ */

/* The delay of the TX front end when it is not bypassed.  The unit is
 * not established; ticks of a fast baseband clock is our best guess. */
#define FETX_DELAY              40

/*
 * The front-end TX delay that Bluetooth timing must allow for: 0 when
 * the delay stage is bypassed (as the bandwidth setup leaves it at
 * 40 MHz), otherwise 40.
 *
 * Section 5.
 */
CEDAR_RAM_ALWAYS
uint16_t cedar_phy_get_fetx_delay(struct cedar_phy *phy)
{
    (void)phy;
    if (cedar_hal_reg_read(CEDAR_REG_FETX_STATUS)
        & CEDAR_FETX_DELAY_BYPASSED)
        return 0;
    return FETX_DELAY;
}

/* ------------------------------------------------------------------ */
/* Sections 6 and 7: long range off, receiver enable, init option      */
/* ------------------------------------------------------------------ */

/*
 * Turn the vendor's long-range mode off: three receiver bits are
 * cleared (most likely its enables for long-range detection and
 * decoding) and the slot table is rewritten, which takes the two
 * long-range rate codes off the 802.11b gain slot.
 *
 * The slot table is rebuilt from the current per-class levels,
 * whatever they hold; before the first channel change that is all
 * zeros.  The two bits that share a register are cleared by separate
 * updates.
 *
 * Section 6.
 */
void cedar_phy_disable_low_rate(struct cedar_phy *phy)
{
    phy->long_range = 0;
    cedar_reg_set_field(CEDAR_REG_LR_A, CEDAR_LR_A_BIT10, 0);
    cedar_reg_set_field(CEDAR_REG_LR_A, CEDAR_LR_A_BIT11, 0);
    cedar_reg_set_field(CEDAR_REG_LR_B, CEDAR_LR_B_BIT11, 0);
    cedar_tx_slot_select_normal(phy);
}

/*
 * Turn the vendor's long-range mode on: the mirror image of the
 * above.  The slot table then takes its long-range branch, which puts
 * the two long-range rate codes on the 802.11b gain slot.  The stock
 * Wi-Fi library calls this when a long-range protocol is enabled.
 *
 * spec/standalone.md 1.4.3.
 */
void cedar_phy_enable_low_rate(struct cedar_phy *phy)
{
    phy->long_range = 1;
    cedar_reg_set_field(CEDAR_REG_LR_A, CEDAR_LR_A_BIT10, 1);
    cedar_reg_set_field(CEDAR_REG_LR_A, CEDAR_LR_A_BIT11, 1);
    cedar_reg_set_field(CEDAR_REG_LR_B, CEDAR_LR_B_BIT11, 1);
    cedar_tx_slot_select_normal(phy);
}

/*
 * Channel estimate capture (CSI), first half: what to capture and how
 * to scale it.  shift_force_en puts shift_force (4 bits) in place of
 * the automatic scaling; the other three enable capture from the
 * legacy long training field, the HT one, and the second HT one of an
 * STBC frame.  The bit order in the register is not the argument
 * order; each field is its own update.
 *
 * spec/standalone.md 1.4.4.
 */
void cedar_phy_chan_dump_cfg(struct cedar_phy *phy, bool shift_force_en,
                             uint8_t shift_force, bool lltf_en,
                             bool htltf_en, bool stbc_htltf2_en)
{
    (void)phy;
    cedar_reg_set_field(CEDAR_REG_NRX_CSI_DUMP, CEDAR_NRX_CSI_SHIFT_FORCE,
                        shift_force_en ? 1u : 0u);
    cedar_reg_set_field(CEDAR_REG_NRX_CSI_DUMP, CEDAR_NRX_CSI_SHIFT,
                        shift_force & 0x0fu);
    cedar_reg_set_field(CEDAR_REG_NRX_CSI_DUMP, CEDAR_NRX_CSI_LLTF,
                        lltf_en ? 1u : 0u);
    cedar_reg_set_field(CEDAR_REG_NRX_CSI_DUMP, CEDAR_NRX_CSI_HTLTF,
                        htltf_en ? 1u : 0u);
    cedar_reg_set_field(CEDAR_REG_NRX_CSI_DUMP, CEDAR_NRX_CSI_STBC_HTLTF2,
                        stbc_htltf2_en ? 1u : 0u);
}

/*
 * Channel estimate capture, second half: smoothing over adjacent
 * subcarriers (filt_en) and averaging of the legacy and HT estimates
 * (merge_en).  The register bits are "off" bits, so enabling clears
 * them.
 *
 * spec/standalone.md 1.4.5.
 */
void cedar_phy_chan_filt_set(struct cedar_phy *phy, bool filt_en,
                             bool merge_en)
{
    (void)phy;
    if (filt_en) {
        cedar_reg_set_field(CEDAR_REG_NRX_PRIMARY,
                            CEDAR_NRX_CSI_SMOOTH_OFF_A, 0);
        cedar_reg_set_field(CEDAR_REG_NRX_PRIMARY,
                            CEDAR_NRX_CSI_SMOOTH_OFF_B, 0);
    } else {
        cedar_reg_set_field(CEDAR_REG_NRX_PRIMARY,
                            CEDAR_NRX_CSI_SMOOTH_OFF_A, 1);
        cedar_reg_set_field(CEDAR_REG_NRX_PRIMARY,
                            CEDAR_NRX_CSI_SMOOTH_OFF_B, 1);
        cedar_reg_set_field(CEDAR_REG_NRX_CSI_FILT_B,
                            CEDAR_NRX_CSI_FILT_FIELD, 0);
        cedar_reg_set_field(CEDAR_REG_NRX_CSI_FILT_A,
                            CEDAR_NRX_CSI_FILT_FIELD, 0);
    }
    cedar_reg_set_field(CEDAR_REG_RXFE_074, CEDAR_RXFE_LTF_MERGE_OFF,
                        merge_en ? 0u : 1u);
}

/*
 * Tell the receiver whether Wi-Fi is using the radio.  The MAC passes
 * 1 when Wi-Fi takes the PHY and 0 when it releases it; 0 appears to
 * force the Wi-Fi receiver idle so that it stays shut while only
 * Bluetooth is active.
 *
 * Section 7.1.
 */
CEDAR_RAM_ALWAYS
void cedar_phy_wifi_enable_set(struct cedar_phy *phy, uint8_t enable)
{
    (void)phy;
    cedar_reg_set_field(CEDAR_REG_AGC_HOLD, CEDAR_AGC_WIFI_RX_IDLE,
                        enable != 0 ? 0u : 3u);
}

/*
 * Record the init option: bit 0 set means the PHY is shared with
 * Bluetooth ("combo module").  Nothing here reads it yet; the
 * initialisation does.
 *
 * Section 7.2.
 */
void cedar_phy_init_param_set(struct cedar_phy *phy, uint8_t param)
{
    phy->init_option = param & 1u;
}

/* ------------------------------------------------------------------ */
/* Section 8: version information                                      */
/* ------------------------------------------------------------------ */

/* Version of the reference library whose behaviour and calibration
 * data layout this code follows. */
#define RF_CAL_VERSION          4863u
/* Source revision, build date and build time of that library, as its
 * own version string gives them. */
#define REFERENCE_BUILD_INFO    ",a3a4459,Oct 28 2025,14:30:06"

/*
 * The calibration data format version.  The ESP-IDF glue compares it
 * (with bit 16 cleared) with the version word at the start of stored
 * calibration data and discards the data on a mismatch.  We return
 * the reference library's number so that data it stored is accepted;
 * this must change if our calibration data layout ever differs.
 *
 * Section 8.1.
 */
uint32_t cedar_phy_get_rf_cal_version(struct cedar_phy *phy)
{
    (void)phy;
    return RF_CAL_VERSION;
}

/* Append v in decimal at p; returns the new end. */
static char *put_decimal(char *p, uint32_t v)
{
    char digits[10];
    unsigned n = 0;

    do {
        digits[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    while (n != 0)
        *p++ = digits[--n];
    return p;
}

/*
 * The version string the ESP-IDF glue logs as "phy_version ...":
 * the version number in decimal, then revision, date and time,
 * separated by commas.  It is rebuilt in the state's buffer on every
 * call, and that buffer is what the caller gets.
 *
 * The glue only logs the string.  For now it is the reference
 * library's own text, so that a log shows which version this code
 * follows.
 *
 * Section 8.2.
 */
const char *cedar_get_phy_version_str(struct cedar_phy *phy)
{
    static const char tail[] = REFERENCE_BUILD_INFO;
    char *p = put_decimal(phy->version_str, RF_CAL_VERSION);

    /* At most 10 digits and the tail with its terminator: fits the 40
     * bytes. */
    memcpy(p, tail, sizeof(tail));
    return phy->version_str;
}

/* ------------------------------------------------------------------ */
/* Section 9: TX power ceiling                                         */
/* ------------------------------------------------------------------ */

/*
 * Set the TX power ceiling, in 0.25 dBm.  The PHY rounds the request
 * to what it can produce; the MAC reads the result back with
 * cedar_phy_get_most_tpw().  No critical section is taken here.
 *
 * Section 9.1; the work is spec/tx_power.md section 5.
 */
void cedar_phy_set_most_tpw(struct cedar_phy *phy, int8_t power)
{
    cedar_set_max_tx_power(phy, power);
}

/*
 * The TX power ceiling in force, in 0.25 dBm: the ceiling actually
 * achieved once one has been set, and until then the board's highest
 * target power (19.5 dBm with default init data).
 *
 * "Has been set" is the flag being exactly 1, not merely non-zero.
 * This code only ever writes 1, so the difference matters only when
 * the flag byte comes from elsewhere, as in a hybrid build.
 *
 * Section 9.2.
 */
int8_t cedar_phy_get_most_tpw(struct cedar_phy *phy)
{
    if (phy->limit_changed == 1)
        return phy->effective_max_power;
    return (int8_t)phy->board.target_power[0];
}

/* ------------------------------------------------------------------ */
/* Section 10: receiver sensitivity                                    */
/* ------------------------------------------------------------------ */

/* Normal values of the thresholds.  The relative ones are distances
 * above the noise floor in 0.5 dB steps: 9, 6, 1, -1 and 16 dB.  The
 * absolute ones are levels in 0.25 dBm as 10-bit two's complement:
 * 680 is -86 dBm and 654 is -92.5 dBm. */
#define SENSE_DETECT_DEFAULT    18
#define SENSE_REL_A_DEFAULT     12
#define SENSE_REL_B_DEFAULT     2
#define SENSE_REL_C_DEFAULT     (-2)
#define SENSE_REL_D_DEFAULT     32
#define SENSE_ABS_A_DEFAULT     680
#define SENSE_ABS_B_DEFAULT     654
#define SENSE_ABS_C_DEFAULT     680

/* One threshold: its normal value, or the requested one when that is
 * higher and a request is active. */
static uint32_t sense_value(bool active, int requested, int normal,
                            uint32_t field_mask)
{
    return (uint32_t)(active && requested > normal ? requested : normal)
           & field_mask;
}

/*
 * Make the receiver ignore signals weaker than a given level: range
 * is traded for immunity to distant traffic on the same channel.
 *
 * dbm: the level in dBm (only the low eight bits count, as a signed
 * byte); 0 restores normal sensitivity.
 *
 * Eight thresholds are written, each raised from its normal value to
 * the requested level when that is higher.  Five are relative to the
 * noise floor in force, which is why the noise floor setter runs this
 * again whenever a request is active; three are absolute.  Which
 * detector each threshold feeds is not known.  The interpretation
 * rests on the arithmetic alone.
 *
 * Two things to be aware of.  The 8-bit fields take the distance
 * modulo 256, so a request far above the noise floor (about 64 dB
 * and more) is stored as a small or, if the hardware reads the field
 * as signed, negative number.  And the first threshold shares its
 * field with the AGC enable and disable procedures: a channel change
 * re-enables the AGC after setting the noise floor and so replaces
 * the value written here with its own.
 *
 * Section 10.
 */
void cedar_set_rx_sense(struct cedar_phy *phy, int dbm)
{
    int s = (int8_t)(uint8_t)((unsigned)dbm & 0xffu);
    bool active = s != 0;
    int noise, half_noise, rel, abs_level;

    phy->cca_correction = (int8_t)s;

    /* Noise floor in 0.5 dBm, rounded up: the sum is never positive,
     * so C's truncating division rounds toward zero as wanted. */
    noise = (int)cedar_reg_get_field(CEDAR_REG_NOISE_FLOOR,
                                     CEDAR_NOISE_FLOOR_VALUE)
            - NOISE_FIELD_BIAS;
    half_noise = (noise + 1) / 2;

    rel = 2 * s - half_noise;       /* distance above the floor, 0.5 dB */
    abs_level = 4 * s + 1024;       /* level in 0.25 dBm, 10-bit form */

    cedar_reg_set_field(CEDAR_REG_AGC_DETECT, CEDAR_AGC_DETECT_THRESHOLD,
                        sense_value(active, rel, SENSE_DETECT_DEFAULT,
                                    0xffu));
    cedar_reg_set_field(CEDAR_REG_SENSE_REL_A, CEDAR_SENSE_REL_9BIT,
                        sense_value(active, rel, SENSE_REL_A_DEFAULT,
                                    0x1ffu));
    cedar_reg_set_field(CEDAR_REG_SENSE_REL_B, CEDAR_SENSE_REL_9BIT,
                        sense_value(active, rel, SENSE_REL_B_DEFAULT,
                                    0x1ffu));
    /* Three separate updates of one register. */
    cedar_reg_set_field(CEDAR_REG_SENSE_ABS, CEDAR_SENSE_ABS_A,
                        sense_value(active, abs_level, SENSE_ABS_A_DEFAULT,
                                    0x3ffu));
    cedar_reg_set_field(CEDAR_REG_SENSE_ABS, CEDAR_SENSE_ABS_B,
                        sense_value(active, abs_level, SENSE_ABS_B_DEFAULT,
                                    0x3ffu));
    cedar_reg_set_field(CEDAR_REG_SENSE_ABS, CEDAR_SENSE_ABS_C,
                        sense_value(active, abs_level, SENSE_ABS_C_DEFAULT,
                                    0x3ffu));
    cedar_reg_set_field(CEDAR_REG_SENSE_REL_C, CEDAR_SENSE_REL_C_VALUE,
                        sense_value(active, rel, SENSE_REL_C_DEFAULT,
                                    0xffu));
    cedar_reg_set_field(CEDAR_REG_SENSE_REL_D, CEDAR_SENSE_REL_D_VALUE,
                        sense_value(active, rel, SENSE_REL_D_DEFAULT,
                                    0xffu));
}
