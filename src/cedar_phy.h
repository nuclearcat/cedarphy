/*
 * cedarphy: state and entry points of the channel-change path.
 *
 * This is the part of an ESP32 PHY that runs when the MAC changes
 * channel: retune the synthesiser, switch the channel width, and move
 * every per-channel calibrated quantity to its value for the new
 * channel.  Calibration itself and the background tracking loops are
 * not here; their results are inputs, held in struct cedar_phy.
 *
 * Where to read about what:
 *   cedar_channel.c    the sequence of a channel change, top down
 *   cedar_agc.c        gating the receiver while the radio retunes
 *   cedar_synth.c      synthesiser, frequency memory, sequencer
 *   cedar_bandwidth.c  20/40 MHz, analogue filters, channel 14
 *   cedar_spur.c       notches for board clock harmonics
 *   cedar_txpower.c    power levels, limits, gain slots
 *   cedar_gainmem.c    the gain memory behind RX and TX gain steps
 *   cedar_init_data.c  board parameters from the init data
 *   cedar_hybrid.c     sharing state with the original library
 *   cedar_reg.h        register map; cedar_hal.h  hardware access
 *
 * Units used throughout: TX power in 0.25 dBm, gains in 0.25 dB, noise
 * floor in 0.25 dBm, frequencies in MHz, channel codes in MHz above
 * 2400.
 *
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_PHY_H
#define CEDAR_PHY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cedar_place.h"

#define CEDAR_INIT_DATA_LEN   128  /* esp_phy_init_data_t, bytes */
#define CEDAR_NUM_LEVELS      6    /* TX power levels, 0 = highest */
#define CEDAR_NUM_CLASSES     17   /* TX rate classes */
#define CEDAR_NUM_SLOTS       8    /* digital TX gain slots */
#define CEDAR_NUM_GROUPS      3    /* thirds of the band: channels 1..3,
                                      4..8, 9..14 */
#define CEDAR_CHAN_DATA_LEN   20   /* sequencer steps supported */
#define CEDAR_SRC_MAP_LEN     11   /* sequencer steps used */
#define CEDAR_VERSION_STR_LEN 40   /* version string buffer, bytes */
#define CEDAR_SAVED_BLOCK_LEN 196  /* saved calibration block as it is
                                      stored, bytes */
#define CEDAR_RX_CODES_MAX    127  /* entries of a generated RX gain
                                      table */

/*
 * One interfering clock on the board whose harmonics may need a notch
 * (spec/spur.md).  The fundamental is num/den MHz; a separate
 * denominator allows values such as 26/3 MHz.
 */
struct cedar_spur_source {
    uint16_t num;
    uint8_t  den;
    uint16_t en;    /* bit n-1: notch wanted on channel n (1..14);
                       bit 14: descriptor enabled */
};

/*
 * Board parameters: what the board designer supplies in the 128-byte
 * init data, parsed (spec/init_data.md).
 */
struct cedar_board {
    uint8_t version;                        /* layout version; only
                                               copied */
    uint8_t xtal_sel;                       /* crystal, resolved:
                                               0 = 40, 1 = 26,
                                               2 = 24 MHz */
    int8_t  rx_comp[CEDAR_NUM_GROUPS];      /* receive gain correction
                                               per third of the band;
                                               most likely 0.25 dB */
    /* A second and a third correction.  Purpose unknown; not used on
     * the channel path. */
    int8_t  rx_comp_second[CEDAR_NUM_GROUPS];
    int8_t  rx_comp_third[CEDAR_NUM_GROUPS];
    int8_t  bt_rx_offset[CEDAR_NUM_GROUPS]; /* extra offset for
                                               Bluetooth reception */
    uint8_t target_power[CEDAR_NUM_LEVELS]; /* target of each level,
                                               0.25 dBm, highest first */
    uint8_t rate_level[8];                  /* level used by MCS0..7 */
    uint8_t dsss_override_en;               /* 802.11b has its own level */
    uint8_t dsss_override[2];               /* that level; only [0] is
                                               used */
    uint8_t limit_mode;                     /* regulatory tables: 0 none,
                                               2 nibbles, 3 bytes */
    /* Regulatory limit tables; the two formats are described in
     * cedar_txpower.c.  The 20 MHz tables are per channel 1..14. */
    uint8_t limit_20_first[14];
    uint8_t limit_20_second[14];
    uint8_t limit_40_first[5];
    uint8_t limit_40_second[4];
    uint8_t pwdet_option;                   /* a power detector option
                                               for the tracking loop */
    struct cedar_spur_source spur[3];
    /* Forced crystal correction: enable and value.  Applied at init,
     * not on the channel path. */
    uint8_t force_freq_offset_en;
    int8_t  force_freq_offset;
};

/*
 * What initialisation and calibration leave behind, plus the few
 * run-time settings that describe the radio's current state.  The
 * original library keeps these in one block that it saves across modem
 * sleep and stores as calibration data (spec/state.md, "Saved
 * calibration block"); the layout here is our own.  What each field
 * holds is inferred from how it is used.
 */
