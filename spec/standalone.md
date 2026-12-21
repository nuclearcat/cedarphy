# Standalone build: a firmware without the original PHY library

Target: classic ESP32, ESP-IDF v6.1.1, library pinned in
`ref/esp32/libphy.a.sha256`. Wi-Fi only (no Bluetooth controller, no
RF test libraries), first with the stock Wi-Fi library, then with
CedarMAC. Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`; ROM addresses and names are those of
`components/esp_rom/esp32/ld/esp32.rom.ld`.

This file says what a firmware that links **no** `libphy.a` needs from
us: the link names (section 1), the ROM table install (2), what else
ties ROM and library together (3), where code and data have to be
placed (4), how the ESP-IDF build is made to link ours (5), the
emulator arrangement (6) and the order of work (7). Behaviour that
other files already specify is referred to, not repeated.

Names: link names here are public, as in `spec/interface.md`: they
are in ESP-IDF or CedarMAC sources and headers, in ROM linker scripts,
or imported by another binary of ESP-IDF. Everything else of the
original is identified by address.

## Contents

1. Link names a Wi-Fi-only image needs
2. The ROM table install
3. Other ties between ROM, library and firmware
4. Placement in memory
5. The ESP-IDF build
6. Emulator arrangement
7. Order of work; what stays unspecified
8. How this was checked
9. Open points
10. Corrections to other specifications

## 1. Link names a Wi-Fi-only image needs

### 1.1 Method

Three ways, from the most exact to the widest:

- **Trial link** (`analysis/trial_link.py BUILD_DIR`): the final link
  of a built firmware is repeated with `libphy.a` left out, and the
  linker lists what stays undefined. This is what that image needs
  after section garbage collection, no more. The same list came out of
  a real `idf.py build` in which the original library was replaced by
  an empty archive (section 5).
- **Archive members** (the link map of the same builds): which members
  of `libphy.a` the linker loaded and for which reference.
- **Importers** (`analysis/consumers.py`, and the undefined symbols of
  every binary library of ESP-IDF for the ESP32 against the symbols
  `libphy.a` defines): everything any code of a Wi-Fi-only image
  *could* reference, whether the test application reaches it or not.

The test application is `tests/idf_radio`. Builds examined (all under
`build/radio/`): `tx_stock_orig` (role tx, an access point),
`rx_stock` (monitor), `ap_stock`, `sleeper_pass` and
`sleeper_ls_pass` (station with modem sleep, the second with
`CONFIG_PM_ENABLE` and tickless idle: automatic light sleep),
`survey160`, `survey240`, `dt_pass`, `tx_cedarmac_orig` (CedarMAC),
and three made for this file: `cfg_stock_max` (role sleeper with
`CONFIG_ESP_WIFI_SLP_IRAM_OPT`, `CONFIG_PM_ENABLE`,
`CONFIG_FREERTOS_USE_TICKLESS_IDLE`, `CONFIG_ESP_WIFI_CSI_ENABLED`,
`CONFIG_ESP_PHY_INIT_DATA_IN_PARTITION` and
`CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN`), `cfg_stock_cert`
(`CONFIG_ESP_PHY_ENABLE_CERT_TEST`) and the trial builds of section 5.

### 1.2 Result in numbers

| Image | Needed from the PHY library | of them with a body in `src/` | missing |
|-------|---:|---:|---:|
| test application, stock Wi-Fi library (every role and configuration above but the next) | 22 | 19 | 3: `bb_wdt_get_status`, `phy_change_channel_nomac`, `phy_enable_low_rate` |
| the same with `CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN` | 24 | 21 | the same 3 |
| test application, CedarMAC (`sdkconfig.cedarmac`) | 24 | 22 | 2: `phy_chan_dump_cfg`, `phy_chan_filt_set` |
| union of the three | 29 | 24 | 5 |
| every function any Wi-Fi-only code can import (stock Wi-Fi library, `esp_phy`, `esp_wifi` adapter, CedarMAC) | 31 | 24 | 7 (1.4) |
| the same plus what `librtc.a` imports (code a Wi-Fi-only link discards) | 36 functions and 1 variable | 29 functions | 7 functions; the variable has to be defined |

"With a body" means a portable function in `src/` that does the work
on a state structure. None of the link names is *defined* by our code
today: the hybrid build defines `__wrap_` forms of 26 of them
(`target/esp32/cedar_wrap_esp32.c`), which exchange state with the
original and go away with it. The standalone build needs one target
file that defines the link names themselves (1.5).

**Known**: the 22, 24 and 24 are what the linker reports (trial link,
exit status 0 with `--warn-unresolved-symbols`; and the errors of the
real build of section 5). **Known**: the 31 and 36 are the symbols of
`libphy.a` that are undefined in `libpp.a`, `libnet80211.a`,
`librtc.a` or named in the open sources listed in 1.3; `libcore.a`,
`libespnow.a`, `libmesh.a`, `libsmartconfig.a`, `libwapi.a` and
`libcoexist.a` import none.

Which options matter (**Known**, from the builds named in 1.1):

- role (access point, monitor, station), modem sleep, automatic light
  sleep, `CONFIG_ESP_WIFI_SLP_IRAM_OPT`, `CONFIG_ESP_WIFI_CSI_ENABLED`,
  the calibration mode and the CPU frequency do **not** change the
  list. With the stock library it is the same 22 in every one of them.
- `CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN` adds
  `register_chipv7_phy_init_param` and `chip_v7_set_chan_misc`
  (through the stock library's `esp_phy_apply_phy_init_data`).
- What the application calls matters, because unused code is
  discarded: `esp_wifi_set_max_tx_power` and
  `esp_wifi_get_max_tx_power` bring `phy_set_most_tpw` and
  `phy_get_most_tpw`; the antenna API of the stock library
  `ant_wifitx_cfg` and `ant_wifirx_cfg`; `esp_wifi_set_csi_config`
  `phy_chan_dump_cfg` and `phy_chan_filt_set`. The test application
  calls none of these with the stock library, so they are not among
  its 22 (**Known** for the absence; **Likely** for which API brings
  which, from the names of the importing sections).
- `CONFIG_ESP_PHY_ENABLE_CERT_TEST` links `librftest.a` and
  `libbttestmode.a`, but nothing of the test application refers to
  them and no member is loaded: the list stays 22. An application
  that does call the certification API pulls `librftest.a`, which
  imports 108 functions and 29 variables of the original by name
  (`spec/cal_bt_tx.md` 4): out of scope, the standalone build must
  refuse this option (section 5).
- Coexistence: `libcoexist.a` is on the link line and no member of
  it is loaded in a Wi-Fi-only image. From `librtc.a` two functions
  survive: `coex_bt_high_prio` (called by `phy_init.c`, the stock
  Wi-Fi library and CedarMAC) and `temprature_sens_read` (called by
  the PHY library, ours included). `librtc.a` stays in the link
  (`TODO_LIBRTC.md`).
- The sleep code of `esp_hw_support` refers to nothing of the library
  by itself; `phy_init.c` registers a deep-sleep hook that calls
  `phy_close_rf`, which is in every list.

Archive members (**Known**, link maps). `libphy.a` has six members.
Four are loaded, two (the ones for the FPGA prototype, 0 bytes of
code reachable) never:

| Member (identified by a link name it defines) | Stock image: loaded for | CedarMAC image: loaded for |
|---|---|---|
| the one that defines `register_chipv7_phy` | `phy_wifi_enable_set`, from `libesp_wifi.a(esp_adapter.c.obj)` | `g_phyFuns`, from `librtc.a(bt_bb.o)` |
| the one that defines `tx_pwctrl_background` | a reference from the first member | the same |
| the one that defines `chip_v7_set_chan_nomac` | a reference from the first member | the same |
| the one that defines `phy_change_channel_nomac` (67 bytes of code in all) | `phy_change_channel_nomac`, from `libnet80211.a(wl_chm.o)` | not loaded |

In both images 202 of the library's 287 functions are in the final
ELF (`analysis/consumers.py`). The CedarMAC row shows why the trial
link is the better measure: the member is loaded there for
`g_phyFuns`, a reference from a function of `librtc.a` that the
linker then discards.

### 1.3 The list

One row per link name. "Needs": **S** the stock-library test
application (the 22), **I** the same with
`CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN`, **C** the CedarMAC test
application (the 24), **w** importable by Wi-Fi-only code but not
reached by the test application, **r** imported by `librtc.a` only
(discarded by a Wi-Fi-only link). Importers: `esp_phy` and
`esp_wifi` are open sources of ESP-IDF, `pp` is `libpp.a` and
`net80211` is `libnet80211.a` (the stock Wi-Fi library), "CedarMAC"
its `components/cedarmac`. Prototypes are those of the open header
that declares the name where one exists (`esp_private/phy.h`,
`esp_phy_init.h`, CedarMAC), else those of the original's debug
information (marked †). "Body" is the function of `src/` that does
the work; **none** means it has to be written (1.4).

| # | Link name | Needs | Imported by | Prototype | Specified in | Body in `src/` |
|--:|---|---|---|---|---|---|
| 1 | `register_chipv7_phy` | S I C | `esp_phy` `phy_init.c` | `int (const esp_phy_init_data_t *init_data, esp_phy_calibration_data_t *cal_data, esp_phy_calibration_mode_t cal_mode)` | `init_entry.md` 1 | `cedar_register_chipv7_phy` |
| 2 | `phy_wakeup_init` | S I C | `esp_phy` `phy_init.c` | `void (void)` | `init_entry.md` 5 | `cedar_phy_wakeup_init` |
| 3 | `phy_close_rf` | S I C | `esp_phy` `phy_init.c`; `librtc.a` | `void (void)` | `init_entry.md` 6 | `cedar_phy_close_rf` |
| 4 | `phy_init_param_set` | S I C | `esp_phy` `phy_init.c` | `void (uint8_t param)` | `runtime.md` 7.2 | `cedar_phy_init_param_set` |
| 5 | `phy_get_rf_cal_version` | S I C | `esp_phy` `phy_init.c` | `uint32_t (void)` | `runtime.md` 8.1 | `cedar_phy_get_rf_cal_version` |
| 6 | `get_phy_version_str` | S I C | `esp_phy` `phy_init.c` | `char * (void)` | `runtime.md` 8.2 | `cedar_get_phy_version_str` |
| 7 | `ant_dft_cfg` | S I C | `esp_phy` `phy_common.c`; `net80211` | `void (bool default_ant)` | `runtime.md` 3.1 | `cedar_ant_dft_cfg` |
| 8 | `ant_tx_cfg` | S I C | `esp_phy` `phy_common.c` | `void (uint8_t ant0)` | `runtime.md` 3.2 | `cedar_ant_tx_cfg` |
| 9 | `ant_rx_cfg` | S I C | `esp_phy` `phy_common.c` | `void (bool auto_en, uint8_t ant0, uint8_t ant1)` | `runtime.md` 3.3 | `cedar_ant_rx_cfg` |
| 10 | `phy_wifi_enable_set` | S I C | `esp_wifi` `esp_adapter.c`; CedarMAC `radio_phy.c` | `void (uint8_t enable)` | `runtime.md` 7.1 | `cedar_phy_wifi_enable_set` |
| 11 | `disable_wifi_agc` | S I C | `net80211`; CedarMAC | `void (void)` | `channel_change.md` 2 | `cedar_agc_disable` |
| 12 | `enable_wifi_agc` | S I C | `net80211`; CedarMAC | `void (void)` | `channel_change.md` 2 | `cedar_agc_enable` |
| 13 | `noise_check_loop` | S I C | `pp`; CedarMAC | `void (int unused, int update)` | `runtime.md` 1.2 | `cedar_noise_check_loop` |
| 14 | `read_hw_noisefloor` | S I C | `pp`; CedarMAC; the test application | `int (void)` | `runtime.md` 1.1 | `cedar_read_hw_noisefloor` |
| 15 | `tx_pwctrl_background` | S I C | `pp`; CedarMAC | `void (int apply, int print)` | `tx_tracking.md` | `cedar_tx_pwctrl_background` |
| 16 | `bb_wdt_int_enable` | S I C | `pp`; CedarMAC | `void (uint8_t enable)` | `runtime.md` 2.1 | `cedar_bb_wdt_int_enable` |
| 17 | `bb_wdt_timeout_clear` | S I C | `pp`; CedarMAC | `void (void)` | `runtime.md` 2.2 | `cedar_bb_wdt_timeout_clear` |
| 18 | `phy_disable_low_rate` | S I C | `pp`; CedarMAC | `void (void)` | `runtime.md` 6 | `cedar_phy_disable_low_rate` |
| 19 | `set_rx_sense` | S I C | `net80211`; CedarMAC `radio_phy.c` | `void (int dbm)` | `runtime.md` 10 | `cedar_set_rx_sense` |
| 20 | `bb_wdt_get_status` | S I | `pp` | `uint32_t (void)` † | **1.4.1** | **none** |
| 21 | `phy_change_channel_nomac` | S I | `net80211` | `int (uint16_t freq_mhz, bool home, bool reset, int8_t bw_cfg)` † | **1.4.2** | **none** (uses `cedar_set_channel`) |
| 22 | `phy_enable_low_rate` | S I | `pp` | `void (void)` † | **1.4.3** | **none** |
| 23 | `register_chipv7_phy_init_param` | I | `net80211` | `int (const int8_t *init_data)` † | `init_data.md`; result 1.4.8 | `cedar_parse_init_data` |
| 24 | `chip_v7_set_chan_misc` | I | `net80211` | `void (int8_t channel)` † | `channel_change.md` 7 | `cedar_channel_settings` |
| 25 | `chip_v7_set_chan_nomac` | C | CedarMAC | `void (uint8_t center, uint8_t side)` | `channel_change.md` 1 | `cedar_set_channel` |
| 26 | `phy_set_most_tpw` | C w | `net80211`; CedarMAC `radio_phy.c` | `void (int8_t power)` | `runtime.md` 9 | `cedar_phy_set_most_tpw` |
| 27 | `phy_get_most_tpw` | C w | `net80211`; CedarMAC `radio_phy.c` | `int8_t (void)` | `runtime.md` 9 | `cedar_phy_get_most_tpw` |
| 28 | `phy_chan_dump_cfg` | C w | `pp`; CedarMAC `csi.c` | `void (bool shift_force_en, uint8_t shift_force, bool lltf_en, bool htltf_en, bool stbc_ltf2_en)` † | **1.4.4** | **none** |
| 29 | `phy_chan_filt_set` | C w | `pp`; CedarMAC `csi.c` | `void (bool filt_en, bool merge_en)` † | **1.4.5** | **none** |
| 30 | `ant_wifitx_cfg` | w | `net80211` | `void (uint8_t ant0, uint8_t ant1)` † | **1.4.6** | **none** |
| 31 | `ant_wifirx_cfg` | w | `net80211` | `void (bool auto_en, uint8_t ant0, uint8_t ant1)` † | **1.4.7** | **none** |
| 32 | `phy_dis_hw_set_freq` | r | `librtc.a` | `void (void)` † | `channel_change.md` 6 | `cedar_hw_freq_switch_off` |
| 33 | `phy_en_hw_set_freq` | r | `librtc.a` | `void (void)` † | `channel_change.md` 6 | `cedar_hw_freq_switch_on` |
| 34 | `phy_force_wifi_chan` | r | `librtc.a` | `void (void)` † | `runtime.md` 4.1 | `cedar_phy_force_wifi_chan` |
| 35 | `phy_unforce_wifi_chan` | r | `librtc.a` | `void (void)` † | `runtime.md` 4.2 | `cedar_phy_unforce_wifi_chan` |
| 36 | `phy_get_fetx_delay` | r | `librtc.a` | `uint16_t (void)` † | `runtime.md` 5 | `cedar_phy_get_fetx_delay` |
| 37 | `g_phyFuns` (variable) | r | `librtc.a` | pointer to the table: `void (**g_phyFuns)(void)`, 4 bytes | `rom_table.md`; 2.1 here | **none**: the target defines it (1.5) |

The section numbers of the other files are where the name or its
address range is the subject; they were found by searching `spec/`
for the address and should be read as pointers, not as part of this
specification.

Notes on prototypes (**Known**, read from the code at each address):

- CedarMAC declares rows 28 and 29 with `int` parameters
  (`(int manual, int shift, int legacy, int ht, int stbc)`,
  `(int filter, int merge)`). The original uses only the low bits
  stated in 1.4.4 and 1.4.5, so both declarations call it correctly;
  the link-name definition should take `int`s and mask, which serves
  every caller.
- Row 21: the original's result type is a status enumeration whose
  only value returned here is 0.
- Row 23: the stock library passes a pointer to
  `esp_phy_init_data_t` and ignores the result.

Names of the original that a Wi-Fi-only image does **not** need, with
the reason, so that nobody defines them by reflex:

| Name | Why not |
|---|---|
| `set_xpd_sar` | The original has a weak body (0x40080698..0x400806c0); `esp_phy` `phy_override.c` defines the strong one, which every image gets through `-u include_esp_phy_override`. Ours calls it (it is `cedar_hal` material) and must not define it. **Known** |
| `phy_get_romfunc_addr` | Declared in `esp_private/phy.h`; it is the install routine of section 2. No open source calls it on the ESP32 and no Wi-Fi library imports it (only `librftest.a`). **Known** |
| `phy_dig_reg_backup`, `phy_init_flag`, `phy_set_wifi_mode_only`, `phy_version_print` and other names `phy_init.c` mentions | Referenced by `phy_init.c` or `phy_common.c` only under `#if` conditions that are false for the ESP32 (`SOC_PM_MODEM_RETENTION_BY_BACKUPDMA`, target checks). **Known**: they are not in any undefined-symbol list above. |
| `coex_bt_high_prio`, `temprature_sens_read`, `rtc_get_xtal` | Not of `libphy.a`: the first two are `librtc.a`'s, the third ESP-IDF's. |
| `noise_init`, `bb_wdt_rst_enable`, `RFChannelSel`, `phy_bt_power_track`, the `ram_` names of replaced entries | Imported only by `librftest.a`, `libbttestmode.a` or the Bluetooth controller. |

