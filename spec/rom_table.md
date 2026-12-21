# The ROM function table

Target: classic ESP32. Generated part produced by
`analysis/rom_table.py`; see `analysis/README.md`.

## What it is

The ESP32 mask ROM contains a large part of the PHY code. It is not
called at fixed addresses. ROM keeps a table of 106 function pointers in
RAM at `g_phyFuns_instance` (0x3ffae0c4) and `phy_get_romfuncs()`
returns its address. ROM PHY functions call each other through this
table, and so does the library.

The table is ordinary writable RAM. Its initial contents come from the
ROM's data image and are the same in ROM revisions 0 and 300.

## What the original library does with it

During the first `register_chipv7_phy` (`spec/init_entry.md` 1.2
step 4; the install routine at 0x400d309c has no other caller, so
neither a later call nor `phy_wakeup_init` installs anything again:
the table is RAM that stays as it is) the library:

1. calls `phy_get_romfuncs()` and stores the result in its exported
   pointer `g_phyFuns`;
2. overwrites 47 entries with functions of its own (column "Replaced"
   below). Entries 0 and 2 receive the same function, as do 1 and 3, so
   there are 45 distinct replacements.

From then on a replaced entry is used by everyone who calls through the
table: the library, `librtc.a`, and ROM functions that were not
replaced. The replacements are fixes or chip-revision updates to the ROM
versions.

## Consequences for a reimplementation

- `g_phyFuns` must exist and point at a valid table before any ROM PHY
  function or `librtc.a` function runs.
- For each entry there is a choice: keep the ROM function, or install a
  new one. Keeping it means depending on ROM code that the original
  authors chose to replace, so the 47 replaced entries need their own
  behaviour specs; the 59 others can be used as they are, as black boxes
  with the signatures below.
- An entry that ROM code calls internally must be installed in the table
  even if our own code calls its implementation directly.
- The last column counts places in the original library that call the
  entry through the table. Zero means only ROM code or other binaries
  use it, or nobody does.

## Table

Signatures are the call interface of each entry. An empty parameter list
`()` means the original declaration gave none.