struct cedar_cal {
    uint32_t done_flags;                    /* one bit per completed
                                               calibration step */
    int16_t  backoff_anchor[4];             /* reduction of all targets
                                               at channels 1, 6, 11, 14;
                                               0.25 dB, low byte used */
    uint16_t tx_dc[5][4];                   /* TX carrier-leak (DC)
                                               corrections: four 9-bit
                                               words per baseband gain
                                               index */
    uint16_t tx_iq[2];                      /* TX I/Q corrections: [0]
                                               for gain index 0..3, [1]
                                               for index 4 */
    uint16_t rx_iq[4];                      /* RX I/Q corrections by
                                               baseband stage count,
                                               11 bits */
    uint8_t  tx_cap[12];                    /* TX output network tuning
                                               capacitors: 4 channel
                                               groups x 3 codes */
    int16_t  rx_noise;                      /* noise floor in force,
                                               0.25 dBm */
    int8_t   channel;                       /* channel tuned to, 1..14 */
    uint8_t  ht40;                          /* "40 MHz mode" flag */
    int8_t   bw_cfg;                        /* bandwidth configuration
                                               applied, 0..3 */
    uint8_t  filter_cap[4];                 /* channel filter capacitor
                                               codes: TX and RX for
                                               20 MHz, TX and RX for
                                               40 MHz */
    uint8_t  level_target[CEDAR_NUM_LEVELS]; /* the targets calibration
                                                was made for, 0.25 dBm */
    int8_t   tx_atten[4][CEDAR_NUM_LEVELS]; /* digital attenuation that
                                               meets each level's
                                               target: anchor channel x
                                               level, 0.25 dB */
    uint8_t  rx_gain_max;                   /* index of the last RX gain
                                               table entry */
    int16_t  track_atten;                   /* accumulated attenuation
                                               correction, 0.25 dB */
    int8_t   track_power;                   /* correction accumulated by
                                               closed-loop power
                                               tracking, 0.25 dB */
    /* Analogue TX gain at which calibration was done: PA code and
     * baseband amplifier gain code. */
    uint16_t cal_pa_code;
    uint16_t cal_bb_gain;
    int16_t  noise_est;                     /* smoothed noise estimate
                                               of the periodic noise
                                               check, 0.25 dBm */
    uint8_t  bt_filter_cap[2];              /* Bluetooth channel filter
                                               capacitor codes */
    uint8_t  rc_raw;                        /* raw result of the RC
                                               time-constant measurement
                                               the filter codes are
                                               computed from */
    /* Bluetooth transmitter: results of its calibrations, and the
     * ladder of eight power levels recomputed from them at every
     * boot. */
    uint8_t  bt_pa_level[8];                /* PA code per level */
    uint8_t  bt_atten_level[8];             /* digital attenuation per
                                               level, 0..64, 0.25 dB */
    uint8_t  bt_tx_atten;                   /* from the power
                                               calibration: the tone
                                               attenuation that gives
                                               11.5 dBm at 2442 MHz,
                                               relative to 11; 0.25 dB,
                                               -11..89 as a signed
                                               byte */
    int8_t   bt_atten_diff[5];              /* how much more of it
                                               other frequencies need:
                                               [1] 2412, [2] 2422,
                                               [3] 2462 MHz, [4] a copy
                                               of [3] standing for
                                               2480.  [0] is the
                                               reference frequency's
                                               own entry, which nothing
                                               writes.  For
                                               Bluetooth-side code that
                                               interpolates over its
                                               channels */
    uint16_t bt_bb_gain;                    /* baseband gain code */
    uint16_t bt_tx_iq[3];                   /* I/Q corrections, one per
                                               calibrated setting */
    uint16_t bt_tx_dc[3][4];                /* carrier-leak corrections */
    uint8_t  rx_gain_max_bt;                /* index of the last entry of
                                               the Bluetooth RX gain
                                               table */
    int16_t  track_acc;                     /* power tracking: the loop
                                               filter's accumulator,
                                               1/16 dB */
    int8_t   track_power2;                  /* power tracking: a second
                                               total of the same steps
                                               as track_power; who reads
                                               it is not known */
    uint8_t  cal_temp_code;                 /* temperature sensor code
                                               when the supply was
                                               measured */
    int8_t   supply_corr;                   /* how far the supply was
                                               below nominal, 0.25 dB,
                                               0 or negative.  Recorded
                                               only: nothing applies it */
    uint16_t supply_reading;                /* the supply as the mean
                                               ADC code, 3379 nominal */
    uint16_t loopback_iq;                   /* TX I/Q correction found
                                               through the loopback
                                               path, same format as
                                               tx_iq.  The RX I/Q
                                               calibration loads it, so
                                               that the tone it loops
                                               back is free of the
                                               transmitter's own
                                               imbalance */
};

/* The frequency memory holds a calibrated record for every channel;
 * while this is clear, tuning goes through the slow ROM routine. */
#define CEDAR_CAL_FLAG_FREQ_MEM    (1u << 3)   /* frequency memory holds
                                                  its records */