### 1.4 The functions without a body

Seven functions, all small. Each was read from the disassembly and
then confirmed by running the original alone in the emulator and
reading its register trace (`analysis/emu/trace_orig.py NAME ARGS`),
which is what **Known** means in this section. Register accesses are
through the hardware layer's ordinary read and write
(`cedar_hal_reg_read`, `cedar_hal_reg_write`: the original uses the
DPORT-safe read for every read here), a field write
`REG [h:l] <- v` is one read followed by one write of the whole
register with only that field changed, and the order of accesses is
as listed. None of them takes the interrupt lock, waits, prints or
calls the ROM, unless stated.

Each has a comparison case of the same name in
`analysis/emu/compare.py` (section 6), with the name our function is
expected under.

#### 1.4.1 `bb_wdt_get_status`

Observed at 0x40080760..0x4008076f. `uint32_t (void)`. Harness name:
`cedar_bb_wdt_get_status(struct cedar_phy *)`.

1. Return the value of one read of 0x3ff5d008, all 32 bits.

No state, no write. **Known**.

**Meaning (not normative).** 0x3ff5d008 is in the second baseband
register block (0x3ff5d000), next to the watchdog's interrupt enable
and acknowledge bit of `spec/runtime.md` 2 (0x3ff5d040 bit 29). The
stock library calls this from its interrupt handler when the
baseband watchdog fires and prints or stores the word before it
clears the watchdog (**Likely**, from the importer being the
interrupt code of `libpp.a`, 4.3): it is the diagnostic status of
the receive state machine at the moment it hung (**Guess** for the
contents; no bit of it is interpreted by the library). It has to be
callable with the flash cache off (4.3).

#### 1.4.2 `phy_change_channel_nomac`

Observed at 0x400d672c..0x400d673e, which calls 0x400d1a30..0x400d1a50.
`int (uint16_t freq_mhz, bool home, bool reset, int8_t bw_cfg)`.
Harness name: `cedar_phy_change_channel_nomac(struct cedar_phy *,
uint16_t, bool, bool, int8_t)`.

1. `ch` = the channel number of `freq_mhz` (low 16 bits of the first
   argument), by the rule below.
2. Do the channel change of `spec/channel_change.md` 1
   (`chip_v7_set_chan_nomac`, `cedar_set_channel`) with channel
   `ch` and bandwidth configuration `bw_cfg` (low 8 bits of the
   fourth argument; the original sign-extends both to 8-bit signed
   values and the channel change takes its two arguments as bytes).
3. Return 0.

The second and third arguments are not used. **Known**.

Channel number of a frequency. The original calls ROM table entry 27
(`rom_mhz2ieee`, not replaced) with the frequency and the flag word
128. With bit 7 of the flag set that routine computes (**Known**,
read at ROM 0x4000404c and run in the emulator for every seventh
frequency of 0..65535 and all of 2300..2599 against the formula):

- `freq == 2484`: 14;
- `freq < 2484`: `(freq - 2407) / 5`;
- `freq > 2484`: `(freq - 2512) / 20 + 15`;

with C integer division (towards zero) on the signed difference, and
the result truncated to 8 bits. For the frequencies of channels 1 to
13 (2412 + 5(n-1)) this is n. An implementation may compute this
itself instead of calling the ROM entry; the comparison case passes
only the 14 channel frequencies (**Known** identical for those;
other frequencies give channel numbers the channel change does not
accept, `spec/channel_change.md` 1, and are not exercised).

**Meaning (not normative).** The stock library's channel manager
(`libnet80211.a`, the object that also brackets the change with
`disable_wifi_agc` and `enable_wifi_agc`) calls this for every
channel change, where CedarMAC calls `chip_v7_set_chan_nomac`
directly with a channel number (**Known** for the importers).
"nomac" **Likely** says that this entry does not stop and restart
the MAC itself, the caller does. `home` and `reset` are **Guess**
leftovers of a variant that does (the original has one in the same
archive member, 0x400d66f4 onwards, imported by nothing). `bw_cfg` is the
bandwidth configuration 0..3 of `spec/channel_change.md`.

#### 1.4.3 `phy_enable_low_rate`

Observed at 0x400d4ad4..0x400d4b29. `void (void)`. Harness name:
`cedar_phy_enable_low_rate(struct cedar_phy *)`.

The mirror image of `phy_disable_low_rate` (`spec/runtime.md` 6):

1. "long range" (the state byte of `spec/state.md` at 0x3ffb0040,
   `long_range` in `src/`) <- 1.
2. 0x3ff5c860 bit 10 <- 1.
3. 0x3ff5c860 bit 11 <- 1 (a second read and write, not merged with
   step 2).
4. 0x3ff5c87c bit 11 <- 1.
5. Write the per-rate slot selection registers in their "normal" form
   (`spec/tx_power.md` 6, `cedar_tx_slot_select_normal`), which now
   takes its long-range branch.

**Known**: three field writes (six accesses) and then the slot
selection's; compared with the original over seeds in the emulator
with a scratch body (section 8).

**Meaning (not normative).** Enables the vendor's long-range
("LR", low-rate) mode: the two bits of 0x3ff5c860 and the one of
0x3ff5c87c are **Likely** the receiver's detection of the long-range
preamble and its two rates, and step 5 makes the two long-range rate
codes use the 802.11b power slot (`spec/tx_power.md` 6). The stock
library calls it when a long-range protocol is enabled with
`esp_wifi_set_protocol` (**Likely**), and `phy_disable_low_rate`
otherwise.

#### 1.4.4 `phy_chan_dump_cfg`

Observed at 0x400d46e4..0x400d4783. Five arguments `(a, b, c, d, e)`.
Harness name: `cedar_phy_chan_dump_cfg(struct cedar_phy *, bool,
uint8_t, bool, bool, bool)`.

Five field writes to 0x3ff5cd0c, each its own read and write, in
this order:

1. bit 3 <- `a & 1`
2. `[7:4]` <- `b & 0xf`
3. bit 1 <- `c & 1`
4. bit 0 <- `d & 1`
5. bit 2 <- `e & 1`

No state. **Known**.

**Meaning (not normative).** Configuration of the channel estimate
capture (CSI, channel state information). From the parameter names
of CedarMAC's declaration and of the ESP-IDF structure
`wifi_csi_config_t` whose fields the stock library passes on
(**Likely**): `a` forces a manual scaling shift and `b` is that
shift (`manu_scale`, `shift`); `c`, `d`, `e` enable capture of the
legacy long training field, the HT long training field and the
second HT-LTF of an STBC frame (`lltf_en`, `htltf_en`,
`stbc_htltf2_en`). Note the bit order in the register is not the
argument order.

#### 1.4.5 `phy_chan_filt_set`

Observed at 0x400d2c8c..0x400d2d58. Two arguments, of each the low 8
bits tested for zero. Harness name: `cedar_phy_chan_filt_set(struct
cedar_phy *, bool, bool)`.

1. If `filt_en` is not zero: 0x3ff5cc0c bit 21 <- 0, then bit 22 <- 0
   (two reads and writes).
2. Else: 0x3ff5cc0c bit 21 <- 1; bit 22 <- 1; 0x3ff5cd08 `[2:0]` <- 0;
   0x3ff5cd04 `[2:0]` <- 0 (four reads and writes).
3. If `merge_en` is not zero: 0x3ff5c074 bit 13 <- 0; else bit 13 <- 1.

No state. **Known**.