| # | Offset | ROM function | ROM address | Signature | Replaced | Library call sites |
|--:|-------:|--------------|-------------|-----------|:--------:|--:|
| 0 | 0 | `rom_phy_disable_agc` | 0x40002f6c | `void (void)` | yes | 0 |
| 1 | 4 | `rom_phy_enable_agc` | 0x40002f88 | `void (void)` | yes | 0 |
| 2 | 8 | `rom_disable_agc` | 0x40002fa4 | `void ()` | yes | 1 |
| 3 | 12 | `rom_enable_agc` | 0x40002fcc | `void ()` | yes | 1 |
| 4 | 16 | `rom_phy_disable_cca` | 0x40003000 | `void (void)` |  | 0 |
| 5 | 20 | `rom_phy_enable_cca` | 0x4000302c | `void (void)` |  | 0 |
| 6 | 24 | `rom_pow_usr` | 0x40003044 | `unsigned (unsigned, unsigned)` |  | 0 |
| 7 | 28 | `rom_gen_rx_gain_table` | 0x40003e3c | `uint8_t (uint32_t *, uint8_t, uint16_t *, int8_t *, uint8_t, bool)` |  | 0 |
| 8 | 32 | `rom_set_loopback_gain` | 0x40003060 | `void (uint16_t, uint16_t, uint16_t)` |  | 1 |
| 9 | 36 | `rom_set_cal_rxdc` | 0x400030b8 | `void (uint8_t, uint8_t, uint32_t *)` |  | 0 |
| 10 | 40 | `rom_loopback_mode_en` | 0x400030f8 | `void (bool)` |  | 2 |
| 11 | 44 | `rom_get_data_sat` | 0x4000312c | `int32_t (int32_t, int32_t, int32_t)` |  | 4 |
| 12 | 48 | `rom_set_pbus_mem` | 0x400031a4 | `void ()` | yes | 1 |
| 13 | 52 | `rom_write_gain_mem` | 0x4000348c | `void (uint32_t, uint32_t, uint8_t)` | yes | 3 |
| 14 | 56 | `rom_rx_gain_force` | 0x4000351c | `void (int, int)` |  | 0 |
| 15 | 60 | `rom_set_txclk_en` | 0x40003564 | `void (bool)` | yes | 4 |
| 16 | 64 | `rom_set_rxclk_en` | 0x40003594 | `void (bool)` | yes | 2 |
| 17 | 68 | `rom_start_tx_tone_step` | 0x400035d0 | `void (bool, int16_t, uint8_t, bool, int16_t, uint8_t)` |  | 7 |
| 18 | 72 | `rom_start_tx_tone` | 0x400036b4 | `void (int, int, int, int, int, int)` | yes | 0 |
| 19 | 76 | `rom_stop_tx_tone` | 0x40003f98 | `void (int)` |  | 5 |
| 20 | 80 | `rom_bb_bss_bw_40_en` | 0x4000401c | `void (int)` | yes | 0 |
| 21 | 84 | `rom_clk_force_on_vit` | 0x40003710 | `void (int)` |  | 0 |
| 22 | 88 | `rom_bb_rx_ht20_cen_bcov_en` | 0x40003734 | `void (int)` |  | 0 |
| 23 | 92 | `rom_bb_tx_ht20_cen` | 0x40003760 | `void (int)` | yes | 0 |
| 24 | 96 | `rom_spur_reg_write_one_tone` | 0x400037f0 | `void (uint8_t, int)` |  | 1 |
| 25 | 100 | `rom_spur_coef_cfg` | 0x40003ac8 | `int (int8_t, uint16_t, int8_t)` | yes | 1 |
| 26 | 104 | `rom_bb_wdg_test_en` | 0x40003b70 | `void (int, int, int, int, int, int)` |  | 0 |
| 27 | 108 | `rom_mhz2ieee` | 0x4000404c | `int8_t (uint16_t, uint32_t)` |  | 2 |
| 28 | 112 | `rom_bb_bss_cbw40_dig` | 0x40003bac | `void (int)` | yes | 1 |
| 29 | 116 | `rom_cbw2040_cfg` | 0x400040b0 | `void (bool)` | yes | 1 |
| 30 | 120 | `rom_noise_floor_auto_set` | 0x40003bdc | `void ()` |  | 1 |
| 31 | 124 | `rom_phy_get_noisefloor` | 0x40003c2c | `int16_t ()` | yes | 0 |
| 32 | 128 | `rom_check_noise_floor` | 0x40003c78 | `int16_t ()` | yes | 1 |
| 33 | 132 | `rom_set_noise_floor` | 0x40003d48 | `void (int16_t)` | yes | 4 |
| 34 | 136 | `rom_chip_v7_rx_rifs_en` | 0x40003d90 | `void (uint8_t)` |  | 0 |
| 35 | 140 | `rom_rtc_mem_backup` | 0x40003db4 | `uint32_t (int, int, int)` |  | 0 |
| 36 | 144 | `rom_rtc_mem_recovery` | 0x40003df4 | `uint32_t (int, int, int)` |  | 0 |
| 37 | 148 | `rom_chip_i2c_readReg` | 0x40004110 | `uint8_t (uint8_t, uint8_t, uint8_t)` | yes | 0 |
| 38 | 152 | `rom_i2c_readReg` | 0x40004148 | `uint8_t (uint8_t, uint8_t, uint8_t)` |  | 10 |
| 39 | 156 | `rom_chip_i2c_writeReg` | 0x40004168 | `void (uint8_t, uint8_t, uint8_t, uint8_t)` | yes | 0 |
| 40 | 160 | `rom_i2c_writeReg` | 0x400041a4 | `void (uint8_t, uint8_t, uint8_t, uint8_t)` |  | 19 |
| 41 | 164 | `rom_i2c_readReg_Mask` | 0x400041c0 | `uint8_t (uint8_t, uint8_t, uint8_t, uint8_t, uint8_t)` |  | 8 |
| 42 | 168 | `rom_i2c_writeReg_Mask` | 0x400041fc | `void (uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t)` |  | 18 |
| 43 | 172 | `rom_pbus_force_mode` | 0x40004270 | `void (bool)` | yes | 1 |
| 44 | 176 | `rom_pbus_rd_addr` | 0x40004334 | `uint32_t (uint8_t, uint8_t)` |  | 0 |
| 45 | 180 | `rom_pbus_rd_shift` | 0x40004374 | `uint32_t (uint8_t, uint8_t)` |  | 0 |
| 46 | 184 | `rom_pbus_force_test` | 0x400043c0 | `void (uint8_t, uint8_t, uint16_t)` | yes | 14 |
| 47 | 188 | `rom_pbus_rd` | 0x40004414 | `uint16_t (uint8_t, uint8_t)` |  | 9 |
| 48 | 192 | `rom_pbus_debugmode` | 0x40004458 | `void (void)` | yes | 7 |
| 49 | 196 | `rom_pbus_workmode` | 0x4000446c | `void (void)` |  | 7 |
| 50 | 200 | `rom_pbus_set_rxgain` | 0x40004480 | `void (uint32_t)` |  | 1 |
| 51 | 204 | `rom_pbus_xpd_rx_off` | 0x40004508 | `void ()` |  | 2 |
| 52 | 208 | `rom_pbus_xpd_rx_on` | 0x4000453c | `void (uint16_t)` |  | 4 |
| 53 | 212 | `rom_pbus_xpd_tx_off` | 0x40004590 | `void ()` |  | 1 |
| 54 | 216 | `rom_pbus_xpd_tx_on` | 0x400045e0 | `void (uint16_t, uint16_t)` | yes | 2 |
| 55 | 220 | `rom_pbus_set_dco` | 0x40004638 | `void (uint16_t *)` |  | 8 |
| 56 | 224 | `rom_rfpll_reset` | 0x40004680 | `void (void)` | yes | 1 |
| 57 | 228 | `rom_restart_cal` | 0x400046e0 | `void (void)` | yes | 1 |
| 58 | 232 | `rom_write_rfpll_sdm` | 0x40004740 | `void (uint8_t *)` |  | 1 |
| 59 | 236 | `rom_wait_rfpll_cal_end` | 0x400047a8 | `void (void)` | yes | 1 |
| 60 | 240 | `rom_rfpll_set_freq` | 0x400047f8 | `void (uint32_t, uint8_t, int16_t, uint8_t *)` | yes | 1 |
| 61 | 244 | `rom_set_channel_freq` | 0x40004880 | `uint16_t (int8_t, uint8_t, int16_t)` |  | 1 |
| 62 | 248 | `rom_phy_freq_correct` | 0x40004b44 | `void (bool, int16_t)` |  | 1 |
| 63 | 252 | `rom_set_rf_freq_offset` | 0x40004ca8 | `void (uint8_t, uint16_t, int16_t)` |  | 1 |
| 64 | 256 | `rom_chip_v7_rx_init` | 0x40004cec | `void (void)` |  | 0 |
| 65 | 260 | `rom_chip_v7_tx_init` | 0x40004d18 | `void (void)` |  | 0 |
| 66 | 264 | `rom_chip_v7_bt_init` | 0x40004d8c | `void (void)` |  | 0 |
| 67 | 268 | `rom_txbbgain_to_index` | 0x40004dc0 | `uint8_t (uint16_t)` | yes | 3 |
| 68 | 272 | `rom_index_to_txbbgain` | 0x40004df8 | `uint16_t (uint8_t)` | yes | 0 |
| 69 | 276 | `rom_txdc_cal_init` | 0x40004e10 | `void (uint16_t *, uint16_t, uint16_t, bool)` |  | 1 |
| 70 | 280 | `rom_txdc_cal_v70` | 0x40004ea4 | `void (int16_t *)` | yes | 2 |
| 71 | 284 | `rom_en_pwdet` | 0x4000506c | `void ()` | yes | 2 |
| 72 | 288 | `?` | 0x00000000 | `void ()` |  | 0 |
| 73 | 292 | `rom_txcal_work_mode` | 0x4000510c | `void ()` | yes | 4 |
| 74 | 296 | `rom_txiq_set_reg` | 0x40005154 | `int8_t (int8_t, bool)` |  | 2 |
| 75 | 300 | `rom_read_sar_dout` | 0x400051c0 | `void (uint16_t *)` | yes | 3 |
| 76 | 304 | `rom_get_fm_sar_dout` | 0x40005204 | `int16_t (int16_t *, int16_t *)` | yes | 0 |
| 77 | 308 | `rom_txtone_linear_pwr` | 0x40005290 | `int16_t (bool)` |  | 3 |
| 78 | 312 | `rom_txiq_get_mis_pwr` | 0x400052dc | `void (bool, uint8_t, int16_t, int16_t *, int16_t *, bool)` | yes | 1 |
| 79 | 316 | `rom_txiq_cover` | 0x4000538c | `void (uint8_t, int16_t, int8_t *, bool)` |  | 0 |
| 80 | 320 | `rom_abs_temp` | 0x400054f0 | `int32_t (int32_t)` |  | 5 |
| 81 | 324 | `rom_iq_est_enable` | 0x40005514 | `void (bool, uint16_t)` | yes | 3 |
| 82 | 328 | `rom_iq_est_disable` | 0x40005590 | `void ()` | yes | 3 |
| 83 | 332 | `rom_dc_iq_est` | 0x400055c8 | `void (bool, uint16_t, int32_t *)` | yes | 2 |
| 84 | 336 | `rom_pbus_rx_dco_cal` | 0x40005620 | `void (uint16_t, int16_t *, uint16_t, bool, bool)` | yes | 2 |
| 85 | 340 | `rom_rxiq_get_mis` | 0x400058e4 | `void (uint8_t, int8_t *, bool)` |  | 0 |
| 86 | 344 | `rom_rxiq_set_reg` | 0x40005a00 | `int8_t (int8_t, bool)` |  | 0 |
| 87 | 348 | `rom_rxiq_cover_mg_mp` | 0x40005a68 | `void (uint8_t, int8_t *, int8_t *, bool)` |  | 0 |
| 88 | 352 | `rom_rfcal_rxiq` | 0x40005b4c | `void (uint8_t, int16_t, uint8_t, int8_t *, bool)` |  | 0 |
| 89 | 356 | `rom_get_rfcal_rxiq_data` | 0x40005bbc | `uint16_t (int16_t, uint8_t, bool)` |  | 1 |
| 90 | 360 | `rom_set_chan_cal_interp` | 0x40005ce0 | `int8_t (int8_t *, uint8_t)` | yes | 2 |
| 91 | 364 | `rom_set_txcap_reg` | 0x40005d50 | `void (uint8_t *, uint8_t)` | yes | 5 |
| 92 | 368 | `rom_rfcal_txcap` | 0x40005dec | `void (uint8_t, uint8_t, bool, uint8_t *)` | yes | 1 |
| 93 | 372 | `rom_linear_to_db` | 0x40005f64 | `int16_t (int, uint8_t)` |  | 2 |
| 94 | 376 | `rom_get_power_db` | 0x40005fc8 | `int16_t (uint16_t)` |  | 3 |
| 95 | 380 | `rom_meas_tone_pwr_db` | 0x40006004 | `int16_t (int8_t)` | yes | 0 |
| 96 | 384 | `?` | 0x00000000 | `int16_t (uint8_t *)` |  | 0 |
| 97 | 388 | `rom_rfcal_pwrctrl` | 0x40006058 | `void (uint8_t, uint8_t *, uint8_t, uint8_t, int8_t *, uint16_t, int8_t, bool)` | yes | 0 |
| 98 | 392 | `rom_tx_atten_set_interp` | 0x400061cc | `void (int8_t *, uint8_t, int8_t)` |  | 0 |
| 99 | 396 | `rom_target_power_add_backoff` | 0x40006268 | `void (uint8_t *, uint8_t *, int16_t)` |  | 2 |
| 100 | 400 | `rom_get_rf_gain_qdb` | 0x40006290 | `uint8_t (uint8_t)` | yes | 0 |
| 101 | 404 | `rom_correct_rf_ana_gain` | 0x400062a8 | `void (int8_t *, uint16_t *, uint16_t *)` |  | 0 |
| 102 | 408 | `rom_phy_get_vdd33` | 0x4000642c | `uint16_t ()` | yes | 1 |
| 103 | 412 | `rom_get_sar_dout` | 0x40006564 | `int16_t (uint16_t)` |  | 1 |
| 104 | 416 | `rom_get_pwctrl_correct` | 0x400065d4 | `int8_t (int16_t, int16_t *, uint8_t, uint8_t)` |  | 0 |
| 105 | 420 | `rom_tx_pwctrl_bg_init` | 0x4000662c | `void ()` | yes | 1 |