#define CEDAR_CAL_FLAG_SYNTH_DATA  (1u << 4)
#define CEDAR_CAL_FLAG_RX_GAIN_MEM (1u << 5)   /* RX gain memory written */
#define CEDAR_CAL_FLAG_BT_RX_DC    (1u << 8)
#define CEDAR_CAL_FLAG_RX_TABLES   (1u << 9)   /* RX gain tables generated */
#define CEDAR_CAL_FLAG_RX_IQ       (1u << 10)
#define CEDAR_CAL_FLAG_BT_TX_IQ    (1u << 11)
#define CEDAR_CAL_FLAG_BT_TX_DC    (1u << 12)
#define CEDAR_CAL_FLAG_TX_IQ       (1u << 14)
#define CEDAR_CAL_FLAG_BT_TX_POWER (1u << 15)
#define CEDAR_CAL_FLAG_PBUS_MEM    (1u << 16)  /* gain memory defaults */
#define CEDAR_CAL_FLAG_RX_DC       (1u << 17)  /* Wi-Fi RX DC and IQ */
#define CEDAR_CAL_FLAG_TX_CAP      (1u << 18)
#define CEDAR_CAL_FLAG_TX_DC       (1u << 19)
#define CEDAR_CAL_FLAG_TX_POWER    (1u << 20)
#define CEDAR_CAL_FLAG_NOISE       (1u << 21)  /* our best guess: the
                                                  noise floor measurement */
#define CEDAR_CAL_FLAG_SUPPLY_REF  (1u << 22)
#define CEDAR_CAL_FLAG_RC_FILTER   (1u << 23)
/* What stands for hardware contents that do not survive power-down:
 * cleared at every boot so that the steps that fill them run. */
#define CEDAR_CAL_FLAGS_VOLATILE   0x00012228u  /* bits 3, 5, 9, 13, 16 */

struct cedar_phy {
    struct cedar_board board;
    struct cedar_cal   cal;

    /* Receive DC-offset corrections (spec/state.md, spec/rx_gain.md,
     * spec/cal_rx.md).  A word holds two 9-bit corrections: the one
     * for the arm the estimator reports first in its high half, the
     * other in its low half. */
    uint32_t rf_dc[34];                     /* RF stage: entries 0..8
                                               per Bluetooth RF gain
                                               setting, 9..19 per Wi-Fi
                                               RF gain setting (init
                                               fills 9..17), 20..33 per
                                               channel 1..14 at the
                                               highest RF gain in use */
    uint32_t bb_dc[4];                      /* baseband stage, by stage
                                               count */
    uint8_t  rx_bb_entries;                 /* top-of-table entries at
                                               the highest RF gain,
                                               minus 2; default 22 */
    uint8_t  rx_top_rf_gain;                /* that RF gain setting;
                                               default 0x5c */

    /* TX power (spec/tx_power.md); powers in 0.25 dBm */
    int8_t   ch14_max_power;                /* ceiling on channel 14 */
    int8_t   normal_max_power;              /* ceiling elsewhere */
    int8_t   max_power;                     /* ceiling in force */
    int8_t   effective_max_power;           /* ceiling achieved, for
                                               reporting */
    /* Analogue TX gain in use: PA code and baseband gain code. */
    uint16_t cur_pa_code;
    uint16_t cur_bb_gain;
    uint8_t  floor_level;                   /* highest-power level the
                                               ceiling still allows */
    int16_t  user_backoff;                  /* lowers all targets;
                                               0.25 dB, low byte used */
    int8_t   vdd_offset;                    /* supply-voltage offset to
                                               all targets, 0.25 dB */
    uint8_t  class_level[CEDAR_NUM_CLASSES];  /* level (slot) per rate
                                                 class */
    int8_t   slot_gain[CEDAR_NUM_SLOTS];      /* gain per slot before
                                                 the analogue split,
                                                 0.25 dB */
    uint8_t  class_power[CEDAR_NUM_CLASSES];  /* target power per rate
                                                 class */
    uint8_t  long_range;                    /* vendor low-rate mode on
                                               (raw byte, see below) */
    bool     gain_forced;                   /* gain registers frozen */
    /* The next three, long_range above, and the interlocks and
     * sw_retune_active below are flags that a hybrid build copies back
     * to the original library.  They are kept as the byte imported so
     * that an untouched flag goes back unchanged (spec/state.md,
     * copy-back rule); the code writes 1 or 0. */
    uint8_t  tracking_disabled;             /* closed-loop power
                                               tracking is off */
    uint8_t  limit_changed;                 /* the ceiling was set; for
                                               the tracking loop */
    uint8_t  skip_power_detect_once;        /* tracking must discard one
                                               detector sample */

    /* Receiver */
    int8_t   cca_correction;                /* level set by
                                               cedar_set_rx_sense(), dBm;
                                               0 = normal sensitivity */

    /* Channel-change control (spec/channel_change.md) */
    bool     ch14_filter_en;                /* channel-14 filter
                                               handling is active */
    /* Both set: the PHY is waking from sleep and the hardware tables
     * are still valid. */
    bool     reentry;
    bool     initialised;
    /* Coexistence interlocks set by Bluetooth-side code: do not
     * re-enable hardware switching; the radio is pinned to the Wi-Fi
     * channel.  See cedar_synth.c. */
    uint8_t  keep_hw_switch_off;
    uint8_t  hold_wifi_channel;
    uint8_t  sw_retune_active;              /* a software retune is
                                               stepping the sequencer */