**Meaning (not normative).** The other half of the CSI set-up:
`filt_en` is `channel_filter_en` of `wifi_csi_config_t`, documented
there as smoothing the estimate over adjacent subcarriers, and
`merge_en` is `ltf_merge_en`, averaging the L-LTF and HT-LTF
estimates (**Likely**). Both register bits are "disable" bits, which
is why enabling clears them (**Known** for the polarity, **Guess**
for the names). The two 3-bit fields cleared when the filter is off
are **Guess** the filter's coefficients or its length.

#### 1.4.6 `ant_wifitx_cfg`

Observed at 0x400d434c..0x400d4391. `(ant0, ant1)`. Harness name:
`cedar_ant_wifitx_cfg(struct cedar_phy *, uint8_t, uint8_t)`.

1. 0x3ff45104 `[11:8]` <- `ant0 & 0xf`
2. 0x3ff45104 `[19:16]` <- `ant1 & 0xf`

Two reads and writes. No state. **Known**. These are the Wi-Fi steps
of `ant_tx_cfg` (`spec/runtime.md` 3.2), which does them for one
antenna and then the Bluetooth part.

#### 1.4.7 `ant_wifirx_cfg`

Observed at 0x400d43c0..0x400d445b. `(auto_en, ant0, ant1)`. Harness
name: `cedar_ant_wifirx_cfg(struct cedar_phy *, bool, uint8_t,
uint8_t)`.

1. 0x3ff5c11c bit 1 <- `auto_en & 1`
2. 0x3ff45104 `[27:24]` <- `ant0 & 0xf`
3. 0x3ff45108 `[3:0]` <- `ant0 & 0xf`
4. 0x3ff45108 `[11:8]` <- `ant1 & 0xf`
5. 0x3ff45108 `[19:16]` <- `ant1 & 0xf`

Five reads and writes. No state. **Known**. These are steps 1 to 5
of `ant_rx_cfg` (`spec/runtime.md` 3.3).

**Meaning (not normative), both.** The 4-bit values are the antenna
switch codes (which of the GPIO patterns of
`esp_phy_ant_gpio_config_t` to drive) for transmit and for the two
receive antennas; `auto_en` lets the receiver choose between the two
per frame (**Likely**, `spec/runtime.md` 3). The stock library's
own antenna API (`esp_wifi_set_ant`) **Likely** calls these two (the
importing object is its configuration code); the `esp_phy` API calls
`ant_tx_cfg` and `ant_rx_cfg`.

#### 1.4.8 The result of `register_chipv7_phy_init_param`

Observed at 0x400d2d8c..0x400d2fa0. The procedure is the init data
parse of `spec/init_data.md`; `cedar_parse_init_data` returns
nothing. The original's link name is declared `int`. What is in the
result register when it returns is byte 120 of the working copy of
the init data, zero-extended, a leftover of its last step and not a
computed status (**Known**: run in the emulator with init data whose
bytes are all different, `analysis/emu/trace_orig.py`). Its only
importer in a Wi-Fi-only image ignores the result (**Known**, read
at the call site in `libnet80211.a`). The link-name definition
should return 0 (**Likely** safe; return the byte instead if exact
agreement is wanted, it costs nothing).

### 1.5 The link-name layer

