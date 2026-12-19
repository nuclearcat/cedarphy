/*
 * cedarphy: state and entry points of the channel-change path.
 *
 * Written from the specifications under spec/ only.
 */
#ifndef CEDAR_PHY_H
#define CEDAR_PHY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define CEDAR_INIT_DATA_LEN   128
#define CEDAR_NUM_LEVELS      6
#define CEDAR_NUM_CLASSES     17
#define CEDAR_NUM_SLOTS       8
#define CEDAR_NUM_GROUPS      3
#define CEDAR_CHAN_DATA_LEN   20
#define CEDAR_SRC_MAP_LEN     11

/* One clock-harmonic source, spec/spur.md "Inputs from init data". */
struct cedar_spur_source {
    uint16_t num;
    uint8_t  den;
    uint16_t en;
};

/* Board parameters, spec/init_data.md. */
struct cedar_board {
    uint8_t version;
    uint8_t xtal_sel;                       /* resolved: 0, 1 or 2 */
    int8_t  rx_comp[CEDAR_NUM_GROUPS];      /* C[g] */
    int8_t  rx_comp_second[CEDAR_NUM_GROUPS];
    int8_t  rx_comp_third[CEDAR_NUM_GROUPS];
    int8_t  bt_rx_offset[CEDAR_NUM_GROUPS]; /* B[g] */
    uint8_t target_power[CEDAR_NUM_LEVELS];
    uint8_t rate_level[8];                  /* R[0..7] */
    uint8_t dsss_override_en;
    uint8_t dsss_override[2];
    uint8_t limit_mode;
    uint8_t limit_20_first[14];             /* "a", channels 1..14 */
    uint8_t limit_20_second[14];            /* "c", channels 1..14 */
    uint8_t limit_40_first[5];              /* "w" */
    uint8_t limit_40_second[4];             /* "h" */
    uint8_t pwdet_option;
    struct cedar_spur_source spur[3];
    uint8_t force_freq_offset_en;
    int8_t  force_freq_offset;
};

/* Values produced by calibration at init (spec/state.md, "Saved
 * calibration block"); the layout here is our own. */
struct cedar_cal {
    uint32_t done_flags;
    int16_t  backoff_anchor[4];
    uint16_t tx_dc[5][4];
    uint16_t tx_iq[2];
    uint16_t rx_iq[4];
    uint8_t  tx_cap[12];
    int16_t  rx_noise;
    int8_t   channel;
    uint8_t  ht40;
    int8_t   bw_cfg;
    uint8_t  filter_cap[4];                 /* F[0..3] */
    uint8_t  level_target[CEDAR_NUM_LEVELS];
    int8_t   tx_atten[4][CEDAR_NUM_LEVELS]; /* anchor x level */
    uint8_t  rx_gain_max;
    int16_t  track_atten;
    int8_t   track_power;
    uint16_t cal_pa_code;
    uint16_t cal_bb_gain;
};

#define CEDAR_CAL_FLAG_SYNTH_DATA  (1u << 4)

struct cedar_phy {
    struct cedar_board board;
    struct cedar_cal   cal;

    /* RX DC tables, spec/state.md and spec/rx_gain.md */
    uint32_t rf_dc[34];
    uint32_t bb_dc[4];
    uint8_t  rx_bb_entries;                 /* n_bb */
    uint8_t  rx_top_rf_gain;                /* rf */

    /* TX power, spec/tx_power.md */
    int8_t   ch14_max_power;
    int8_t   normal_max_power;
    int8_t   max_power;                     /* Pmax */
    int8_t   effective_max_power;
    uint16_t cur_pa_code;
    uint16_t cur_bb_gain;
    uint8_t  floor_level;                   /* M */
    int16_t  user_backoff;
    int8_t   vdd_offset;
    uint8_t  class_level[CEDAR_NUM_CLASSES];  /* IDX */
    int8_t   slot_gain[CEDAR_NUM_SLOTS];      /* GT */
    uint8_t  class_power[CEDAR_NUM_CLASSES];  /* TP */
    bool     long_range;
    bool     gain_forced;
    /* The next three, and sw_retune_active below, are flags that a
     * hybrid build copies back to the original.  They are kept as the
     * byte imported so that an untouched flag goes back unchanged
     * (spec/state.md, copy-back rule); the code writes 1 or 0. */
    uint8_t  tracking_disabled;
    uint8_t  limit_changed;
    uint8_t  skip_power_detect_once;