    /* Synthesiser (spec/synthesiser.md) */
    int16_t  freq_offset;                   /* crystal correction asked
                                               for, 1/1024 MHz at the
                                               carrier */
    int16_t  freq_corr_applied;             /* the same in divider
                                               units, as already folded
                                               into the frequency memory */
    bool     wifi_channels_only;            /* only the 14 Wi-Fi records
                                               of the frequency memory
                                               are maintained */
    uint8_t  chan_data[CEDAR_CHAN_DATA_LEN];  /* image of the channel
                                                 data registers: byte i
                                                 is what sequencer step
                                                 i writes */
    uint8_t  chan_src_map[CEDAR_SRC_MAP_LEN]; /* where each step's byte
                                                 comes from: 0..15 a
                                                 constant, 16..27 a
                                                 frequency memory byte */

    /* Run-time entry points (spec/runtime.md) */
    uint8_t  init_option;                   /* 1: the PHY is shared with
                                               Bluetooth ("combo
                                               module"); read by init */
    int16_t  last_noise_meas;               /* raw reading of the last
                                               noise check, 0.25 dBm;
                                               kept for reporting */
    uint8_t  alt_noise_mapping;             /* selects a second way of
                                               deriving the noise floor
                                               from the estimate; nothing
                                               here sets it */
    char     version_str[CEDAR_VERSION_STR_LEN]; /* built by
                                               cedar_get_phy_version_str() */

    /* Background TX power tracking (spec/tx_tracking.md).  Measured
     * power and errors are in 1/16 dB. */
    uint8_t  synth_track_enabled;           /* the VCO capacitor may
                                               follow temperature;
                                               initially 1 */
    uint16_t pwdet_offset;                  /* turns the detector's
                                               ratio into absolute
                                               power; set at init */
    uint8_t  pwdet_armed;                   /* 1: a single detector
                                               measurement was requested
                                               (raw byte) */
    int8_t   track_last_step;               /* last correction step
                                               applied, 0.25 dB */
    int16_t  track_last_step_err;           /* the error when it was
                                               applied */
    int16_t  track_err;                     /* error of the latest
                                               measurement */
    uint8_t  track_passes;                  /* measurements taken, up
                                               to 20 */
    int16_t  track_meas_power;              /* latest measured power,
                                               1/16 dBm; 0 when no
                                               sample was usable */
    uint8_t  ref_temp_code;                 /* temperature sensor code
                                               at init */

    /* Initialisation (spec/init_*.md) */
    uint8_t  tx_corner_20;                  /* transmit filter corner the
                                               filter codes are computed
                                               for, most likely 0.1 MHz:
                                               95 at 20 MHz and */
    uint8_t  tx_corner_40;                  /* 195 at 40 MHz.  Only a
                                               routine nothing is known
                                               to call changes them */
    uint8_t  tone_atten_start;              /* test tone attenuation at
                                               which the next search of
                                               a TX calibration starts,
                                               0.25 dB; each search
                                               leaves it near where it
                                               ended */
    uint8_t  bias_value;                    /* register 0 of the bias
                                               block: 38, or 42 after a
                                               failed synthesiser probe */
    uint8_t  cal_image[CEDAR_SAVED_BLOCK_LEN]; /* the saved calibration
                                               block as last loaded, in
                                               its stored layout.  The
                                               working copy is "cal";
                                               this keeps the fields
                                               this code does not use,
                                               so that they survive a
                                               round trip */
    uint8_t  temp_code_at_init;             /* temperature code at which
                                               the Bluetooth TX power
                                               correction was last
                                               recomputed; init starts it
                                               at ref_temp_code.  Only
                                               Bluetooth tracking, which
                                               is not part of this code,
                                               reads and moves it */
    uint16_t bt_pa_code;                    /* Bluetooth PA code the
                                               level ladder is built
                                               from; initially 0x7a at
                                               every boot, and replaced
                                               by the Bluetooth TX power
                                               calibration when that
                                               runs and finds the level
                                               more than 1 dB off */
    int8_t   bt_atten_offset;               /* added to bt_tx_atten */
    uint8_t  bt_gain_forced;                /* freezes the Bluetooth
                                               gain settings; most
                                               likely a test facility */
    uint8_t  bt_power_track_en;             /* Bluetooth TX power
                                               tracking enabled (raw
                                               byte).  Its readers are
                                               on the Bluetooth side,
                                               outside this code */
    /* The RX gain tables generated at init, kept for the gain memory
     * write that follows in the same call.  (The reference holds them
     * on its stack; every reachable path generates before it uses
     * them, so keeping them here behaves the same.) */
    uint16_t rx_codes_bt[CEDAR_RX_CODES_MAX];
    uint16_t rx_codes_wifi[CEDAR_RX_CODES_MAX];
};

/*
 * Entry points.  Functions named cedar_romN_ are replacements for
 * entry N of the ROM function table (spec/rom_table.md); they have the
 * table entry's signature, with the state pointer added in front where
 * state is needed.
 */

/* Zero the state and set the non-zero initial values of spec/state.md. */
void cedar_phy_reset(struct cedar_phy *phy);

/* Parse the 128-byte init data into phy->board (spec/init_data.md). */
void cedar_parse_init_data(struct cedar_phy *phy, const uint8_t *init_data);

/* Change channel: channel 1..14, bandwidth configuration 0..3 or 4 and
 * up for "keep" (spec/channel_change.md section 1,
 * chip_v7_set_chan_nomac). */
void cedar_set_channel(struct cedar_phy *phy, uint8_t channel,
                       uint8_t bw_cfg);