What defines the 36 link names and `g_phyFuns` is a target file
(suggested: `target/esp32/cedar_link_esp32.c`; the name is the
implementer's), not `src/`: it owns the one state and the calling
conventions of this firmware. Requirements:

1. **One state.** One static `struct cedar_phy`, brought to the
   reset state (`cedar_phy_reset`) exactly once, before the first
   link-name call can use it, and never reset again. The hybrid layer
   resets and re-imports at every call because the original owns the
   state there; here nothing else does. A static constructor is not
   needed: `cedar_phy_reset` only stores constants, so either a
   statically initialised structure or a "first call" flag checked in
   every entry works. Note which calls come before
   `register_chipv7_phy` and already write state that must survive
   into it (**Known**, order in `phy_init.c` `esp_phy_enable` and in
   the Wi-Fi start code): `phy_init_param_set(1)`,
   `phy_wifi_enable_set(1)`, and with CedarMAC `phy_set_most_tpw`
   can come at any time. So `register_chipv7_phy` must not reset
   the state either; the original does not (`spec/init_entry.md` 1
   says which variables it initialises).
2. **Every link name is a call of its body** with that state and the
   arguments converted as the prototype column says. No locking is
   added: the bodies take the interrupt lock where the original does.
3. **`g_phyFuns`** is defined here as a global pointer variable in
   DRAM, initially null, set by the install (2.5).
   `librtc.a` reads it (Bluetooth paths only).
4. **`cedar_hal_rom_table_install`** of this target is section 2.5.
5. **Placement** of the definitions follows section 4: a link name
   whose body must be in RAM must be in RAM itself.
6. The names the test libraries or the Bluetooth controller import
   are not defined. A build that links those fails at link time with
   undefined symbols, which is the wanted behaviour (section 5.4).
7. `get_phy_version_str` returns the string our code builds
   (`spec/runtime.md` 8.2). `phy_init.c` only logs it. Whether ours
   should say that it is not the original is the maintainer's
   decision (section 9).

## 2. The ROM table install

Background, not repeated here: `spec/rom_table.md` (the 106 entries,
their signatures and ROM names) and `spec/interface.md` 4.

### 2.1 What the original's install does

Observed at 0x400d309c..0x400d3300 (613 bytes; its link name is
`phy_get_romfunc_addr`, declared `void (void)` in
`esp_private/phy.h`). It is called from one place, step 2 of
`register_chipv7_phy` (`spec/init_entry.md` 1.2), on every call of
that function. No arguments, no result. In order:

1. Call the ROM's `phy_get_romfuncs` (0x40004100, no arguments). It
   returns the address of the table: the value of the ROM's own
   pointer variable `rom_phyFuns` (0x3ffae0c0), which the ROM's data
   image initialises to `g_phyFuns_instance` (0x3ffae0c4), the table
   itself, 106 words in the ROM's reserved data area.
2. Store that address in the library's variable `g_phyFuns`
   (0x3ffb0034 in the reference ELF).
3. Store 47 code addresses into 47 slots of the table, slot `n` at
   `table + 4n`, in the order of the table below.

Nothing else: no register access, no other variable, no call, no
lock. The other 59 slots keep what the ROM's data image put there
(two of them, 72 and 96, are null in the ROM and stay null). The
install is idempotent: a second run stores the same values.
**Known**: read from the disassembly (the routine is straight-line: one call
and 48 stores), and by running it in the emulator on a table restored
from the ROM image and comparing before and after: 47 slots and the
4 bytes of `g_phyFuns` change, nothing else in RAM, no register
access (`analysis/emu/machine.py` `fresh_rom_table` and
`install_rom_table`; `CEDAR_TABLE_LOG=1 analysis/emu/compare.py
--install orig wakeup`).

The order of the 47 stores is of no consequence (nothing runs
between them); it is listed because it is what was observed. Columns:
"Original" is the routine stored, "Where" its placement in the
original (RAM: always in RAM; wake: in RAM when
`CONFIG_ESP_WIFI_SLP_IRAM_OPT`; section 4), "Ours" the function of
`src/` that is the body (the table of `analysis/emu/compare.py`,
`OURS_IN_TABLE`; "(state)" marks the five whose first parameter is
the state structure, 2.5), "ROM callers" the entries whose ROM
routines call this slot (2.4).

| Store | Entry | Original | Where | Ours | ROM callers (entries) |
|--:|--:|---|---|---|---|
| 1 | 43 | 0x400d8ea8..0x400d8f71 | flash | `cedar_rom43_pbus_force_mode` | 48, 49 |
| 2 | 56 | 0x400db534..0x400db538 | flash | `cedar_rom56_rfpll_reset` | 61, 63 |
| 3 | 57 | 0x400d90e0..0x400d913d | flash | `cedar_rom57_restart_cal` | 61, 63 |
| 4 | 59 | 0x400d9150..0x400d918f | flash | `cedar_rom59_wait_rfpll_cal_end` | 61, 63 |
| 5 | 102 | 0x400d8b50..0x400d8cbf | flash | `cedar_rom102_phy_get_vdd33` | none |
| 6 | 90 | 0x40081e20..0x40081ea0 | RAM | `cedar_rom90_chan_interp` | 91, 98 |
| 7 | 84 | 0x400d7120..0x400d7412 | flash | `cedar_rom84_pbus_rx_dco_cal` | none |
| 8 | 70 | 0x400d679c..0x400d694a | flash | `cedar_rom70_txdc_cal_v70` | 69 |
| 9 | 25 | 0x40080ad8..0x40080cbd | wake | `cedar_rom25_spur_coef_cfg` (state) | none |
| 10 | 12 | 0x400d0064..0x400d0306 | flash | `cedar_rom12_set_pbus_mem` | none |
| 11 | 13 | 0x4008006c..0x400800cc | RAM | `cedar_rom13_write_gain_mem` | none |
| 12 | 20 | 0x400d0544..0x400d0565 | flash | `cedar_rom20_bb_bss_bw_40_en` **to write** | none |
| 13 | 23 | 0x400d039c..0x400d03bf | flash | `cedar_rom23_bb_tx_ht20_cen` **to write** | none |
| 14 | 28 | 0x400809d4..0x400809f6 | wake | `cedar_rom28_bss_cbw40_dig` | none |
| 15 | 29 | 0x40080a18..0x40080a80 | wake | `cedar_rom29_cbw2040_cfg` | none |
| 16 | 3 | 0x4008002c..0x40080046 | RAM | `cedar_rom3_enable_agc` | none |
| 17 | 1 | 0x4008002c..0x40080046 | RAM | `cedar_rom1_phy_enable_agc` | none |
| 18 | 83 | 0x400d7078..0x400d70ed | flash | `cedar_rom83_dc_iq_est` | 84 |
| 19 | 105 | 0x40082f58..0x40082f7c | wake | `cedar_rom105_tx_pwctrl_bg_init` | none |
| 20 | 18 | 0x400d0318..0x400d038d | flash | `cedar_rom18_start_tx_tone` **to write** | none |
| 21 | 76 | 0x400d6a00..0x400d6a9c | flash | `cedar_rom76_get_fm_sar_dout` | 77, 94 |
| 22 | 78 | 0x400d6ad0..0x400d6b9f | flash | `cedar_rom78_txiq_get_mis_pwr` | 79 |
| 23 | 81 | 0x400d6f80..0x400d7016 | flash | `cedar_rom81_iq_est_enable` | 83, 87 |
| 24 | 82 | 0x400d7028..0x400d705b | flash | `cedar_rom82_iq_est_disable` | 83, 87 |
| 25 | 32 | 0x400d0450..0x400d0539 | flash | `cedar_rom32_check_noise_floor` **to write** | none |
| 26 | 97 | 0x400d7fc0..0x400d81e1 | flash | `cedar_rom97_rfcal_pwrctrl` | none |
| 27 | 31 | 0x400d03d0..0x400d040d | flash | `cedar_rom31_phy_get_noisefloor` **to write** | none |
| 28 | 71 | 0x400830d0..0x40083142 | wake | `cedar_rom71_en_pwdet` | 105 |
| 29 | 33 | 0x400808bc..0x4008091d | RAM | `cedar_rom33_set_noise_floor` (state) | none |
| 30 | 2 | 0x40080008..0x40080022 | RAM | `cedar_rom2_disable_agc` | none |
| 31 | 0 | 0x40080008..0x40080022 | RAM | `cedar_rom0_phy_disable_agc` | none |
| 32 | 75 | 0x400821e8..0x40082211 | RAM | `cedar_rom75_read_sar_dout` | 76, 102, 103 |
| 33 | 54 | 0x400d8f7c..0x400d901b | flash | `cedar_rom54_pbus_xpd_tx_on` | 69 |
| 34 | 92 | 0x400d7bb8..0x400d7da7 | flash | `cedar_rom92_rfcal_txcap` | none |
| 35 | 67 | 0x40081de4..0x40081e17 | RAM | `cedar_rom67_txbbgain_to_index` | 101 |
| 36 | 68 | 0x400d6744..0x400d675d | flash | `cedar_rom68_index_to_txbbgain` | 69, 101 |
| 37 | 37 | 0x400835dc..0x400836bf | RAM | `cedar_rom37_chip_i2c_read_reg` (state) | 38 |
| 38 | 39 | 0x400836e8..0x40083795 | RAM | `cedar_rom39_chip_i2c_write_reg` (state) | 40 |
| 39 | 73 | 0x400d69b8..0x400d69e5 | flash | `cedar_rom73_txcal_work_mode` | none |
| 40 | 91 | 0x40082e7c..0x40082efa | RAM | `cedar_rom91_set_txcap_reg` | none |
| 41 | 95 | 0x400d7f58..0x400d7fac | flash | `cedar_rom95_meas_tone_pwr_db` (state) | none |
| 42 | 48 | 0x40083dd0..0x40083df6 | RAM | `cedar_rom48_pbus_debugmode` | 69 |
| 43 | 46 | 0x40083e14..0x40083e74 | RAM | `cedar_rom46_pbus_force_test` | 8, 50, 51, 52, 53, 54, 55, 69, 70, 84 |
| 44 | 15 | 0x400800e0..0x40080108 | RAM | `cedar_rom15_set_txclk_en` | 10, 73 |
| 45 | 16 | 0x4008011c..0x40080144 | RAM | `cedar_rom16_set_rxclk_en` | 10 |
| 46 | 60 | 0x400d91bc..0x400d9254 | flash | `cedar_rom60_rfpll_set_freq` | 61, 63 |
| 47 | 100 | 0x40082e44..0x40082e5a | RAM | `cedar_rom100_get_rf_gain_qdb` **to write** | 101 |

Entries 0 and 2 get the same routine, and so do 1 and 3; hence 45
distinct routines for 47 slots.

What each entry does and its signature: `spec/rom_table.md`; the
specification of each body is in the file named by the comment above
the function in `src/`. Six entries have no body yet: 2.3.

### 2.2 The entries that keep the ROM's routine

The 59 not in the table above: 4..11, 14, 17, 19, 21, 22, 24, 26, 27,
30, 34, 35, 36, 38, 40, 41, 42, 44, 45, 47, 49..53, 55, 58, 61..66,
69, 72, 74, 77, 79, 80, 85..89, 93, 94, 96, 98, 99, 101, 103, 104.
The install must not touch them. **Known** (the same before/after
comparison).

Of these, our code calls 29 through its hardware layer (25 as
`cedar_hal_romN_...` in `src/cedar_hal.h`: 8, 10, 11, 17, 19, 24, 30,
47, 49, 50, 51, 52, 53, 55, 58, 61, 62, 63, 69, 74, 77, 80, 89, 94,
99; and the four internal I2C accessors 38, 40, 41, 42 behind the
layer's I2C functions), and those ROM routines call 7 more kept ones
(44, 45, 85, 86, 87, 88, 93). 23 kept entries are reached by nothing
our code does (4, 5, 6, 7, 9, 14, 21, 22, 26, 27, 34, 35, 36, 64,
65, 66, 72, 79, 96, 98, 101, 103, 104). **Known** for the ROM side
(`analysis/rom_callers.py --by-caller`); the list of 29 is read from
`src/cedar_hal.h` and has to be redone if that file changes.

### 2.3 The six replaced entries without a body

Entries 18, 20, 23, 31, 32 and 100. All six were read from the
disassembly and run alone in the emulator
(`analysis/emu/trace_orig.py 0xADDRESS ARGS`, which takes the start
address of a routine that has no link name). Conventions as in 1.4.
Each has a comparison case (section 6) under the name given, which
is also the name `OURS_IN_TABLE` expects; all are called with the
ROM's signature and take no state.

Who can reach them is 2.4: in a Wi-Fi-only image, nobody. They are
specified because the install is to be the same as the original's,
and because five of the six are one screen of code together.

#### Entry 18: tone by frequency

Observed at 0x400d0318..0x400d038d. Replaces `rom_start_tx_tone`.
`void (int en1, int freq1, int att1, int en2, int freq2, int att2)`.
Name: `cedar_rom18_start_tx_tone`.

1. Read 0x3ff460b8 once. `wide` = bit 29 of the value.
2. For each of `freq1`, `freq2` (signed 32-bit): if `wide`,
   `step = ((freq * 128) / 5) & 0xfff`; else
   `step = ((freq * 32) / 5) & 0x3ff`. The division is C division
   of signed integers (towards zero).
3. Call ROM entry 17 (`rom_start_tx_tone_step`, not replaced;
   `cedar_hal_rom17_start_tx_tone_step`) with
   `(en1 & 0xff, step1, att1 & 0xff, en2 & 0xff, step2, att2 & 0xff)`.

**Known**: the arguments entry 17 receives were captured for 15
frequency pairs (negative, larger than 16 bits, the limits) with bit
29 forced to each value, 60 calls, and agree with step 2.

One difference that cannot be removed without changing the hardware
layer: the original hands the low 8 bits of `en1` and `en2` to entry
17 as they are, and the ROM routine puts them into a register field
unmasked (with `en1` = 2 a different bit of 0x3ff460b8 is set than
with 1). `cedar_hal_rom17_start_tx_tone_step` declares both as
`bool`, so a value other than 0 or 1 arrives as 1 (**Known**: a
scratch body compared with enables 2 and 0x100 differs from the
original in exactly that field). Entry 18 has no caller (2.4), so
this is noted and not pursued; the comparison case passes 0 and 1.

**Meaning (not normative).** Starts the baseband test tone
generator with one or two tones given in MHz instead of in the
generator's phase step. 0x3ff460b8 bit 29 **Likely** says the
generator runs at the 160 MHz sample rate with a 12-bit phase
accumulator (step = f × 4096 / 160 = f × 128 / 5) instead of 40 MHz
with 10 bits (f × 1024 / 160 = f × 32 / 5); the same register holds
the tone controls that entry 17 writes. `att` is the tone's
attenuation, `en` its enable (`spec/rom_table.md`, entry 17).

#### Entry 20: 40 MHz baseband enable

Observed at 0x400d0544..0x400d0565. Replaces `rom_bb_bss_bw_40_en`.
`void (int on)`. Name: `cedar_rom20_bb_bss_bw_40_en`.

1. If `on` (all 32 bits) is zero: nothing, no access.
2. Else 0x3ff00024 `[3:2]` <- 1 (one read, one write).

**Known**.

**Meaning (not normative).** 0x3ff00024 is `DPORT_WIFI_BB_CFG_REG`
(named in `soc/dport_reg.h` without its fields). The 2-bit field
is **Likely** the baseband's clock or bandwidth mode, 1 being the
40 MHz capable one; nothing ever writes another value, which is why
"off" does nothing. The bandwidth procedures of `spec/bandwidth.md`
do not use this entry.

#### Entry 23: HT20 centre

Observed at 0x400d039c..0x400d03bf. Replaces `rom_bb_tx_ht20_cen`.
`void (int on)`. Name: `cedar_rom23_bb_tx_ht20_cen`.

1. 0x60033c6c bit 27 <- `on & 1` (one read through the ordinary
   read, one write).

The address is used as written: it is the same register as
0x3ff73c6c seen through the other bus (`spec/glossary.md`), and the
trace shows 0x60033c6c. **Known**.

**Meaning (not normative).** A MAC-block register (0x3ff73c00 is the
block of the MAC's timers and transmit control). By the ROM name the
bit centres a 20 MHz HT transmission in the 40 MHz baseband instead
of sending it in one half (**Guess**).

#### Entry 31: noise floor reading, clamped

Observed at 0x400d03d0..0x400d040d. Replaces
`rom_phy_get_noisefloor`. `int16_t (void)`. Name:
`cedar_rom31_phy_get_noisefloor`.

1. `v` = read 0x3ff5c050. `n = (v & 0x3ff) - 1024` (so -1024..-1).
2. `r` = -352 if `n >= -351`; else -392 if `n < -392`; else `n`.
3. 0x3ff5d050 bit 0 <- 1 (one read, one write).
4. Return `r`.

**Known** (seeds giving all three branches of step 2).

**Meaning (not normative).** 0x3ff5c050 `[9:0]` is the receiver's
measured noise floor as a 10-bit two's-complement number in
0.25 dBm (the same encoding as the field `read_hw_noisefloor`
returns, `spec/runtime.md` 1.1), here read as "always negative".
The result is limited to -392..-352, that is -98 dBm..-88 dBm.
Setting 0x3ff5d050 bit 0 **Likely** restarts or acknowledges the
measurement so that the next reading is fresh. The run-time noise
floor tracking (`noise_check_loop`) does its own reading with wider
limits and does not use this entry.

#### Entry 32: measure the noise floor now

Observed at 0x400d0450..0x400d0539. Replaces
`rom_check_noise_floor`. `int16_t (void)`. Name:
`cedar_rom32_check_noise_floor`.

With N = 0x3ff5c018:

1. N bit 23 <- 0; N bit 25 <- 1; N bit 25 <- 0; N bit 23 <- 1 (four
   field writes, eight accesses).
2. `t0` = a **plain** load of 0x60033c00 (not the ordinary read: no
   DPORT protection; `cedar_hal_reg_read_raw`). `late` = false.
3. Loop:
   1. read N (ordinary read). If bit 24 is set, leave the loop.
   2. if `late`, leave the loop.
   3. `t` = plain load of 0x60033c00. If `t - t0` (unsigned 32-bit)
      is greater than 10000, `late` = true.
4. `r` = the clamped reading of entry 31, steps 1 and 2 (one read of
   0x3ff5c050); **without** entry 31's step 3.
5. Return `r` if `late` is false, else `-r` (a positive value
   352..392).

Note that after the time limit the loop reads N once more and then
leaves whatever it reads, and the result is negated even if that
last read had bit 24 set. **Known**: traced on seeds where the bit
is set at once and where it never is (2235 accesses, result 352 or
392 by the reading), and compared with a scratch body over 12 seeds.

**Meaning (not normative).** A one-shot noise floor measurement.
0x60033c00 is the MAC's free-running microsecond counter (the same
one the watchdog-free delays of the library read), so the limit is
10 ms. Bits 23 and 25 of 0x3ff5c018 **Likely** take the noise floor
out of forced mode and pulse a "start measurement" bit; bit 24 is
"measurement done". The sign of the result tells the caller whether
the measurement completed: negative is a reading in 0.25 dBm,
positive is the same reading after a time-out. 0x3ff5c018 is also
the register whose `[14:5]` holds the noise floor in force
(`spec/runtime.md` 1.1).

#### Entry 100: RF gain step in quarter dB

Observed at 0x40082e44..0x40082e5a (always in RAM). Replaces
`rom_get_rf_gain_qdb`. `uint8_t (uint8_t index)`. Name:
`cedar_rom100_get_rf_gain_qdb`.

1. `k = (index - 1) & 0xff`.
2. If `k < 6` return `T[k]` with `T = {14, 10, 8, 7, 6, 5}`;
   else return 5.

No access. So index 1..6 gives 14, 10, 8, 7, 6, 5, and 0 or anything
above 6 gives 5. **Known** (all 256 values).

**Meaning (not normative).** By the ROM name, the size of one step
of the RF (PA) analogue gain in quarter dB, by gain index: 3.5 dB
for the first step down to 1.25 dB. Its only caller is the ROM's
`rom_correct_rf_ana_gain` (entry 101), which turns a wanted power
change into gain index steps and which nothing calls. The table is
6 bytes of read-only data; because the original keeps this routine
in RAM its table is in RAM too (4.2).

### 2.4 Who calls the replaced entries

Three kinds of caller exist: our own code (which calls the bodies
directly or through the table, its choice), ROM routines (which go
through the table and therefore need the slot filled), and other
binaries through `g_phyFuns`.

**ROM callers.** `analysis/rom_callers.py` disassembles the ROM ELF
of ESP-IDF, follows every load of `rom_phyFuns` (51 places; the
ROM's PHY code is 0x40002f6c..0x40006673 and reaches the table in no
other way) to the indirect calls made through it, and lists per
entry the ROM functions that call it. 173 of the 176 indirect calls
in that range are attributed automatically; the other three were
read by hand (`rom_i2c_writeReg_Mask` keeps the pointer on its
stack: entry 40; `rom_rfcal_txcap`: entry 42 twice). The ROM of
chip revision 3 (`esp32.rom.eco3.ld`) adds no PHY code, and running
the tool with `--rev 300` gives the same result. The last column of
the table in 2.1 is this list, by entry number. **Known**.

Consequences:

- 24 of the 47 replaced entries are called by some ROM routine (15,
  16, 37, 39, 43, 46, 48, 54, 56, 57, 59, 60, 67, 68, 70, 71, 75, 76,
  78, 81, 82, 83, 90, 100). For those the slot **must** hold our
  function or the ROM routine does the wrong thing; these are what
  the hybrid build depends on the original for today.
- Of those ROM routines, the ones our code actually starts (through
  the 29 kept entries of 2.2) call these replaced entries: 15, 16,
  37, 39, 43, 46, 48, 54, 56, 57, 59, 60, 68, 70, 76, 81, 82
  (17 entries). The other 7 with ROM callers (67, 71, 75, 78, 83, 90,
  100) are called only by ROM routines whose own entries are
  replaced, or that nothing calls.
- The six of 2.3: entries 18, 20, 23, 31 and 32 have **no** ROM
  caller. Entry 100 has one, `rom_correct_rf_ana_gain` (entry 101,
  kept), and entry 101 has no caller in the ROM and none in the
  library.

**Callers in the library.** Counting the indirect calls of the
original by table offset (`analysis/inventory.py`,
`rom_table_calls`): no routine of the original calls entry 18, 20,
23, 31, 100 or 101. Entry 32 is called from one place, an exported
routine (0x400d2274 onwards, link name `noise_init`) that only
`librftest.a` imports. **Known**.

**Other binaries.** `librtc.a` reads `g_phyFuns` in four functions
and calls entries 41 and 42 only (the kept I2C mask accessors);
those functions are discarded in a Wi-Fi-only link. No object of the
stock Wi-Fi libraries, of `libcoexist.a` or of CedarMAC refers to
`g_phyFuns`, `rom_phyFuns`, `phy_get_romfuncs` or any ROM PHY
routine (**Known**: undefined symbols of every member, and a search
of the CedarMAC sources).

**Run check.** In the emulator the original was initialised (full
calibration and from stored data, 4 seeds each) and then every link
name of section 1 was called once or more (320 calls), with a
watch on the six routines: none was entered
(a scratch script on `analysis/emu/machine.py`; `Cpu.on_call`).
And with our install in the harness, putting the original's routine
back into one of the six slots (`CEDAR_INSTALL_LEAK=N`, section 6)
leaves every comparison case passing, where the same done to a slot
that is used (70, 37) fails the cases that reach it. **Known** for
those runs.

So in a Wi-Fi-only image the six cannot be reached (**Known** as far
as callers can be found statically, which for code that only makes
calls through one table is complete; the remaining way would be
code that computes a table offset, and none was seen). An install
that left these six slots to the ROM's routines would behave the
same in such an image. The specification still asks for all 47
(2.5), because the cost is about 60 lines and the alternative is a
table that silently differs from the original's the day a test
library is linked.

### 2.5 Our install

A function of `src/`, with exactly this name and signature (the
harness looks for it, section 6):

```c
void cedar_rom_table_install(struct cedar_phy *phy, void (**table)(void));
```

- `table` is the address the ROM's `phy_get_romfuncs` returned. The
  function stores into the 47 slots of 2.1 and into no other, and
  does nothing else to memory outside our own data: no register
  access, no call into the ROM. Calling it again is harmless.
- It does **not** obtain the table and does not set `g_phyFuns`;
  that is the caller's part, because the host build of the harness
  hands it a table of its own.
- Each slot gets a function with the ROM's signature for that entry
  (`spec/rom_table.md`). 42 bodies have that signature already.
  Five take the state as their first parameter (25, 33, 37, 39, 95:
  `cedar_rom25_spur_coef_cfg`, `cedar_rom33_set_noise_floor`,
  `cedar_rom37_chip_i2c_read_reg`, `cedar_rom39_chip_i2c_write_reg`,
  `cedar_rom95_meas_tone_pwr_db`); for them the install stores a
  small function that supplies the state and calls the body. The
  state it supplies is the `phy` of the most recent install call,
  kept in a static pointer. (There is one state in a firmware; the
  pointer exists so that `src/` does not have to know where it is.)
- Placement: the functions stored into slots the original keeps in
  RAM go where section 4 says, **including the five small functions
  and the static pointer**. Entries 37 and 39 are the I2C accessors
  that everything in RAM ends up calling.
- Entries 0 and 2 may share a function, and 1 and 3, as in the
  original, or not; nothing can tell.

The target side, `cedar_hal_rom_table_install()` of the standalone
hardware layer (called by `cedar_register_chipv7_phy` where the
original calls its install):

```c
g_phyFuns = phy_get_romfuncs();          /* ROM, 0x40004100 */
cedar_rom_table_install(&state, g_phyFuns);
```

with `state` the one state of 1.5 and `phy_get_romfuncs` declared by
the target (it is in `esp32.rom.ld`; no ESP-IDF header declares it,
**Known** by search).

When the install must have run. The ROM table lives in the ROM's
reserved data (0x3ffae000..0x3ffae6e0, reserved from the heap by
`SOC_RESERVE_MEMORY_REGION` in `heap/port/esp32/memory_layout.c`),
which is initialised by the ROM at reset and survives deep sleep
only as far as the ROM re-initialises it on the next boot: after
every reset the table is the ROM's again (**Known** for the image;
**Likely** for every reset cause, from the ROM's data being copied
by its start-up code). `register_chipv7_phy` runs once after each
boot before any other use of the radio (`phy_init.c`), and installs.
Light sleep and modem sleep keep RAM, so `phy_wakeup_init` needs no
install and the original does none (**Known**,
`spec/init_entry.md` 5). Link names called **before** the first
`register_chipv7_phy` (`phy_init_param_set`, `get_phy_version_str`,
`phy_get_rf_cal_version`: the calls `phy_init.c` makes first) use
neither the table nor the ROM's PHY routines (**Known**: their
specifications have no such call).