## Meaning of the entries (not normative)

What each function is for, as far as the public ROM name, the ROM code
and the specified replacements show. "**Known** (ROM)" means the ROM
function was read and is short enough to be certain; "**Known**
(spec)" means a spec file in this directory describes the entry.
Everything marked **Guess** rests on the name alone.

Vocabulary of the names (**Likely**): `pbus` is the parallel bus that
carries gain and power-down words from the digital part to the
analogue blocks, normally driven from the gain memory; `xpd` is
"power down" control (so `xpd_rx_on` powers the receiver up); `dco`
is DC offset; `sar` is the successive-approximation ADC behind the
power detector; `pwdet` the TX power detector; `sdm` the sigma-delta
modulator of the fractional-N synthesiser; `rfpll` the RF
synthesiser; `txcap` the tuning capacitors of the TX output network;
`cbw` channel bandwidth; `cen` centred; `rifs` reduced inter-frame
space; `vit` the Viterbi decoder; `chip_v7` the vendor's generation
name for this radio; `qdb` quarter dB.

| # | ROM function | What it does | Confidence |
|--:|--------------|--------------|------------|
| 0 | `rom_phy_disable_agc` | After replacement: set bit 8 of 0x3ff5c030, one read-modify-write (`spec/init_entry.md`). Same routine as entry 2. Not the four-step AGC stop of `spec/channel_change.md` 2, which is not in the table. | **Known** (what it does), **Guess** (a receiver hold) |
| 1 | `rom_phy_enable_agc` | After replacement: clear that bit. Same routine as entry 3. | **Known** |
| 2 | `rom_disable_agc` | As entry 0. The ROM originals act on bit 29 instead. | **Known** |
| 3 | `rom_enable_agc` | As entry 1. | **Likely** |
| 4 | `rom_phy_disable_cca` | Force "channel clear" so transmission does not wait for the medium: sets and clears override bits in 0x3ff5c074. For tests and calibration. | **Likely** |
| 5 | `rom_phy_enable_cca` | Remove that override. | **Likely** |
| 6 | `rom_pow_usr` | Integer power: first argument raised to the second, by repeated multiplication. | **Known** (ROM) |
| 7 | `rom_gen_rx_gain_table` | Build the list of RX gain codes (RF steps, then baseband steps of 6 fine steps each) that the RX gain table is filled from. | **Likely** |
| 8 | `rom_set_loopback_gain` | Force analogue RX and TX gains through the parallel bus for a TX-to-RX loopback measurement. | **Likely** |
| 9 | `rom_set_cal_rxdc` | Apply a set of RX DC-offset corrections during RX calibration. | **Guess** |
| 10 | `rom_loopback_mode_en` | Switch the internal TX-to-RX loopback path (block 0x67 register 0 bit 6) and both sample clocks. | **Likely** |
| 11 | `rom_get_data_sat` | `clamp(value, upper, lower)`. | **Known** (ROM) |
| 12 | `rom_set_pbus_mem` | Write the default contents of the gain memory at init. | **Likely** |
| 13 | `rom_write_gain_mem` | Write one 64-bit gain memory entry (`spec/tx_power.md` 8). | **Known** (spec) |
| 14 | `rom_rx_gain_force` | Force the RX gain table index: 0x3ff5c02c [31:24] = index, bit 23 = enable. | **Likely** |
| 15 | `rom_set_txclk_en` | TX sample clock gate, 0x3ff460a0 [17:16]. | **Likely** |
| 16 | `rom_set_rxclk_en` | RX sample clock gate, 0x3ff460a0 [15:14]. | **Likely** |
| 17 | `rom_start_tx_tone_step` | Start the baseband test-tone generator: up to two tones, each with a frequency step and an attenuation. Calibration signal source. | **Likely** |
| 18 | `rom_start_tx_tone` | The same with frequencies in MHz; converts MHz to the step unit (1/1024 or 1/4096 of 160 MHz) and calls entry 17. Steps of the replacement: `spec/standalone.md` 2.3. | **Known** for the steps, **Likely** for the meaning |
| 19 | `rom_stop_tx_tone` | Stop the test tone. | **Likely** |
| 20 | `rom_bb_bss_bw_40_en` | Select 40 MHz baseband clocking (`DPORT_WIFI_BB_CFG_REG` [3:2] = 1). Steps of the replacement: `spec/standalone.md` 2.3. | **Known** for the steps, **Likely** for the meaning |
| 21 | `rom_clk_force_on_vit` | Force the Viterbi decoder clock on (0x3ff5cc40 bit 0). | **Likely** |
| 22 | `rom_bb_rx_ht20_cen_bcov_en` | Receiver: 20 MHz signal centred in the 40 MHz path (0x3ff5d000 bit 6). | **Known** (ROM) for the bit, **Likely** for the meaning |
| 23 | `rom_bb_tx_ht20_cen` | Transmit side of the same (0x60033c6c bit 27). Steps of the replacement: `spec/standalone.md` 2.3. | **Known** for the steps, **Guess** for the meaning |
| 24 | `rom_spur_reg_write_one_tone` | Program one spur notch: frequency, enable, filter coefficients, subcarrier index (`spec/spur.md`). | **Likely** |
| 25 | `rom_spur_coef_cfg` | Decide per channel which notches are needed (`spec/spur.md`). | **Known** (spec) |
| 26 | `rom_bb_wdg_test_en` | Test mode of the baseband watchdog. | **Guess** |
| 27 | `rom_mhz2ieee` | Frequency in MHz to channel number: 2484 -> 14, below that `(f - 2407) / 5`; a flag bit selects the 2.4 GHz rule. | **Known** (ROM) |
| 28 | `rom_bb_bss_cbw40_dig` | Digital 20/40 switch (`spec/bandwidth.md` 2). | **Known** (spec) |
| 29 | `rom_cbw2040_cfg` | 20-in-40 select (`spec/bandwidth.md` 5). | **Known** (spec) |
| 30 | `rom_noise_floor_auto_set` | Let the hardware estimate the noise floor itself: sets bits 23 and 28 of 0x3ff5c018 and enables in 0x3ff5d044 and 0x3ff5d050. | **Likely** |
| 31 | `rom_phy_get_noisefloor` | Read the measured noise floor (0x3ff5c050 [9:0]), clamp to -98..-88 dBm, re-arm the measurement. Steps of the replacement: `spec/standalone.md` 2.3. | **Known** for the steps, **Likely** for the meaning |
| 32 | `rom_check_noise_floor` | Run one noise measurement with a 10 ms timeout and return it; a positive result marks a timeout. Steps of the replacement: `spec/standalone.md` 2.3. | **Known** for the steps, **Likely** for the meaning |
| 33 | `rom_set_noise_floor` | Set the noise floor the receiver assumes (`spec/channel_change.md` 7.1). | **Known** (spec) |
| 34 | `rom_chip_v7_rx_rifs_en` | Allow reception of frames separated by the reduced inter-frame space of 802.11n (0x3ff5c0f4 bit 0). | **Likely** |
| 35 | `rom_rtc_mem_backup` | Copy a range of registers into RTC memory (`DR_REG_RTCMEM0_BASE`), to survive sleep. | **Likely** |
| 36 | `rom_rtc_mem_recovery` | Copy them back. | **Likely** |
| 37 | `rom_chip_i2c_readReg` | Internal I2C read at the lowest level: command word to the bus master of the given host, wait, fetch. The replacement adds a critical section and pauses the channel sequencer, which shares hosts 0 and 1. | **Likely** |
| 38 | `rom_i2c_readReg` | Thin wrapper: calls entry 37. | **Known** (ROM) |
| 39 | `rom_chip_i2c_writeReg` | Internal I2C write at the lowest level; replacement as for entry 37. | **Likely** |
| 40 | `rom_i2c_writeReg` | Thin wrapper: calls entry 39. | **Known** (ROM) |
| 41 | `rom_i2c_readReg_Mask` | Read bits msb..lsb of an I2C register. | **Known** (ROM) |
| 42 | `rom_i2c_writeReg_Mask` | Replace bits msb..lsb of an I2C register (read, modify, write). | **Known** (ROM) |
| 43 | `rom_pbus_force_mode` | Parallel bus source: gain memory (normal) or software-forced words (0x3ff46094 bit 0). | **Likely** |
| 44 | `rom_pbus_rd_addr` | Address of the register in which a given bus word can be read back (0x3ff460a8..0x3ff460b4). | **Known** (ROM) |
| 45 | `rom_pbus_rd_shift` | Bit position of that word in the register. | **Likely** |
| 46 | `rom_pbus_force_test` | Force one parallel bus word: bus number, word index, 9-bit value. | **Likely** |
| 47 | `rom_pbus_rd` | Read one parallel bus word back (9 bits). | **Known** (ROM) |
| 48 | `rom_pbus_debugmode` | Enter forced mode (entry 43 with true). | **Likely** |
| 49 | `rom_pbus_workmode` | Back to memory-driven mode (entry 43 with false). | **Known** (ROM) |
| 50 | `rom_pbus_set_rxgain` | Force an RX gain code onto the bus. | **Likely** |
| 51 | `rom_pbus_xpd_rx_off` | Power the receive chain down through forced bus words. | **Likely** |
| 52 | `rom_pbus_xpd_rx_on` | Power it up with a given baseband setting; transmit words cleared. | **Likely** |
| 53 | `rom_pbus_xpd_tx_off` | Power the transmit chain down. | **Likely** |
| 54 | `rom_pbus_xpd_tx_on` | Power it up with a given PA code and baseband gain. | **Likely** |
| 55 | `rom_pbus_set_dco` | Force the four DC-offset correction words. | **Likely** |
| 56 | `rom_rfpll_reset` | Reset the RF PLL. The replacement does nothing: on this chip revision the reset is not wanted. | **Known** (empty), **Guess** (reason) |
| 57 | `rom_restart_cal` | Restart the VCO calibration (pulses bits 6 and 5 of block 0x62 register 0). | **Likely** |
| 58 | `rom_write_rfpll_sdm` | Write the three divider bytes to block 0x63 registers 3..5, bracketed by control writes 7 and 0x17 to register 0. | **Known** (ROM) |
| 59 | `rom_wait_rfpll_cal_end` | Poll block 0x62 register 7 bit 7 every 20 us, up to 100 times, for "calibration finished". | **Likely** |
| 60 | `rom_rfpll_set_freq` | Compute the three divider bytes from frequency, crystal and offset (`spec/synthesiser.md`, meaning notes). Pure arithmetic. | **Likely** |
| 61 | `rom_set_channel_freq` | Tune to a channel the slow way, with a VCO calibration; returns the frequency in MHz. | **Likely** |
| 62 | `rom_phy_freq_correct` | Apply a frequency offset to the baseband side. | **Guess** |
| 63 | `rom_set_rf_freq_offset` | Entries 56, 60, 58, 57, 59 in that order: one complete "set frequency and calibrate". | **Known** (ROM) |
| 64 | `rom_chip_v7_rx_init` | Default analogue settings of the receive chain. | **Likely** |
| 65 | `rom_chip_v7_tx_init` | Default analogue settings of the transmit chain. | **Likely** |
| 66 | `rom_chip_v7_bt_init` | Default analogue settings for Bluetooth. | **Likely** |
| 67 | `rom_txbbgain_to_index` | TX baseband gain code to index 0..4 (`spec/tx_power.md` 8). | **Known** (spec) |
| 68 | `rom_index_to_txbbgain` | The inverse: 1..4 -> 0x20, 0xa0, 0x120, 0x30, otherwise 0x100 (`spec/cal_tx_dc_iq.md` 1.1). | **Known** (spec) |
| 69 | `rom_txdc_cal_init` | The whole Wi-Fi TX carrier-leak (DC offset) calibration, not a preparation: chain on, the search of entry 70 at each of the five baseband gains, chain back (`spec/cal_tx_dc_iq.md` 3). | **Known** (ROM) |
| 70 | `rom_txdc_cal_v70` | One search of the four DC correction words at the baseband gain already forced (`spec/cal_tx_dc_iq.md` 2). | **Known** (spec) |
| 71 | `rom_en_pwdet` | Switch on the TX power detector and its ADC path. | **Likely** |
| 72 | (none) | Empty slot. | **Known** |
| 73 | `rom_txcal_work_mode` | Leave TX calibration: tone off, TX clock off, receive chain on, bus back to memory-driven. | **Likely** |
| 74 | `rom_txiq_set_reg` | Clamp a TX I/Q correction to its field (gain 15, phase 31), write that field of 0x3ff450dc and return the clamped value (`spec/cal_tx_dc_iq.md` 1.3). | **Known** (ROM) |
| 75 | `rom_read_sar_dout` | Read the eight 12-bit results of the detector ADC (0x3ff4e080 onward, stored inverted). | **Likely** |
| 76 | `rom_get_fm_sar_dout` | Trigger a conversion and return signal and reference levels with the offset removed; the result is the mean of four of the eight samples (`spec/cal_tx_power.md` 1.5). | **Known** |
| 77 | `rom_txtone_linear_pwr` | Detector reading of a test tone as a linear ratio, summed over four conversions; the sums are 16-bit and can wrap (`spec/cal_tx_power.md` 1.7). | **Known** |
| 78 | `rom_txiq_get_mis_pwr` | Measure the tone power in two configurations of the tone generator (not for two trial corrections); the raw data of TX I/Q calibration (`spec/cal_tx_dc_iq.md` 5). | **Known** (spec) |
| 79 | `rom_txiq_cover` | Search loop of TX I/Q calibration ("converge"). Called by nothing in the library, which has a routine of the same interface that it calls directly (`spec/cal_tx_dc_iq.md` 6). | **Guess** for the ROM's version |
| 80 | `rom_abs_temp` | Absolute value. | **Known** (ROM) |
| 81 | `rom_iq_est_enable` | Start the baseband DC/IQ estimator over a given number of samples and wait for it. | **Likely** |
| 82 | `rom_iq_est_disable` | Stop it. | **Likely** |
| 83 | `rom_dc_iq_est` | Run the estimator once: mean I, mean Q, and the remaining signal power in dB. | **Likely** |
| 84 | `rom_pbus_rx_dco_cal` | RX DC-offset calibration for one gain setting, using forced bus words. | **Likely** |
| 85 | `rom_rxiq_get_mis` | Compute the RX gain and phase mismatch from the four correlation registers of the estimator (`spec/cal_rx.md` 4.3). | **Known** (ROM) |
| 86 | `rom_rxiq_set_reg` | Load one RX correction field of 0x3ff450dc, limited to 15 (gain) or 31 (phase) (`spec/cal_rx.md` 4.2). | **Known** (ROM) |
| 87 | `rom_rxiq_cover_mg_mp` | Two measure-and-correct rounds of RX I/Q calibration, magnitude and phase (`spec/cal_rx.md` 4.4). | **Known** (ROM) |
| 88 | `rom_rfcal_rxiq` | Entry 87 between tone on and tone off (`spec/cal_rx.md` 4.5). | **Known** (ROM) |
| 89 | `rom_get_rfcal_rxiq_data` | Repeat entry 88 until two consecutive results agree, at most four times, and pack the 11-bit correction word (`spec/cal_rx.md` 4.6). | **Known** (ROM) |
| 90 | `rom_set_chan_cal_interp` | Interpolate a calibration value across channels (`spec/channel_change.md` 7.4). | **Known** (spec) |
| 91 | `rom_set_txcap_reg` | Write the TX tuning capacitors for a channel (`spec/channel_change.md` 7.3). | **Known** (spec) |
| 92 | `rom_rfcal_txcap` | Find those capacitor codes by maximising detected tone power. | **Likely** |
| 93 | `rom_linear_to_db` | Integer logarithm from the bit position and a 16-entry mantissa table: 48 units per factor of two. If the input is an amplitude that is 1/8 dB per unit. | **Known** (ROM) for the arithmetic, **Guess** for the unit |
| 94 | `rom_get_power_db` | Detector power in dB: converts signal and reference with entry 93 and subtracts. | **Likely** |
| 95 | `rom_meas_tone_pwr_db` | Send a test tone at a given attenuation and return its detected power, averaged. | **Likely** |
| 96 | (none) | Empty slot. | **Known** |
| 97 | `rom_rfcal_pwrctrl` | TX power calibration: find the attenuation per level that meets the target. | **Likely** |
| 98 | `rom_tx_atten_set_interp` | Set TX attenuation for a channel by interpolation. | **Guess** |
| 99 | `rom_target_power_add_backoff` | `out[k] = in[k] - min(backoff, 24)` for six levels. | **Known** (ROM) |
| 100 | `rom_get_rf_gain_qdb` | Gain of an RF gain step in 0.25 dB, from a small table. Steps of the replacement: `spec/standalone.md` 2.3. | **Known** for the steps, **Likely** for the meaning |
| 101 | `rom_correct_rf_ana_gain` | Adjust analogue TX gain and attenuation after calibration. | **Guess** |
| 102 | `rom_phy_get_vdd33` | Measure the 3.3 V supply with the SAR ADC. | **Likely** |
| 103 | `rom_get_sar_dout` | One power detector measurement. | **Likely** |
| 104 | `rom_get_pwctrl_correct` | Loop filter of TX power tracking: leaky accumulation of the power error; returns a correction step when the accumulator crosses a threshold. | **Likely** |
| 105 | `rom_tx_pwctrl_bg_init` | Arm background power tracking: detector on (entry 71), then 0x3ff4e060 bit 1. | **Likely** |