/* Receiver gating (section 2), and the one-bit receiver hold of
 * ROM-table entries 0 and 2 / 1 and 3 (spec/init_entry.md 3.1). */
void cedar_agc_disable(void);
void cedar_agc_enable(void);
void cedar_rom0_phy_disable_agc(void);
void cedar_rom1_phy_enable_agc(void);
void cedar_rom2_disable_agc(void);
void cedar_rom3_enable_agc(void);
/* Stop and allow hardware-triggered retunes (section 6,
 * phy_dis_hw_set_freq / phy_en_hw_set_freq). */
void cedar_hw_freq_switch_off(void);
void cedar_hw_freq_switch_on(struct cedar_phy *phy);
/* Retune (sections 4 and 5).  Channel 1..14, or channel code in MHz
 * above 2400; frequency offset in 1/1024 MHz; returns MHz. */
uint16_t cedar_synth_retune(struct cedar_phy *phy, int8_t channel,
                            uint8_t xtal_sel, int16_t freq_offset);
void cedar_synth_sw_retune(struct cedar_phy *phy, uint8_t code,
                           int16_t freq_offset, uint8_t xtal_sel);
/* Per-channel settings, RX gain offset, baseband reset, channel-14
 * filter (sections 7, 7.2, 8, 9). */
void cedar_channel_settings(struct cedar_phy *phy, int8_t channel);
void cedar_rx_gain_compensate(struct cedar_phy *phy, int8_t offset);
void cedar_bb_reset(void);
void cedar_ch14_filter(struct cedar_phy *phy, bool on);
/* Noise floor (0.25 dBm), TX output network capacitors, interpolation
 * between calibration channels (sections 7.1, 7.3, 7.4: ROM-table
 * entries 33, 91, 90). */
void cedar_rom33_set_noise_floor(struct cedar_phy *phy, int16_t noise);
void cedar_rom91_set_txcap_reg(uint8_t *values, uint8_t channel);
int8_t cedar_rom90_chan_interp(int8_t *anchors, uint8_t channel);

/* Frequency memory and synthesiser helpers (spec/synthesiser.md). */
void cedar_freq_mem_select(uint8_t addr);
uint32_t cedar_freq_mem_read(uint8_t addr);
void cedar_freq_mem_store(uint32_t value);
void cedar_synth_load_channel(struct cedar_phy *phy, uint8_t code);
void cedar_synth_rx_cap_codes(uint8_t synth_cap, uint8_t *lna,
                              uint8_t *vga);
int cedar_synth_cap_correct(uint8_t code, bool wifi_channel,
                            uint8_t *cap_out);
void cedar_synth_freq_correct(struct cedar_phy *phy, int16_t freq_offset,
                              uint8_t xtal_sel);

/* Channel width (spec/bandwidth.md); ROM-table entries 28 and 29. */
void cedar_bw_apply(struct cedar_phy *phy, int8_t cfg);
void cedar_bw_analog_filter(struct cedar_phy *phy, bool ht40);
void cedar_bw_tx_delay(bool ht40);
void cedar_rom28_bss_cbw40_dig(int on);
void cedar_rom29_cbw2040_cfg(bool on);

/* Spur notches (spec/spur.md); ROM-table entry 25.  Frequencies in
 * MHz, the harmonic offset in 0.1 MHz. */
int cedar_rom25_spur_coef_cfg(struct cedar_phy *phy, int8_t channel,
                              uint16_t freq_mhz, int8_t bw_cfg);
int cedar_spur_harmonic_offset(uint16_t freq_mhz, int half_bw_mhz,
                               uint16_t num, uint8_t den);

/* TX power (spec/tx_power.md); ROM-table entries 13 and 67.  Powers in
 * 0.25 dBm, gains in 0.25 dB. */
void cedar_set_max_tx_power(struct cedar_phy *phy, int8_t power);
int cedar_tx_digital_gain(struct cedar_phy *phy, int8_t channel);
void cedar_tx_slot_select_normal(struct cedar_phy *phy);
void cedar_tx_slot_select_fixed(void);
void cedar_tx_gain_mem_write(struct cedar_phy *phy, uint16_t pa_code,
                             uint16_t bb_gain);
int16_t cedar_tx_analog_gain_select(int16_t request, uint16_t *pa_code,
                                    uint16_t *bb_gain, bool wifi_mode,
                                    int16_t off_table);
void cedar_rom13_write_gain_mem(uint32_t word_a, uint32_t word_b,
                                uint8_t addr);
uint8_t cedar_rom67_txbbgain_to_index(uint16_t bb_gain);

/* Split the slot gains into analogue and digital gain and write both
 * (spec/tx_power.md section 7). */
void cedar_tx_apply_gain_table(struct cedar_phy *phy, int16_t off_table);
/* Park transmitter and receiver while gains change, and release them
 * (spec/tx_power.md section 7, "TX/RX force off"). */
void cedar_txrx_park(void);
void cedar_txrx_unpark(void);

/* Per-channel rewrite of the top RX gain entries (spec/rx_gain.md). */
void cedar_rx_gain_rewrite_top(struct cedar_phy *phy);

/* Wait until the sequencer has finished the sequence software started
 * (spec/channel_change.md section 5, step 10). */
void cedar_synth_wait_sequence_done(void);

/*
 * Run-time entry points (spec/runtime.md).  Each is named after the
 * link name it implements and takes the state first, then the
 * arguments of the link-level signature, whether or not it uses the
 * state.
 */