## 3. Other ties between ROM, library and firmware

The question: once the table is ours, is there any other way in
which the ROM, the firmware or the hardware reaches into the PHY
library, or expects it to have set something up?

### 3.1 ROM to library

- **The table is the only way.** The ROM's PHY routines
  (0x40002f6c..0x40006673, from the first table routine to the end
  of `rom_tx_pwctrl_bg_init`; the ROM's task code follows) load the table address from `rom_phyFuns`
  (0x3ffae0c0) every time, in 51 places, and call through it. They
  hold no other pointer into RAM: every other literal of that range
  is a register address, a constant, a ROM routine (`ets_printf`,
  `ets_delay_us`, the compiler's arithmetic helpers) or ROM read-only
  data. **Known**: every `l32r` literal of that range in the
  disassembly of the ROM ELF was classified by value; the only one
  in 0x3ff80000..0x3fffffff that is not a peripheral register is
  0x3ffae0c0.
- **`rom_phyFuns` is not the library's to set.** The ROM's data image
  initialises it to the table's address and the original never writes
  it: no literal of the original is an address in 0x3ffae000..0x3ffaffff
  (**Known**, search of the reference disassembly), and in the
  emulator it holds 0x3ffae0c4 before any library code has run
  (`Machine.fresh_rom_table`). Ours must not write it either.
- **The ROM's PHY routines have no state of their own** in RAM (no
  `.bss` or `.data` literal in that range, as above), so there is no
  ROM variable the library has to initialise. **Known**.
- No ROM code outside that range loads the table pointer or the
  table's address (**Known**, the same scan over the whole ROM), so
  the ROM's boot code does not use the table on its own.

### 3.2 Library to firmware and ROM

What the original imports, complete (**Known**: the undefined symbols
of the reference link, `build/ref/esp32/externals.txt`):

| From | Symbols | For ours |
|---|---|---|
| firmware | `phy_enter_critical`, `phy_exit_critical`, `phy_printf`, `esp_dport_access_reg_read`, `rtc_get_xtal`, `temprature_sens_read`, `set_xpd_sar`, `__divsf3` | the hardware layer already uses the first seven the same way (`target/esp32/cedar_hal_esp32.c`); they stay where they are (`esp_phy`, `esp_hw_support`, `librtc.a`) |
| ROM, direct | `phy_get_romfuncs`, `ets_delay_us`, `memcpy`, `sprintf`, `__divdf3`, `__divdi3`, `__floatunsidf`, `__truncdfsf2` | unchanged |
| ROM, through the table | the 59 kept entries (2.2) | unchanged |

Nothing in this list registers anything: the original installs **no
interrupt handler, no callback, no timer and no task**, and it
exports no function pointer other than through the table
(**Known**: it imports no function that could register one, and its
initialised data holds no code address; the read-only data holds
code addresses only in the compiler's jump tables of `switch`
statements). The baseband watchdog interrupt of
`bb_wdt_int_enable` is taken by the MAC's interrupt handler (the
stock library's, or CedarMAC's `mac_isr`), which then calls
`bb_wdt_get_status` and `bb_wdt_timeout_clear`: the library only
enables the source and acknowledges it.

### 3.3 Firmware to library, other than by link name

- `phy_init.c` gives the library two buffers at
  `register_chipv7_phy` (init data, calibration data). The original
  keeps the **calibration data pointer** and reads and writes the
  buffer later (wake, channel change, tracking); the buffer belongs
  to `esp_phy` and lives as long as the firmware (**Known**,
  `spec/cal_data.md`). Ours does the same already.
- `esp_phy` keeps its own reference counts and locks around
  `esp_phy_enable` and `esp_phy_disable`; the library is not
  re-entered concurrently by `esp_phy` (**Known**, `phy_init.c`).
- `set_xpd_sar`: section 1.3. `-u include_esp_phy_override` is a
  link option of `esp_phy` itself and stays in force with our
  library.
- The Wi-Fi libraries read no variable of the library (1.2). The
  test libraries do (29 variables); they are out of scope.

### 3.4 Hardware

Interrupt sources the PHY enables: only the baseband watchdog
(`spec/runtime.md` 2). Hardware state that must be the library's
doing before the MAC is used is what `register_chipv7_phy` and
`phy_wakeup_init` do; nothing else was found that the original sets
outside its link names and the table (the 287 functions are either
reachable from a link name, a table slot, or from nothing:
`spec/cal_bt_tx.md` 4).

## 4. Placement in memory

### 4.1 The original's classes

The original's objects put code and data into input sections whose
names decide where the linker script of ESP-IDF places them
(`analysis/placement.py`, which reads the section headers of the
archive members and maps symbols to addresses of the reference ELF;
`--names` for analysis use only). **Known**:

| Input sections | What | Count, bytes | Where ESP-IDF puts it |
|---|---|---|---|
| `.iram1.N` | code | 66 functions, 8711 | RAM (`iram0`), always: the pattern `.iram1 .iram1.*` of every archive goes there |
| `.phyiram.N` | code | 29 functions, 5454 | by `components/esp_phy/linker.lf`: scheme `phy_iram`, which is RAM when `CONFIG_ESP_WIFI_SLP_IRAM_OPT` is set and flash otherwise |
| `.text` | code | 193 functions (one of them empty), 39236 | flash |
| `.rodata` (and string sections) | constants, jump tables | 2501 | RAM (`dram0`), because `linker.lf` maps the whole archive with `* (noflash_data)` |
| `.data` | initialised variables | 16 symbols, 44 | RAM |
| `.bss` and common | zeroed variables | 62 symbols, 640 | RAM |

So **all** data of the original is in RAM, also the constants that
only flash-resident code uses; and code is in three classes. With
`CONFIG_ESP_WIFI_SLP_IRAM_OPT` off the `.phyiram` class is ordinary
flash code. The option is off in the test application's builds
(`build/radio/tx_stock_orig/sdkconfig`; its Kconfig default is on
only for chips with 802.11ax), so on the boards so far the wake
class has run from flash.

### 4.2 Which routines

Below, every routine of the two RAM classes, by address in the
reference ELF. "Class": always = `.iram1`, wake = `.phyiram`.
"What": the table entry it is installed in, and its link name where
it has a public one. "Specified in": the files of `spec/` that cite
the address range (the function of `src/` is the one whose comment
names that section; for table entries it is `cedar_romN_...`).
"W" says whether the routine is reachable from the link names of a
Wi-Fi-only image (section 1, all 36) or from a replaced table entry
that such an image reaches (`analysis/closure.py`): "no" rows are
Bluetooth, test or dead code and need no counterpart.