    /* Receiver */
    int8_t   cca_correction;

    /* Channel-change control, spec/channel_change.md */
    bool     ch14_filter_en;
    bool     reentry;
    bool     initialised;
    bool     keep_hw_switch_off;
    bool     hold_wifi_channel;
    uint8_t  sw_retune_active;

    /* Synthesiser, spec/synthesiser.md */
    int16_t  freq_offset;
    int16_t  freq_corr_applied;
    bool     wifi_channels_only;
    uint8_t  chan_data[CEDAR_CHAN_DATA_LEN];  /* D */
    uint8_t  chan_src_map[CEDAR_SRC_MAP_LEN]; /* S */
};

/* Zero the state and set the non-zero initial values of spec/state.md. */
void cedar_phy_reset(struct cedar_phy *phy);

/* spec/init_data.md */
void cedar_parse_init_data(struct cedar_phy *phy, const uint8_t *init_data);

/* spec/channel_change.md section 1 (chip_v7_set_chan_nomac) */
void cedar_set_channel(struct cedar_phy *phy, uint8_t channel,
                       uint8_t bw_cfg);
/* section 2; also ROM-table entries 0 and 2 / 1 and 3 */
void cedar_agc_disable(void);
void cedar_agc_enable(void);
void cedar_rom0_phy_disable_agc(void);
void cedar_rom1_phy_enable_agc(void);
void cedar_rom2_disable_agc(void);
void cedar_rom3_enable_agc(void);
/* section 6 (phy_dis_hw_set_freq / phy_en_hw_set_freq) */
void cedar_hw_freq_switch_off(void);
void cedar_hw_freq_switch_on(struct cedar_phy *phy);
/* sections 4 and 5 */
uint16_t cedar_synth_retune(struct cedar_phy *phy, int8_t channel,
                            uint8_t xtal_sel, int16_t freq_offset);
void cedar_synth_sw_retune(struct cedar_phy *phy, uint8_t code,
                           int16_t freq_offset, uint8_t xtal_sel);
/* sections 7, 7.2, 8, 9 */
void cedar_channel_settings(struct cedar_phy *phy, int8_t channel);
void cedar_rx_gain_compensate(struct cedar_phy *phy, int8_t offset);
void cedar_bb_reset(void);
void cedar_ch14_filter(struct cedar_phy *phy, bool on);
/* sections 7.1, 7.3, 7.4: ROM-table entries 33, 91, 90 */
void cedar_rom33_set_noise_floor(struct cedar_phy *phy, int16_t noise);
void cedar_rom91_set_txcap_reg(uint8_t *values, uint8_t channel);
int8_t cedar_rom90_chan_interp(int8_t *anchors, uint8_t channel);

/* spec/synthesiser.md */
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

/* spec/bandwidth.md */
void cedar_bw_apply(struct cedar_phy *phy, int8_t cfg);
void cedar_bw_analog_filter(struct cedar_phy *phy, bool ht40);
void cedar_bw_tx_delay(bool ht40);
void cedar_rom28_bss_cbw40_dig(int on);
void cedar_rom29_cbw2040_cfg(bool on);

/* spec/spur.md: ROM-table entry 25 */
int cedar_rom25_spur_coef_cfg(struct cedar_phy *phy, int8_t channel,
                              uint16_t freq_mhz, int8_t bw_cfg);
int cedar_spur_harmonic_offset(uint16_t freq_mhz, int half_bw_mhz,
                               uint16_t num, uint8_t den);

/* spec/tx_power.md */
void cedar_set_max_tx_power(struct cedar_phy *phy, int8_t power);
int cedar_tx_digital_gain(struct cedar_phy *phy, int8_t channel);
void cedar_tx_slot_select_normal(struct cedar_phy *phy);
void cedar_tx_slot_select_fixed(void);
void cedar_tx_gain_mem_write(struct cedar_phy *phy, uint16_t pa_code,
                             uint16_t bb_gain);
int16_t cedar_tx_analog_gain_select(int16_t request, uint16_t *pa_code,
                                    uint16_t *bb_gain, bool wifi_mode);
void cedar_rom13_write_gain_mem(uint32_t word_a, uint32_t word_b,
                                uint8_t addr);
uint8_t cedar_rom67_txbbgain_to_index(uint16_t bb_gain);

/* spec/rx_gain.md "Rewrite on channel change" */
void cedar_rx_gain_rewrite_top(struct cedar_phy *phy);

#endif /* CEDAR_PHY_H */