/* Noise floor in force and one step of noise floor tracking, 0.25 dBm
 * (section 1). */
int cedar_read_hw_noisefloor(struct cedar_phy *phy);
void cedar_noise_check_loop(struct cedar_phy *phy, int enable, int update);
/* Baseband watchdog interrupt (section 2). */
void cedar_bb_wdt_int_enable(struct cedar_phy *phy, uint8_t enable);
void cedar_bb_wdt_timeout_clear(struct cedar_phy *phy);
/* Antenna selection (section 3). */
void cedar_ant_dft_cfg(struct cedar_phy *phy, bool default_ant);
void cedar_ant_tx_cfg(struct cedar_phy *phy, uint8_t ant0);
void cedar_ant_rx_cfg(struct cedar_phy *phy, bool auto_en, uint8_t ant0,
                      uint8_t ant1);
/* Holding the radio on the Wi-Fi channel for Bluetooth-side code, and
 * the front-end TX delay it must allow for (sections 4 and 5). */
void cedar_phy_force_wifi_chan(struct cedar_phy *phy);
void cedar_phy_unforce_wifi_chan(struct cedar_phy *phy);
uint16_t cedar_phy_get_fetx_delay(struct cedar_phy *phy);
/* Long-range mode off, receiver enable, init option (sections 6, 7). */
void cedar_phy_disable_low_rate(struct cedar_phy *phy);
void cedar_phy_wifi_enable_set(struct cedar_phy *phy, uint8_t enable);
void cedar_phy_init_param_set(struct cedar_phy *phy, uint8_t param);
/* Version information (section 8). */
uint32_t cedar_phy_get_rf_cal_version(struct cedar_phy *phy);
const char *cedar_get_phy_version_str(struct cedar_phy *phy);
/* TX power ceiling, 0.25 dBm (section 9). */
void cedar_phy_set_most_tpw(struct cedar_phy *phy, int8_t power);
int8_t cedar_phy_get_most_tpw(struct cedar_phy *phy);
/* Receiver sensitivity: ignore signals weaker than this many dBm; 0
 * restores normal sensitivity (section 10). */
void cedar_set_rx_sense(struct cedar_phy *phy, int dbm);

/*
 * Background TX power tracking (spec/tx_tracking.md).
 */

/* One step of closed-loop TX power tracking and of VCO capacitor
 * tracking (tx_pwctrl_background).  apply: non-zero lets the loop
 * change the gains; print: non-zero adds a diagnostic line.  Only the
 * low eight bits of each count. */
void cedar_tx_pwctrl_background(struct cedar_phy *phy, int apply, int print);
/* Its parts: request one detector measurement, prepare the ADC for
 * the detector, read the temperature sensor, the expected gain change
 * between two temperature codes, one step of capacitor tracking
 * (sections 3, 4, 6, 7, 8). */
void cedar_pwdet_arm(struct cedar_phy *phy);
void cedar_pwdet_adc_setup(void);
uint8_t cedar_temp_read(void);
int16_t cedar_temp_gain_step(uint8_t ref_code, uint8_t code);
void cedar_synth_cap_track(struct cedar_phy *phy);
/* ROM-table entries 75, 93, 103 and 104 (section 9): the detector's
 * raw conversions, a logarithm in 48 units per factor of two, the
 * detector reading as a power in 1/16 dB plus an offset, and the loop
 * filter. */
void cedar_rom75_read_sar_dout(uint16_t *out);
int16_t cedar_rom93_linear_to_db(int32_t x, uint8_t frac_bits);
int16_t cedar_rom103_get_sar_dout(uint16_t offset);
int8_t cedar_rom104_get_pwctrl_correct(int16_t err, int16_t *acc,
                                       uint8_t shift, uint8_t step);

/*
 * Initialisation, radio side (spec/init_defaults.md).
 */

/* Internal I2C: the two low-level accessors (ROM-table entries 37 and
 * 39), a write on several masters at once, and the abort of transfers
 * left hanging (sections 2.1, 2.2, 2.4, 2.5). */
uint8_t cedar_rom37_chip_i2c_read_reg(struct cedar_phy *phy, uint8_t block,
                                      uint8_t host, uint8_t reg);
void cedar_rom39_chip_i2c_write_reg(struct cedar_phy *phy, uint8_t block,
                                    uint8_t host, uint8_t reg, uint8_t data);
void cedar_i2c_burst_write(uint8_t n, const uint8_t *block,
                           const uint8_t *host, const uint8_t *reg,
                           const uint8_t *data);
void cedar_i2c_master_reset(void);
/* Parallel bus (ROM-table entries 43, 46, 48, 54; section 3) and the
 * sample clock gates (entries 15, 16; section 4.1). */