| Address range | Bytes | Class | What | Specified in | W |
|---|--:|---|---|---|---|
| 0x40080008..0x40080022 | 27 | always | entry 2, 0 | `init_entry`, `init_overview` | yes |
| 0x4008002c..0x40080046 | 27 | always | entry 3, 1 | `init_entry`, `init_overview` | yes |
| 0x4008006c..0x400800cc | 97 | always | entry 13 | `tx_power` | yes |
| 0x400800e0..0x40080108 | 41 | always | entry 15 | `init_defaults`, `init_overview`, `narrowband` | yes |
| 0x4008011c..0x40080144 | 41 | always | entry 16 | `init_defaults`, `init_overview`, `narrowband` | yes |
| 0x40080174..0x400801d9 | 102 | always | `disable_wifi_agc` | `channel_change`, `init_entry`, `init_overview` | yes |
| 0x40080208..0x40080270 | 105 | always | `enable_wifi_agc` | `channel_change`, `init_entry`, `init_overview` | yes |
| 0x40080280..0x400802c7 | 72 | always | `wr_bt_tx_atten` | `init_baseband`, `init_overview` | yes |
| 0x400802e0..0x400803d9 | 250 | always | `wr_bt_tx_gain_mem` | `init_baseband`, `init_overview` | yes |
| 0x400803f4..0x400804b9 | 198 | always | `set_tx_gain_table` | `tx_power` | yes |
| 0x400804d8..0x40080687 | 432 | always |  | `runtime`, `tx_power` | yes |
| 0x40080698..0x400806c0 | 41 | always | `set_xpd_sar` | `tx_tracking` | no |
| 0x400806d0..0x400806f3 | 36 | always | `bb_wdt_rst_enable` | `cal_bt_tx` | no |
| 0x40080704..0x4008072d | 42 | always | `bb_wdt_int_enable` | `runtime` | yes |
| 0x4008073c..0x40080756 | 27 | always | `bb_wdt_timeout_clear` | `runtime` | yes |
| 0x40080760..0x4008076f | 16 | always | `bb_wdt_get_status` | `cal_bt_tx` | yes |
| 0x40080780..0x4008080a | 139 | always |  | `cal_tx_power`, `init_baseband`, `init_overview` | yes |
| 0x40080818..0x4008083d | 38 | always |  | `cal_bt_tx`, `init_baseband`, `init_overview` | yes |
| 0x40080844..0x40080853 | 16 | always |  | `cal_bt_tx` | no |
| 0x40080860..0x4008089c | 61 | always | `phy_wifi_enable_set` | `runtime` | yes |
| 0x400808bc..0x4008091d | 98 | always | entry 33 | `channel_change` | yes |
| 0x40080948..0x400809c9 | 130 | always | `phy_close_rf` | `init_entry`, `init_overview`, `narrowband` | yes |
| 0x40081d9c..0x40081de1 | 70 | always | `get_target_power_offset` | `cal_bt_tx`, `init_overview` | yes |
| 0x40081de4..0x40081e17 | 52 | always | entry 67 | `cal_bt_tx`, `init_overview` | yes |
| 0x40081e20..0x40081ea0 | 129 | always | entry 90 | `channel_change` | yes |
| 0x40081ef4..0x40082051 | 350 | always |  | `tx_power` | yes |
| 0x40082064..0x400820c8 | 101 | always |  | `tx_power` | yes |
| 0x400820fc..0x40082187 | 140 | always |  | `tx_power` | yes |
| 0x4008219c..0x400821de | 67 | always | `phy_pwdet_onetime_en` | `tx_tracking` | yes |
| 0x400821e8..0x40082211 | 42 | always | entry 75 | `tx_tracking` | yes |
| 0x40082220..0x40082351 | 306 | always |  | `tx_power` | yes |
| 0x4008235c..0x400823a2 | 71 | always | `get_rate_target_power` | `cal_bt_tx` | no |
| 0x400823b0..0x40082425 | 118 | always |  | `tx_power` | yes |
| 0x40082430..0x40082488 | 89 | always |  | `cal_bt_tx`, `init_overview` | yes |
| 0x4008249c..0x400825a2 | 263 | always |  | `cal_tx_power`, `tx_power` | yes |
| 0x400825c0..0x40082663 | 164 | always | `tx_gain_table_set` | `cal_tx_power`, `tx_power` | yes |
| 0x40082680..0x40082916 | 663 | always |  | `cal_tx_power`, `tx_power` | yes |
| 0x40082978..0x40082d05 | 910 | always |  | `cal_tx_power`, `tx_tracking` | yes |
| 0x40082d4c..0x40082e3d | 242 | always | `tx_pwctrl_background` | `tx_tracking` | yes |
| 0x40082e44..0x40082e5a | 23 | always | entry 100 | `cal_bt_tx` | yes |
| 0x40082e60..0x40082e77 | 24 | always |  | `cal_bt_tx` | no |
| 0x40082e7c..0x40082efa | 127 | always | entry 91 | `channel_change` | yes |
| 0x400831ac..0x400831c5 | 26 | always |  | `cal_bt_tx` | no |
| 0x400831f8..0x400832e5 | 238 | always |  | `synthesiser` | yes |
| 0x40083304..0x4008334b | 72 | always |  | `runtime` | yes |
| 0x4008336c..0x400833c3 | 88 | always | `phy_dis_hw_set_freq` | `channel_change` | yes |
| 0x40083414..0x4008352f | 284 | always | `phy_force_wifi_chan` | `runtime` | yes |
| 0x40083550..0x4008359a | 75 | always | `phy_en_hw_set_freq` | `channel_change` | yes |
| 0x400835dc..0x400836bf | 228 | always | entry 37 `ram_chip_i2c_readReg` | `hybrid_link`, `init_defaults`, `init_overview` | yes |
| 0x400836e8..0x40083795 | 174 | always | entry 39 | `hybrid_link`, `init_defaults`, `init_overview` | yes |
| 0x400837cc..0x4008385a | 143 | always | `phy_unforce_wifi_chan` | `runtime` | yes |
| 0x40083880..0x4008390d | 142 | always | `wifi_track_pll_cap` | `tx_tracking` | yes |
| 0x4008391c..0x40083939 | 30 | always | `phy_get_fetx_delay` | `runtime` | yes |
| 0x40083940..0x4008396b | 44 | always |  | `tx_tracking` | yes |
| 0x40083990..0x40083a58 | 201 | always |  | `cal_bt_tx` | no |
| 0x40083a7c..0x40083ab4 | 57 | always | `phy_bt_ifs_set` | `bandwidth`, `cal_bt_tx` | yes |
| 0x40083aec..0x40083b5d | 114 | always | `tsens_code_read` | `cal_data`, `init_entry`, `tx_tracking` | yes |
| 0x40083b74..0x40083be1 | 110 | always |  | `init_entry` | no |
| 0x40083bf0..0x40083c2a | 59 | always | `bt_track_tx_power` | `cal_bt_tx` | no |
| 0x40083c54..0x40083cbd | 106 | always | `bt_track_pll_cap` | `cal_bt_tx` | no |
| 0x40083cd0..0x40083d05 | 54 | always |  | `init_entry`, `init_overview` | yes |
| 0x40083d08..0x40083d37 | 48 | always |  | `cal_bt_tx` | no |
| 0x40083d48..0x40083db9 | 114 | always |  | `init_defaults`, `init_overview` | yes |
| 0x40083dd0..0x40083df6 | 39 | always | entry 48 | `init_defaults`, `init_entry`, `init_overview` | yes |
| 0x40083e14..0x40083e74 | 97 | always | entry 46 | `init_defaults`, `init_entry`, `init_overview` | yes |
| 0x40083eb0..0x40083f64 | 181 | always |  | `init_baseband`, `init_defaults`, `init_overview` | yes |
| 0x400809d4..0x400809f6 | 35 | wake | entry 28 | `bandwidth`, `narrowband` | yes |
| 0x40080a18..0x40080a80 | 105 | wake | entry 29 | `bandwidth` | yes |
| 0x40080ad8..0x40080cbd | 486 | wake | entry 25 | `spur` | yes |
| 0x40080ce8..0x40080d79 | 146 | wake | `set_chan_rxcomp` | `channel_change`, `init_entry` | yes |
| 0x40080d9c..0x40080de2 | 71 | wake |  | `cal_bt_tx` | no |
| 0x40080e18..0x40080ed5 | 190 | wake |  | `bandwidth`, `init_baseband` | yes |
| 0x40080f0c..0x40080fed | 226 | wake |  | `bandwidth`, `init_entry` | yes |
| 0x40081040..0x400810eb | 172 | wake |  | `init_baseband`, `init_overview`, `narrowband` | yes |
| 0x4008119c..0x40081342 | 423 | wake |  | `init_baseband`, `init_overview` | yes |
| 0x400813c0..0x400814d6 | 279 | wake |  | `init_baseband`, `init_overview`, `narrowband` | yes |
| 0x400814fc..0x4008157d | 130 | wake |  | `init_baseband`, `init_overview`, `narrowband` | yes |
| 0x40081594..0x400815c1 | 46 | wake |  | `cal_bt_tx` | no |
| 0x40081630..0x40081777 | 328 | wake | `rx_11b_opt` | `init_baseband`, `init_overview` | yes |
| 0x400817b8..0x40081841 | 138 | wake |  | `init_baseband`, `init_overview` | yes |
| 0x400818a0..0x40081966 | 199 | wake |  | `init_baseband`, `init_entry`, `init_overview` | yes |
| 0x400819d8..0x40081b82 | 427 | wake |  | `init_entry`, `init_overview` | yes |
| 0x40081ba0..0x40081bf9 | 90 | wake |  | `cal_data`, `init_defaults`, `init_entry`, `init_overview` | yes |
| 0x40081c1c..0x40081c77 | 92 | wake |  | `init_defaults`, `init_entry`, `init_overview`, `narrowband` | yes |
| 0x40081ccc..0x40081d91 | 198 | wake | `phy_wakeup_init` | `init_entry`, `init_overview` | yes |
| 0x40082f14..0x40082f49 | 54 | wake | `phy_set_bbfreq_init` | `init_baseband`, `init_overview`, `narrowband` | yes |
| 0x40082f58..0x40082f7c | 37 | wake | entry 105 | `init_baseband`, `init_overview` | yes |
| 0x40082fd0..0x400830a2 | 211 | wake |  | `tx_tracking` | yes |
| 0x400830d0..0x40083142 | 115 | wake | entry 71 | `init_baseband`, `tx_tracking` | yes |
| 0x40083148..0x4008318f | 72 | wake |  | `init_defaults`, `init_overview`, `narrowband` | yes |
| 0x40083194..0x400831a4 | 17 | wake |  | `cal_bt_tx`, `init_defaults` | no |
| 0x40083f70..0x40084075 | 262 | wake |  | `bandwidth`, `init_baseband` | yes |
| 0x40084080..0x40084115 | 150 | wake |  | `init_baseband`, `init_defaults`, `init_overview`, `narrowband` | yes |
| 0x40084154..0x40084426 | 723 | wake | `phy_i2c_init` | `init_defaults`, `init_entry`, `init_overview`, `narrowband` | yes |
| 0x40084428..0x40084447 | 32 | wake |  | `cal_bt_tx` | no |

Totals: always-RAM 66 routines, 8711 bytes, of which 55 (7973
bytes) are reachable in a Wi-Fi-only image; wake class 29 routines,
5454 bytes, of which 25 (5288 bytes).

Everything else, 193 routines, is flash code; among it are
`register_chipv7_phy` and all calibrations, the channel change
(`chip_v7_set_chan_nomac` and what it calls, apart from the rows
above), `noise_check_loop`, `read_hw_noisefloor`, the antenna
functions, `set_rx_sense`, the TX power ceiling, and the seven
functions of 1.4 except `bb_wdt_get_status`.

### 4.3 What the placement is needed for

"Placed the same" is the requirement. This section says which part
of it is known to be load-bearing, so that a deviation can be
judged.

1. **Called with the flash cache off: `bb_wdt_get_status` and
   `bb_wdt_timeout_clear`.** In the stock image the only
   RAM-resident code outside the PHY library that calls a PHY link
   name directly is in `libpp.a`: one function calls
   `bb_wdt_get_status` and `bb_wdt_timeout_clear` (it is part of the
   Wi-Fi interrupt handling), another calls `read_hw_noisefloor`
   (**Known**: callers of each link name in the linked ELF by
   address range, a scratch script on the disassembly of
   `build/radio/tx_stock_orig`). The stock adapter installs the
   Wi-Fi interrupt handler with `xt_set_interrupt_handler`
   (`esp_wifi/esp32/esp_adapter.c`), not through `esp_intr_alloc`,
   so it is **Likely** not held off while the flash cache is
   disabled (during flash writes, for instance the NVS store of
   calibration data). The two watchdog functions therefore must be
   in RAM with everything they use; in the original each is a
   register access through `esp_dport_access_reg_read`, which is in
   RAM (**Known**, `analysis/iram_check.py` on that ELF: no place
   leaves RAM from `bb_wdt_get_status`, `bb_wdt_timeout_clear`,
   `bb_wdt_int_enable`, `phy_wifi_enable_set`, `disable_wifi_agc`,
   `enable_wifi_agc`). `read_hw_noisefloor` is flash code in the
   original although its caller is in RAM: that caller is then not
   safe either, and ours need not be better.
2. **CedarMAC needs none of it.** Its interrupt handler is in RAM
   and defers to the radio task; all PHY calls are made from flash
   code (**Known**: the same scan on `build/radio/tx_cedarmac_orig`
   finds no RAM-resident caller of any PHY link name outside the
   library).
