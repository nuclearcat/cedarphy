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

During `register_chipv7_phy` (and again in the wake-up path) the library:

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

## Open points

- Which ROM functions call which entries (needed to know where a
  replacement changes ROM behaviour). Requires reading the ROM, entry by
  entry, as each area is specified.
- What each of the 59 kept ROM functions does. They are specified only
  as far as callers need (inputs, outputs, registers affected).