void cedar_rom43_pbus_force_mode(bool on);
void cedar_rom46_pbus_force_test(uint8_t bus, uint8_t word, uint16_t value);
void cedar_rom48_pbus_debugmode(void);
void cedar_rom54_pbus_xpd_tx_on(uint16_t pa, uint16_t bb);
void cedar_rom15_set_txclk_en(bool en);
void cedar_rom16_set_rxclk_en(bool en);
/* Hold transmitter and receiver off, or release them (section 4.2). */
void cedar_txrx_force(bool on);
/* Reset of the RF digital part (section 5). */
void cedar_rf_digital_reset(void);
/* The RF half of init and the parts wake-up reuses (section 6). */
void cedar_init_rf_half(struct cedar_phy *phy);
void cedar_rf_power_up(bool wake);
void cedar_i2c_defaults(struct cedar_phy *phy);
void cedar_seq_defaults(void);
/* Program the hardware channel sequencer (section 7). */
void cedar_seq_program(struct cedar_phy *phy);
/* Lists of parallel bus words (ROM-table entry 12; section 8) and the
 * forced-mode default words (section 9). */
void cedar_rom12_set_pbus_mem(void);
void cedar_pbus_default_words(void);

/* Synthesiser primitives used at every boot (spec/init_entry.md
 * section 2, spec/cal_data.md 3.2 and 3.3); ROM-table entries 56, 57,
 * 59 and 60. */
void cedar_freq_mem_store_record(uint8_t record, const uint32_t *words);
void cedar_freq_mem_reload(struct cedar_phy *phy, const uint8_t *records);
void cedar_rom56_rfpll_reset(void);
void cedar_rom57_restart_cal(void);
void cedar_rom59_wait_rfpll_cal_end(void);
void cedar_rom60_rfpll_set_freq(uint32_t freq_mhz, uint8_t xtal,
                                int16_t offset, uint8_t *out);

/* The calibration data block (spec/cal_data.md sections 2 to 5). */
int cedar_cal_data_check(bool check, uint8_t *cal_data,
                         const uint8_t *init_data);
void cedar_cal_data_restore(struct cedar_phy *phy, const uint8_t *cal_data);
void cedar_cal_data_reference(const uint8_t *cal_data, uint8_t *ref);
int cedar_cal_data_compare(const struct cedar_phy *phy, const uint8_t *ref);
void cedar_cal_data_export(const struct cedar_phy *phy, uint8_t *cal_data);

/* Calibrations (spec/cal_synth_rc.md): the synthesiser at every
 * frequency with the frequency memory fill, and the RC time constant
 * with the filter codes computed from it. */
void cedar_synth_calibrate_all(struct cedar_phy *phy);
void cedar_synth_calibrate_one(struct cedar_phy *phy, uint16_t freq_mhz,
                               int16_t offset, uint8_t *divider,
                               uint8_t *result);
void cedar_synth_rx_cap_write(uint8_t level);
uint8_t cedar_synth_bt_rx_cap_byte(uint8_t reg);
void cedar_rc_filter_measure(struct cedar_phy *phy);
void cedar_rc_filter_codes(struct cedar_phy *phy, uint8_t raw);

/* TX calibrations with the test tone and the power detector
 * (spec/cal_tx_power.md): the shared helpers, then the tuning of the
 * output network, the supply and temperature reference, and the power
 * calibration. */
void cedar_txcal_mode_on(struct cedar_phy *phy, uint8_t pa_flag);
void cedar_rom73_txcal_work_mode(void);
int16_t cedar_rom76_get_fm_sar_dout(int16_t *sig, int16_t *ref);
int16_t cedar_rom95_meas_tone_pwr_db(struct cedar_phy *phy, int8_t atten);
void cedar_rom97_rfcal_pwrctrl(uint8_t tone, const uint8_t *target,
                               uint8_t n, uint8_t base, int8_t *out,
                               uint16_t offset, int8_t start, bool print);
void cedar_rom92_rfcal_txcap(uint8_t tone, uint8_t atten, bool print,
                             uint8_t *out);
void cedar_tx_cap_tune(struct cedar_phy *phy);
uint16_t cedar_rom102_phy_get_vdd33(void);
void cedar_supply_temp_ref(struct cedar_phy *phy);
void cedar_tx_power_calibrate(struct cedar_phy *phy, uint8_t opt);
void cedar_tx_power_cal_channel(struct cedar_phy *phy, uint8_t channel,
                                uint8_t opt);
void cedar_tx_power_gain_choice(struct cedar_phy *phy);
int16_t cedar_tx_power_backoff_search(struct cedar_phy *phy, bool *linear);

/* TX DC and TX I/Q calibration, Wi-Fi and Bluetooth
 * (spec/cal_tx_dc_iq.md). */
uint16_t cedar_rom68_index_to_txbbgain(uint8_t index);
void cedar_rom70_txdc_cal_v70(uint16_t *out);
void cedar_tx_dc_calibrate(struct cedar_phy *phy);
void cedar_bt_tx_dc_calibrate(struct cedar_phy *phy);
void cedar_rom78_txiq_get_mis_pwr(uint8_t sel, uint8_t atten, int16_t step,
                                  int16_t *p1, int16_t *p2, bool flag);
void cedar_txiq_cover(uint8_t atten, int16_t step, int8_t *out, bool flag);
void cedar_txiq_cal_one(struct cedar_phy *phy, uint16_t bb_gain,
                        uint16_t *dc_row, uint16_t *out, uint8_t tone,
                        uint8_t atten, uint8_t mode);
void cedar_tx_iq_calibrate(struct cedar_phy *phy);
void cedar_bt_tx_iq_calibrate(struct cedar_phy *phy);

/* RX calibrations (spec/cal_rx.md): the baseband estimator
 * (ROM-table entries 81 to 84) with the "quietest of several" helper,
 * the RX DC calibration with its parts, and the RX I/Q calibration. */