3. **The original's RAM classes are not closed**, so they are not a
   "safe without flash" guarantee as a whole (**Known**,
   `analysis/iram_check.py` on the stock ELF, roots the public
   always-RAM names):
   - `phy_close_rf` (always RAM) calls `noise_check_loop` (flash)
     and `set_xpd_sar` (the firmware's, flash);
   - the detector enable 0x4008219c (always RAM, called by
     `tx_pwctrl_background`) calls 0x40082fd0, which is of the wake
     class and so in flash unless `CONFIG_ESP_WIFI_SLP_IRAM_OPT`;
   - the tracking routine 0x40082978 calls `phy_printf` (flash) on
     its print branch;
   - with `CONFIG_ESP_WIFI_SLP_IRAM_OPT` (`build/radio/cfg_stock_max`),
     `phy_wakeup_init` is in RAM but its closure calls flash code in
     five places (the frequency offset routine, the I2C master and
     front-end register defaults, `phy_printf` twice).
   The always-RAM class is **Likely** "what runs often or from the
   Wi-Fi task's hot paths" (AGC gating, TX power tracking, I2C
   accessors, gain tables) and the wake class "what a wake from
   modem sleep executes", placed in RAM to shorten the wake when the
   option is chosen: speed, not necessity. `esp_phy` places its own
   `esp_phy_enable` and `esp_phy_disable` the same way under the
   same option (`linker.lf`).
4. **Timing.** The emulator's time axis (`compare.py --timing`,
   `--xt-place`) counts instructions and treats flash and RAM code
   alike except where told; whether placement changes anything the
   radio sees was not measured. **Guess**: it does not, beyond the
   wake time.

### 4.4 What ours has to do

1. Give every function of `src/` and of the target layer that is
   the counterpart of an "always" row (W = yes) the always-RAM
   class, and of a "wake" row the wake class; plus, in the same
   class, every function of ours they call that has no row of its
   own because our code is cut differently (register field helpers,
   the hardware layer's read, write, I2C and delay functions for the
   always class). The second half is the part that needs a tool,
   not a list: `analysis/iram_check.py ELF --roots ...` follows the
   calls of RAM-resident code in the linked image and prints every
   place that leaves RAM. The target to meet:
   - no place leaves RAM from `bb_wdt_get_status` and
     `bb_wdt_timeout_clear` (hard requirement, 4.3.1);
   - from the other always-RAM link names, only the places the
     original leaves RAM too (4.3.3);
   - the link-name functions of 1.5 are in the class of their
     bodies; the five small functions of the install and its static
     pointer likewise (2.5).