Why a table at all (**Likely**): ROM code cannot be patched, so its
PHY functions call each other through pointers in RAM; firmware
released after the ROM was frozen swaps in corrected versions. The 47
replaced entries are therefore a list of what had to change after
tape-out: AGC gating, the low-level I2C access (to coexist with the
hardware channel sequencer), noise floor handling, the synthesiser
arithmetic and calibration waits, bandwidth switching, and most of
the calibration measurement primitives.

Groups (**Likely**): 0..5 receiver gating; 6..19 calibration plumbing
and gain memory; 20..29 bandwidth and spur; 30..34 noise floor and
receiver options; 35..36 sleep; 37..42 internal I2C; 43..55 parallel
bus; 56..63 synthesiser; 64..66 analogue defaults; 67..79 TX
calibration; 80..89 estimator and RX calibration; 90..105 per-channel
values and TX power control.

## Open points

- Which ROM functions call which entries: answered for all 106 by
  `analysis/rom_callers.py`; the result for the 47 replaced entries
  is the last column of the table in `spec/standalone.md` 2.1, and
  2.4 there draws the consequences (24 replaced entries have a ROM
  caller; entries 18, 20, 23, 31 and 32 have none, entry 100 only
  one that nothing calls).
- What each of the 59 kept ROM functions does. They are specified only
  as far as callers need (inputs, outputs, registers affected).