void cedar_rom81_iq_est_enable(bool unused, uint16_t n);
void cedar_rom82_iq_est_disable(void);
void cedar_rom83_dc_iq_est(bool unused, uint16_t n, int32_t *out);
void cedar_est_quietest(uint16_t n, int32_t *out);
void cedar_rom84_pbus_rx_dco_cal(uint16_t n, int16_t *c, uint16_t delay_us,
                                 bool print, bool print2);
void cedar_rx_dc_retune(struct cedar_phy *phy, int8_t channel);
uint8_t cedar_rx_dc_step(uint8_t mode, uint16_t n, int16_t *c);
void cedar_rx_dc_order(uint32_t *chdc, const uint8_t *flag);
void cedar_rx_dc_sweep(struct cedar_phy *phy, bool bt, uint8_t first,
                       uint8_t end, const uint8_t *rf, uint8_t n_rf);
void cedar_rx_dc_calibrate(struct cedar_phy *phy, bool bt, const uint8_t *rf,
                           uint8_t n_rf);
void cedar_rx_iq_calibrate(struct cedar_phy *phy, bool bt, int16_t tone,
                           uint16_t *out, bool print);

/* Bluetooth TX power calibration (spec/cal_bt_tx.md section 2), and
 * three functions outside the init path (section 3): rerun the RX
 * gain set-up with a number of top RF gain settings left out, the
 * same as a choice of two (rx_gain_level: non-zero is what init does,
 * zero the full RF gain range), and the switch of Bluetooth TX power
 * tracking (phy_bt_power_track).  The reruns cost a Wi-Fi RX DC
 * calibration and leave the synthesiser at 2437 MHz; gating the
 * receiver and returning to the channel are the caller's business. */
uint16_t cedar_bt_bb_gain(uint16_t index);
void cedar_bt_tx_power_calibrate(struct cedar_phy *phy);
void cedar_rx_gain_rerun(struct cedar_phy *phy, uint8_t drop);
void cedar_rx_gain_level(struct cedar_phy *phy, bool level);
void cedar_phy_bt_power_track(struct cedar_phy *phy, uint8_t enable);
void cedar_temp_sensor_setup(void);

/* What a build without the reference library needs beyond the above
 * (spec/standalone.md): the install of our entries into the ROM's
 * function table with the six entries that exist only for it, and
 * seven small entry points of the stock Wi-Fi library and of
 * CedarMAC's CSI code, each named after its link name. */
void cedar_rom_table_install(struct cedar_phy *phy, void (**table)(void));
void cedar_rom18_start_tx_tone(int en1, int freq1, int att1, int en2,
                               int freq2, int att2);
void cedar_rom20_bb_bss_bw_40_en(int on);
void cedar_rom23_bb_tx_ht20_cen(int on);
int16_t cedar_rom31_phy_get_noisefloor(void);
int16_t cedar_rom32_check_noise_floor(void);
uint8_t cedar_rom100_get_rf_gain_qdb(uint8_t index);
uint32_t cedar_bb_wdt_get_status(struct cedar_phy *phy);
int cedar_phy_change_channel_nomac(struct cedar_phy *phy, uint16_t freq_mhz,
                                   bool home, bool reset, int8_t bw_cfg);
void cedar_phy_enable_low_rate(struct cedar_phy *phy);
void cedar_phy_chan_dump_cfg(struct cedar_phy *phy, bool shift_force_en,
                             uint8_t shift_force, bool lltf_en,
                             bool htltf_en, bool stbc_htltf2_en);
void cedar_phy_chan_filt_set(struct cedar_phy *phy, bool filt_en,
                             bool merge_en);
void cedar_ant_wifitx_cfg(struct cedar_phy *phy, uint8_t ant0, uint8_t ant1);
void cedar_ant_wifirx_cfg(struct cedar_phy *phy, bool auto_en, uint8_t ant0,
                          uint8_t ant1);

/* Baseband half (spec/init_baseband.md): steps B1..B16, the RX gain
 * tables, the register init; ROM-table entries 71 and 105. */
void cedar_init_bb_half(struct cedar_phy *phy);
void cedar_rx_gain_init(struct cedar_phy *phy, uint16_t freq_mhz,
                        uint8_t drop);
void cedar_init_registers(struct cedar_phy *phy);
void cedar_rom71_en_pwdet(void);
void cedar_rom105_tx_pwctrl_bg_init(void);

/* MAC protection, frequency offset (spec/init_entry.md sections 3
 * and 4). */
void cedar_mac_protect_on(void);
void cedar_mac_protect_off(void);
void cedar_set_channel_protected(struct cedar_phy *phy, uint8_t channel,
                                 uint8_t bw_cfg);
void cedar_apply_freq_offset(struct cedar_phy *phy, int16_t offset);

/* Entry points (spec/init_entry.md sections 1, 5, 6):
 * register_chipv7_phy, phy_wakeup_init, phy_close_rf. */
int cedar_register_chipv7_phy(struct cedar_phy *phy, const uint8_t *init_data,
                              uint8_t *cal_data, int cal_mode);
void cedar_phy_wakeup_init(struct cedar_phy *phy);
void cedar_phy_close_rf(struct cedar_phy *phy);

#endif /* CEDAR_PHY_H */