2. Use the original's mechanism: section names. A function in an
   input section `.iram1.<anything>` goes to RAM in every ESP-IDF
   build without any fragment; a function in `.phyiram.<anything>`
   follows `CONFIG_ESP_WIFI_SLP_IRAM_OPT` when the component's
   linker fragment maps its archive with `* (phy_iram)` (the scheme
   is declared by `esp_phy`'s fragment and can be used from
   another component's). Suggested: two macros that the portable
   code puts on the definitions, defined by the target (on the host
   build to nothing), for example `CEDAR_RAM_ALWAYS` and
   `CEDAR_RAM_WAKE`, expanding to
   `__attribute__((section(".iram1.cedar." ...)))` and
   `".phyiram.cedar." ...` with a unique suffix per function. The
   alternative, naming each function in the fragment
   (`object:function (noflash)`), needs no change to `src/` but
   silently misses functions the compiler clones or inlines
   differently. **Known** (trial build, section 5.3): a stub in
   `.iram1.cedar_...` landed in RAM with no fragment entry; a stub
   in `.phyiram.cedar_...` landed in flash without the option and
   in RAM with it; `object:function (noflash)` entries work too.
3. Map all data of our archive to RAM as the original's is: the
   fragment line `* (noflash_data)`. Our read-only data is about
   2.4 KB (the hybrid build's archive: `.rodata` 2416 bytes), the
   original's 2.5 KB, so the cost is the same. This also puts the
   jump tables and constant tables of RAM-resident functions in RAM
   (entry 100's table, the gain tables) without thinking about each.
   **Known** (trial build): a 6-byte constant table of the stub
   archive was linked at 0x3ffb2a9c.
4. Variables: the one state structure and `g_phyFuns` are ordinary
   `.bss`/`.data` and land in RAM by default.
5. `librtc.a` keeps its own mapping (`* (noflash_text)`, all of it
   in RAM); nothing to do.

## 5. The ESP-IDF build

### 5.1 How ESP-IDF links the original

`components/esp_phy/CMakeLists.txt` (v6.1.1), for the ESP32
(**Known**, read):

- `add_prebuilt_library(esp_phy_libphy "${lib_dir}/libphy.a"
  REQUIRES esp_phy)` declares an imported static library target for
  the file `components/esp_phy/lib/esp32/libphy.a`, and the same for
  `librtc.a` (`esp_phy_librtc`); with
  `CONFIG_ESP_PHY_ENABLE_CERT_TEST` also `librftest.a` and
  `libbttestmode.a`.
- `target_link_libraries(${COMPONENT_LIB} PUBLIC ${libs_to_link})`
  puts them on the link line of everything that requires `esp_phy`.
- `target_link_options(${COMPONENT_LIB} INTERFACE "SHELL:-u
  include_esp_phy_override")` forces `phy_override.c` in.
- `LDFRAGMENTS linker.lf`: the mappings `[mapping:phy] archive:
  libphy.a` (4.1), `[mapping:rtc] archive: librtc.a` and
  `[mapping:esp_phy]`. A mapping is matched by archive **file
  name**; an archive that is not in the link simply matches nothing.
- `CONFIG_APP_NO_BLOBS` drops every binary library and the fragment.
  It is not a way to our goal: it also removes `librtc.a`, the stock
  Wi-Fi libraries cannot be built with it, and CedarMAC's
  `CMakeLists.txt` stops with an error when it is set.

### 5.2 Proposal

An external component (the standalone counterpart of `idf/cedarphy`;
same place, a second directory or an option of the first, the
implementer's choice) that an application gets by adding its parent
to `EXTRA_COMPONENT_DIRS` and requiring it. No file of ESP-IDF is
changed. It does four things:

1. **Compiles ours** into its own component archive: `src/*.c`, the
   ESP32 hardware layer, the link-name layer of 1.5; without the
   hybrid wrapper and shim.
2. **Takes the original out of the link** by pointing the imported
   target at an archive without members:

   ```cmake
   set(none "${CMAKE_CURRENT_BINARY_DIR}/none/libphy.a")
   file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/none")
   file(WRITE "${none}" "!<arch>\n")
   set_property(TARGET esp_phy_libphy PROPERTY IMPORTED_LOCATION "${none}")
   ```

   This is the mechanism the hybrid component already uses to
   substitute its modified copy of the original, turned to the other
   end. `esp_phy`'s target stays, so nothing that depends on it
   changes. The component must check `if(NOT TARGET esp_phy_libphy)`
   and fail with a message, as the hybrid one does.
3. **Optionally forces its link-name object into the link**:

   ```cmake
   target_link_options(${COMPONENT_LIB} INTERFACE "SHELL:-u cedarphy_link_anchor")
   ```

   with `cedarphy_link_anchor` a symbol defined in the same source
   file as the link names. The link names are called from archives
   that can come later on the link line than ours (`libpp.a`,
   `libnet80211.a`, `libesp_phy.a`), and a linker that reads an
   archive once would then not take our object. In the trial the
   image linked **with and without** this option (**Known**,
   `sa_stock_noanchor_trial`: ESP-IDF's link line resolves the
   archives against each other), so it is insurance against a
   different link order, not a necessity; `esp_phy` uses the same
   device for `phy_override.c`.
4. **Carries its own linker fragment** (`LDFRAGMENTS`), for its own
   archive name:

   ```
   [mapping:cedarphy]
   archive: libcedarphy.a
   entries:
       * (noflash_data)
       * (phy_iram)
   ```

   (`phy_iram` is the scheme of `esp_phy`'s fragment; the archive
   name is the component's.)

And three refusals, as configure-time errors: a target other than
the ESP32; `CONFIG_ESP_PHY_ENABLE_CERT_TEST` (the RF test library
needs 88 functions and 29 variables of the original that we do not
define; an image that referred to them would fail at link time
anyway, the check only makes the message readable); and
`CONFIG_BT_ENABLED` (the controller imports names we do not define,
`spec/cal_bt_tx.md` 3.4, and the Bluetooth half of the calibrations
has not been run on a chip).

`librtc.a` stays in the link. A Wi-Fi-only image takes two
functions from it (1.2).

### 5.3 What was verified by trial

All builds with `idf.py build` only, nothing flashed; the trial
component and its outputs are under `build/` (not in git):
`build/standalone_trial/components/cedarphy_sa`.

| Build (`build/radio/...`) | What | Result |
|---|---|---|
| `sa_stock_trial`, stubs off | test application, role tx, stock Wi-Fi library, original replaced by the empty archive, nothing defined | link fails with exactly the 22 undefined symbols of 1.2. **Known**: the empty archive is accepted by CMake, by the fragment generator and by the linker, and no member of the original is in the link |
| `sa_stock_trial`, stubs on | the same with 36 empty functions and `g_phyFuns` in the component | links; the map names `esp-idf/cedarphy_sa/none/libphy.a` as the only `libphy.a` and loads nothing from it. **Known** |
| `sa_cedarmac_trial`, stubs off / on | the same with CedarMAC (`sdkconfig.cedarmac`, `CEDARMAC_DIR`) | fails with exactly the 24 of 1.2 / links. **Known** |
| `sa_stock_trial`, placement | stub `phy_close_rf` in `.iram1.cedar_...`, stub `phy_wakeup_init` in `.phyiram.cedar_...`, a constant table, fragment as in 5.2 | `phy_close_rf` at 0x40085090 (RAM), `phy_wakeup_init` at 0x4014bb3c (flash), table at 0x3ffb2a9c (RAM). **Known** |
| `sa_stock_slp_trial` | the same with `CONFIG_ESP_WIFI_SLP_IRAM_OPT=y` forced | `phy_wakeup_init` at 0x400851a4 (RAM). **Known** |
| `sa_stock_noanchor_trial` | stubs on, without the `-u` option of 5.2 item 3 | links. **Known** |
| `cfg_stock_max`, `cfg_stock_cert` | the original, option sweeps of 1.1 | lists of 1.2 |

Not verified, because it needs the real implementation: that the
image runs (the stubs do nothing; such an image must never be
flashed), the RAM budget with our code in the classes of section 4
(the original's always-RAM class is 8.7 KB and ours replaces it, so
the budget should be the hybrid build's minus the original's share;
not measured).

### 5.4 What a wrong build looks like

- A name of section 1 not defined: undefined reference at link time,
  naming the importer. Good.
- Both libraries in the link (the swap not applied): duplicate
  definitions of every link name, at link time. Good.
- A test or Bluetooth library enabled: undefined references to
  names we do not define. Good, and the configure-time check of 5.2
  says why.
- The fragment missing: the image links and runs, with all our data
  split by ESP-IDF's defaults (read-only data in flash) and the wake
  class in flash. Not detected by the linker; `analysis/iram_check.py
  --placed` shows it.

## 6. Emulator arrangement

`analysis/emu/compare.py` (its module text has the full description;
this is the summary of what changed for this milestone).

### 6.1 Before, and still when `src/` has no install

Our side of every case was prepared by running the **original's**
install routine on the second machine; in the initialisation cases
the 41 slots `src/` has functions for were then pointed at ours, and
the six of 2.3 kept the original's routines. The run-time cases ran
with the original's table throughout. This is still what happens
while `src/` has no `cedar_rom_table_install`, and the first line of
every run says so:

```
table: src/ has no cedar_rom_table_install: the original's install routine
prepares our side; 41 of the 47 replaced slots are then pointed at src/
(not 18, 20, 23, 31, 32, 100: no function) in the initialisation cases
```

### 6.2 With an install in `src/`

When the built library defines `cedar_rom_table_install` with the
signature of 2.5, the harness uses it in the plain arrangement of
**every** case (host build and `--xt`), and says so:

```
table: cedar_rom_table_install of src/ installs the table on our side of
every case; the original's install routine is not run there, and any code
of the original entered during a compared call fails the case
```

- Our machine starts from the table as the ROM's data image has it
  (`Machine.fresh_rom_table` in `machine.py`: the 106 words and the
  ROM's pointer are restored from the ROM ELF).
- Our install is called with our state and that table before the
  compared call, and again where our initialisation asks its
  hardware layer for the install (`cedar_hal_rom_table_install`),
  as the firmware will.
- The install is checked: the set of slots it wrote must be exactly
  the 47 of 2.1 (`REPLACED`). A missing or an extra slot fails the
  case with the slot numbers.
- During the compared call, entering any address of the original's
  code on our machine fails the case ("code of the original ran on
  our side", with the addresses). Before, this check existed for the
  initialisation cases only.
- Host build: the host library cannot store its functions in the
  machine's table, so it is given a table of its own, and each slot
  it fills is bound in the machine to a call of that host function
  with the entry's ROM signature (`OURS_IN_TABLE`). A function put
  in a slot must therefore have the ROM's signature and find the
  state by itself, exactly as in firmware; the five state-taking
  bodies cannot be stored directly. With `--xt` our install runs as
  Xtensa code and writes the machine's table itself.
- `--install orig` forces the earlier arrangement although an
  install exists (for telling a fault of the install from a fault
  of a body). `--hybrid` is unchanged: there the original's install
  and table are the arrangement under test.

What still runs code of the original on our machine with an install
present: the **set-up** of cases that begin after an initialisation
(`after_init` and its variants run the original's
`register_chipv7_phy` to bring registers and variables to that
point, on both machines alike), before the compared call starts and
before our install replaces the table. Nothing inside a compared
call. Removing that would need our initialisation as the fixture,
which makes every run-time case depend on it; not done.

Negative control: `CEDAR_INSTALL_LEAK=N` in the environment puts the
original's routine back into slot N after our install. A case that
reaches entry N then fails. `CEDAR_TABLE_LOG=1` prints what the
install wrote.

### 6.3 New rows and cases

- `OURS_IN_TABLE` has rows for all 47 entries; the six new ones
  under the names of 2.3.
- New cases, one per function that can be called alone (name of the
  case, original, ours): `rom18_start_tx_tone`,
  `rom20_bb_bss_bw_40_en`, `rom23_bb_tx_ht20_cen`,
  `rom31_phy_get_noisefloor`, `rom32_check_noise_floor`,
  `rom100_get_rf_gain_qdb` (the original by address, ours
  `cedar_romN_...`); `ant_wifitx_cfg`, `ant_wifirx_cfg`,
  `bb_wdt_get_status`, `phy_enable_low_rate`, `phy_chan_dump_cfg`,
  `phy_chan_filt_set`, `phy_change_channel_nomac` (ours
  `cedar_<link name>` with the state as first parameter); and two
  for link names whose body exists under another name:
  `set_chan_misc` (`chip_v7_set_chan_misc` against
  `cedar_channel_settings`) and `init_param`
  (`register_chipv7_phy_init_param` against `cedar_parse_init_data`,
  after an initialisation, result not compared: 1.4.8).
- `all` leaves out a case whose function `src/` does not have and
  lists the ones left out; asking for such a case by name is an
  error that says which function is missing.
- `analysis/emu/trace_orig.py` accepts the start address of a
  routine (`0x400d0450`) where it took a link name.

### 6.4 State of the harness now

With `src/` as it is (no install, none of the new functions):
`compare.py --seeds 4 all` runs 50 cases (the 48 there were, plus
`set_chan_misc` and `init_param`), all identical, 13 left out as
"not in src/ yet"; `--xt --seeds 2 all` the same 50;
`--hybrid --seeds 1 all` 17 cases, identical.

The new path was exercised with a **scratch** copy of `src/` plus
one scratch file holding an install, the six entries and the seven
functions, written from this specification by the analyst to test
the harness and the text (kept outside the repository, in the
session's scratch directory; the implementer must write theirs from
this file and never see that one): `CEDAR_SRC=<copy> compare.py
--seeds 4 all` 63 cases identical with the "calibrated to the end
... the table installed by ours" line on the full-calibration cases;
`--xt --seeds 2 all` the same; `CEDAR_INSTALL_LEAK=70` fails
`init_full` and `CEDAR_INSTALL_LEAK=37` fails `wakeup`, as they
must; leaving a slot out of the scratch install, or adding one, is
reported by number (section 8).

## 7. Order of work

### 7.1 What the implementer writes

In this order; each step can be checked before the next.

1. **The six table entries** (2.3) in `src/`, under the names of
   2.3. Check: `compare.py --seeds 8 rom18_start_tx_tone` and the
   other five; `--xt` too.
2. **`cedar_rom_table_install`** (2.5) in `src/`, with the five small
   state-supplying functions. Check: `compare.py --seeds 8 all` now
   prints the "installs the table on our side" line and every case
   stays identical; `--xt --seeds 4 all`;
   `CEDAR_INSTALL_LEAK=70 compare.py init_full` fails.
3. **The seven functions of 1.4** in `src/`, under the harness names
   given there. Check: their cases.
4. **The link-name layer** (1.5) in the target directory: the 36
   functions, `g_phyFuns`, the one state, and the standalone
   `cedar_hal_rom_table_install`. The existing ESP32 hardware layer
   (`target/esp32/cedar_hal_esp32.c`) has to be looked through for
   what it takes from the hybrid shim (anything that reads the
   original's variables or calls its functions must go): that
   inventory is the implementer's, the file is outside the analyst's
   side.
5. **The component** (5.2): CMake, fragment, refusals. Check: the
   test application builds with it (role tx, stock; then
   `sdkconfig.cedarmac`), the map shows no member of the original
   `libphy.a`, and `analysis/trial_link.py` is no longer needed.
6. **Placement** (4.4): the two classes on the functions, then
   `analysis/iram_check.py ELF --placed --roots <the always-RAM link
   names>` until the targets of 4.4 hold. This can be done after
   the first boot on a board, except for `bb_wdt_get_status` and
   `bb_wdt_timeout_clear`, which should be in RAM from the first
   image.
7. **Boards** (the maintainer's step): stock Wi-Fi role tx first,
   then the other roles, then CedarMAC; the acceptance runs of
   `tests/idf_radio` as for the hybrid.

Counts: 6 entries, 1 install, 7 functions, 36 link-name definitions
and 1 variable, 1 component.

### 7.2 What stays unspecified and is not needed by a Wi-Fi-only image

From the inventory of `spec/cal_bt_tx.md` 4 (115 functions without a
specification when it was written), after this file (13 functions
specified here: the six entries and the seven of 1.4) and the
calibration files written since:

- **Bluetooth run time** (group C there, 22 functions): tracking,
  forcing, per-channel gain, RX spur. Needed with the Bluetooth
  controller only.
- **Wi-Fi run time nothing in a Wi-Fi-only image imports** (the rest
  of group D): among others the exported routine that calls entry
  32 (0x400d2274, `noise_init`), the channel change variant with
  MAC handling (0x400d66f4), `RFChannelSel`, the watchdog reset
  enable as a link name (`bb_wdt_rst_enable`: its body is specified,
  `spec/runtime.md` 2.3, because the forcing of section 4 there
  uses it), and the setters only `librftest.a` imports.
- **Test, diagnostics and prints** (group E, 20 functions).
- **Small helpers and empty functions** (group F, 15).
- **The variables as an interface**: `librftest.a` imports 29 and
  `libbttestmode.a` 2 by name; with one state structure of ours
  they do not exist as symbols.
- **The link names of the test and Bluetooth libraries**:
  `phy_bt_power_track`, `rx_gain_level`, `set_tx_gain_table_bt`
  (specified, `spec/cal_bt_tx.md` 3, bodies in `src/`, not exported
  by the link-name layer) and the 88 functions `librftest.a`
  imports.
- **The two archive members for the FPGA prototype**: empty in this
  library build.
- **Other chips**: everything here is the classic ESP32.

Not needed means: no trial link asks for the symbol, no importer
exists in the stock Wi-Fi libraries, `esp_phy`, `esp_wifi` or
CedarMAC, and (for code without a link name) it is not reachable
from the 36 link names or from a table slot those reach.

## 8. How this was checked

Tools (all under `analysis/`; run from the repository root; none
touches a board):

| Claim | Command |
|---|---|
| the 22 / 24 / 24 of 1.2 | `analysis/trial_link.py build/radio/tx_stock_orig` (and `cfg_stock_max`, `tx_cedarmac_orig`, any other build directory); needs the build directory of an `idf.py build` |
| importers and members | `analysis/consumers.py BUILD_DIR`; the link map of the build |
| the 36 + 1 | undefined symbols (`nm -u`) of every member of `libpp.a`, `libnet80211.a`, `libcore.a`, `libespnow.a`, `libmesh.a`, `libsmartconfig.a`, `libwapi.a`, `libcoexist.a`, `librtc.a` against `nm --defined-only` of `libphy.a`; `grep` of the names over `components/esp_phy`, `components/esp_wifi` and the CedarMAC checkout |
| behaviour of 1.4 and 2.3 | `analysis/emu/trace_orig.py NAME_OR_0xADDRESS ARGS`; then the comparison cases |
| the install (2.1) | `CEDAR_TABLE_LOG=1 analysis/emu/compare.py --install orig wakeup`; `analysis/rom_table.py` |
| ROM callers (2.4), ROM literals (3.1) | `analysis/rom_callers.py` (`--by-caller`, `--entries 18,20,23,31,32,100`, `--rev 300`) |
| library callers of an entry | `build/ref/esp32/inventory.json`, field `rom_table_calls` (`analysis/inventory.py`) |
| placement classes (4.1, 4.2) | `analysis/placement.py` |
| who leaves RAM (4.3) | `analysis/iram_check.py ELF --skip phy_enter_critical,phy_exit_critical --placed --roots NAMES` |
| the build (5.3) | in `tests/idf_radio`, with the ESP-IDF environment: `idf.py -B build/radio/NAME -D SDKCONFIG=build/radio/NAME/sdkconfig -D ROLE=tx -D EXTRA_COMPONENT_DIRS=<repository>/build/standalone_trial/components [-D CEDAR_SA_STUBS=ON] build` (ESP-IDF builds every component it finds there; nothing has to require it); never flashed |
| harness (6) | the commands of 6.4 |

Regenerating `build/radio/sa_*` needs the trial component, which is
build output and not in git: its three small files are described
completely by 5.2 and the table of 5.3.

Limits of the checks:

- The trial link sees what one application references. Another
  application can reference more of the 36 (1.2 says which API
  brings which); it cannot reference anything outside them without
  linking a library that is out of scope.
- "No caller" for a table entry is a statement about static call
  sites through one pointer plus the runs of 2.4. Code that indexed
  the table with a computed offset would escape it; none was seen in
  the ROM's PHY range or in the original.
- The emulator's register model answers reads by seed; the six
  entries and seven functions contain no branch on hardware state
  except entry 18 (one bit, both values forced), entry 31 and 32
  (the reading's three ranges and the done bit, both ends seen).
- Nothing in this file was run on a chip.

## 9. Open points

1. **Interrupt and flash cache** (4.3.1): whether the stock
   library's Wi-Fi interrupt really can fire while the cache is
   off was not established from sources (the handler's level and how
   `spi_flash` masks it); the requirement to keep the two watchdog
   functions in RAM does not depend on the answer, it is what the
   original does.
2. **RAM budget** with our code in the original's classes: not
   measured (needs the real component).
3. **`get_phy_version_str`**: should a standalone build report the
   original's version string (what our code builds today), or one
   that says cedarphy? `phy_init.c` only logs it. Maintainer's
   decision.
4. **The `bool` enables of entry 17** in the hardware layer (2.3,
   entry 18): harmless today; a one-line change of the prototype
   would make entry 18 exact for values other than 0 and 1.
5. **`register_chipv7_phy_init_param`'s result** (1.4.8): 0 or the
   leftover byte.
6. **Deep sleep and the table** (2.5): that every wake from deep
   sleep goes through `register_chipv7_phy` again is read from
   `phy_init.c` (`s_is_phy_calibrated` is not retained); that the
   ROM re-initialises its data area on such a wake is **Likely**,
   not checked on a chip.
7. **Bluetooth**: the standalone build refuses it (5.2). What a
   build with the controller needs is listed in
   `spec/cal_bt_tx.md` 3.4 and 4, and `librtc.a`'s five imports
   are already bodies in `src/`.
8. **What `target/esp32/cedar_hal_esp32.c` takes from the hybrid
   shim** (7.1 step 4) was not inventoried here.

## 10. Corrections to other specifications

Applied with this file:

- `spec/interface.md`: section 1 said the stock Wi-Fi libraries are
  out of scope and section 2 listed the CedarMAC image's imports
  only; a pointer to section 1 of this file was added, with the
  stock library's additional link names, and the forward reference
  to `spec/rom_table.md` "(to be written)" was removed.
- `spec/rom_table.md`: its open point about ROM callers is answered
  by 2.4 here; the rows of entries 18, 20, 23, 31, 32 and 100 in
  "Meaning of the entries" now point to 2.3 and are **Known** for
  the steps.
- `spec/runtime.md` 6: said that the long-range enable is not an
  entry point of the target firmware and is not specified. It is
  imported by the stock library; specified in 1.4.3 here.
- `spec/cal_bt_tx.md` 4: said that ROM functions calling through
  the six entries of group B "were not searched"; they were (2.4),
  and seven functions of its group D are specified here. Its counts
  ("115 without a specification") were not redone.
- `spec/interface.md` 2.2: `phy_chan_dump_cfg` and
  `phy_chan_filt_set` were marked unspecified.

Not changed, noted only: `README.md` and `analysis/README.md` say
"41 of 47" replaced slots have a function of ours; that stays true
until step 1 of 7.1 is done.
