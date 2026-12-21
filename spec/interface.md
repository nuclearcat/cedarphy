# Interface: what a replacement PHY library must provide

Target: classic ESP32, ESP-IDF v6.1.1, library pinned in
`ref/esp32/libphy.a.sha256`.

This file lists the symbols other code links against, and what the
library in turn needs from the rest of the image. It does not describe
behaviour; each function gets its own spec.

Names here are link names. They come from open sources (ESP-IDF's
`esp_phy` component, CedarMAC) or are imported by another binary that
stays in the image, so a replacement has to use them unchanged.

Method: `analysis/consumers.py <build dir>` on a CedarMAC build
(station, SoftAP, ESP-NOW, monitor; no Bluetooth), and
`analysis/closure.py` for the reachable-code figures.

## 1. Consumers

| Consumer | Source | Role |
|----------|--------|------|
| `esp_phy` component | open, ESP-IDF `components/esp_phy/src` | boot-time init, calibration data storage, enable/disable, antenna config |
| CedarMAC radio layer | open, `main/esp32_radio.c`, `main/radio_phy.c` | channel changes, AGC bracketing, noise floor, TX power tracking, baseband watchdog |
| `librtc.a` | binary, same directory as `libphy.a` | RTC/analogue helpers and BT baseband glue; stays as a binary for now |

Espressif's own Wi-Fi MAC (`libpp.a`, `libnet80211.a`) imports
further symbols. A firmware with it is a target now: the complete
list for a Wi-Fi-only image with either MAC, with importer,
prototype and specification of each name, is `spec/standalone.md` 1
(22 names for the test application with the stock library, 36
functions and one variable at most). The names it adds to the ones
below are `bb_wdt_get_status`, `phy_change_channel_nomac`,
`phy_enable_low_rate`, `ant_wifitx_cfg`, `ant_wifirx_cfg`,
`chip_v7_set_chan_misc` and `register_chipv7_phy_init_param`. The
Bluetooth controller imports more and stays out of scope.

## 2. Symbols to export

25 symbols are imported by the CedarMAC image. Signatures are as declared
by the consumer.

### 2.1 Used by the `esp_phy` component

Declared in `esp_private/phy.h` and `esp_phy_init.h`.

| Symbol | Signature | When called |
|--------|-----------|-------------|
| `register_chipv7_phy` | `int (const esp_phy_init_data_t *init_data, esp_phy_calibration_data_t *cal_data, esp_phy_calibration_mode_t cal_mode)` | first PHY enable after boot |
| `phy_wakeup_init` | `void (void)` | later PHY enables (after modem sleep) |
| `phy_close_rf` | `void (void)` | PHY disable |
| `phy_init_param_set` | `void (uint8_t param)` | before init |
| `phy_wifi_enable_set` | `void (uint8_t enable)` | when Wi-Fi takes or releases the PHY (called by CedarMAC) |
| `phy_get_rf_cal_version` | `uint32_t (void)` | calibration data load/store |
| `get_phy_version_str` | `char * (void)` | boot log |
| `ant_dft_cfg` | `void (bool default_ant)` | antenna configuration |
| `ant_tx_cfg` | `void (uint8_t ant0)` | antenna configuration |
| `ant_rx_cfg` | `void (bool auto_en, uint8_t ant0, uint8_t ant1)` | antenna configuration |

Data that crosses this boundary:

- `esp_phy_init_data_t`: 128 opaque bytes of board parameters.
- `esp_phy_calibration_data_t`: 4 bytes version, 6 bytes MAC address,
  1894 opaque bytes of calibration results. Written by the library after
  calibration, read back on later boots.
- `esp_phy_calibration_mode_t`: partial (0), none (1), full (2).

The layout inside the opaque parts is defined by the library and is
specified separately (`spec/init_data.md`, `spec/cal_data.md`).

**Meaning (not normative).**

- `register_chipv7_phy`: the one-time bring-up: copy the board
  parameters, install the ROM table replacements, initialise the
  analogue and baseband registers, then calibrate or restore
  calibration according to the mode (**Likely**). "chipv7" is
  **Guess** the vendor's internal generation name of the ESP32 radio.
  The return value reports whether the stored calibration data passed
  the library's check: `phy_init.c` compares it with
  `ESP_CAL_DATA_CHECK_FAIL` and, on that value, stores the block the
  library has just filled; it does not call again, because the library
  has already fallen back to a full calibration by itself (**Known**,
  `spec/cal_data.md` 6).
- `phy_wakeup_init`: re-initialise registers that lost their contents
  while the modem was powered down, from the saved calibration block,
  without calibrating (**Likely**).
- `phy_close_rf`: stop the AGC, power the RF down (**Likely**).
- `phy_init_param_set`: an option byte consulted during init
  (**Guess**).
- `phy_wifi_enable_set`: tells the receiver front end whether Wi-Fi is
  in use; it sets or clears bits 7:6 of 0x3ff5c080 (**Likely**).
- `phy_get_rf_cal_version`: a format/version number that the
  `esp_phy` component compares with the one in stored calibration
  data to decide whether the data can be reused (**Known** from
  `phy_init.c`).
- `ant_dft_cfg`, `ant_tx_cfg`, `ant_rx_cfg`: antenna diversity:
  default antenna, TX antenna, RX antenna or automatic selection
  between two (**Known** from the `esp_phy` API that calls them).
- Calibration modes (**Known**, `esp_phy_init.h`): partial after a
  power-on reset, none after deep sleep, full "once".
- The 1894 opaque bytes are **Likely** the saved calibration block of
  `spec/state.md` (196 bytes), the RX DC tables, and the 85 frequency
  memory records of 12 bytes (1020 bytes), plus other tables.

### 2.2 Used by CedarMAC

Declared in CedarMAC's `main/esp32_radio.c`.

| Symbol | Signature | When called |
|--------|-----------|-------------|
| `chip_v7_set_chan_nomac` | `void (uint8_t center, uint8_t side)` | every channel change |
| `disable_wifi_agc` | `void (void)` | before restarting the MAC on a channel change |
| `enable_wifi_agc` | `void (void)` | after it |
| `phy_disable_low_rate` | `void (void)` | radio setup |
| `noise_check_loop` | `void (int unused, int update)` | periodically while associated |
| `read_hw_noisefloor` | `int (void)` | after a noise check |
| `tx_pwctrl_background` | `void (int apply, int print)` | every few TX completions |
| `bb_wdt_int_enable` | `void (uint8_t enable)` | radio setup and teardown |
| `bb_wdt_timeout_clear` | `void (void)` | baseband watchdog interrupt |

Five more are called by CedarMAC sources and are not among the 25 of
the image examined (found by searching the sources,
`spec/cal_bt_tx.md` 3.4). The first three are declared in CedarMAC's
`main/radio_phy.c` and specified in `spec/runtime.md` 9 and 10; the
last two are declared in `components/cedarmac/csi.c`, which is built
in the CSI role only, and are specified in `spec/standalone.md`
1.4.4 and 1.4.5.

| Symbol | Signature | When called |
|--------|-----------|-------------|
| `phy_set_most_tpw` | `void (int8_t power)` | TX power ceiling set |
| `phy_get_most_tpw` | `int8_t (void)` | TX power ceiling query |
| `set_rx_sense` | `void (int dbm)` | receiver sensitivity set |
| `phy_chan_dump_cfg` | `void (int manual, int shift, int legacy, int ht, int stbc)` | CSI capture set-up |
| `phy_chan_filt_set` | `void (int filter, int merge)` | CSI capture set-up |

**Meaning (not normative).**

- `chip_v7_set_chan_nomac(center, side)`: `center` is the channel to
  tune to (for 40 MHz the centre channel) and `side` the bandwidth
  configuration 0..3 (**Known** from `spec/channel_change.md`).
- `disable_wifi_agc`, `enable_wifi_agc`: receiver gating around
  anything that disturbs the radio (**Likely**).
- `phy_disable_low_rate`: turns off the receiver and rate-table
  support for the vendor's long-range mode; it clears bits in
  0x3ff5c860 and 0x3ff5c87c and rewrites the per-rate slot table
  (**Likely**).
- `noise_check_loop(enable, update)`: one step of noise floor
  tracking: read the hardware's measurement, accept it only inside a
  plausible window (about -100.75..-85.25 dBm), smooth it into the
  previous estimate (asymmetrically: slowly upwards, quickly downwards,
  `spec/runtime.md` 1.2), and with `update` set write the result back
  as the receiver's noise floor when it moved by more than 1 dB
  (**Likely**). The first argument is not used by this library version
  (**Likely**).
- `read_hw_noisefloor`: returns the 10-bit field 0x3ff5c018 [14:5]
  minus 1024, which for the negative values that occur is its
  two's-complement reading: the noise floor in force in 0.25 dBm
  (**Likely**).
- `tx_pwctrl_background(apply, print)`: closed-loop TX power
  tracking: when a power detector sample of a recently sent frame is
  available, compare it with the target of that frame's rate class
  and nudge the gains; then run the synthesiser capacitor tracking.
  The first argument enables applying the correction; the second
  switches on a diagnostic print (and one extra register read), see
  `spec/tx_tracking.md` (CedarMAC passes 0).
- `bb_wdt_int_enable`, `bb_wdt_timeout_clear`: the baseband has a
  watchdog that raises an interrupt when its receive state machine
  hangs; these enable the interrupt and acknowledge it (0x3ff5d040
  bit 29) (**Likely**).

### 2.3 Imported by `librtc.a`

| Symbol | Kind | Note |
|--------|------|------|
| `g_phyFuns` | data, pointer | pointer to the ROM function table (section 4) |
| `phy_dis_hw_set_freq` | function | BT baseband glue |
| `phy_en_hw_set_freq` | function | BT baseband glue |
| `phy_force_wifi_chan` | function | BT baseband glue |
| `phy_unforce_wifi_chan` | function | BT baseband glue |
| `phy_get_fetx_delay` | function | BT baseband glue |

The importing object is linked into the Wi-Fi-only image but these calls
belong to Bluetooth paths. Signatures to be specified when needed; until
then the symbols must exist for the link to succeed.

**Meaning (not normative).** All **Likely**.

- `g_phyFuns`: `librtc.a` reaches the internal I2C accessors through
  the ROM table, for its own analogue blocks (clock PLLs). (**Likely**)
- `phy_dis_hw_set_freq`, `phy_en_hw_set_freq`: pause and resume the
  hardware channel sequencer (`spec/channel_change.md` 6) around I2C
  traffic on the shared bus masters. (**Likely**)
- `phy_force_wifi_chan`, `phy_unforce_wifi_chan`: pin the radio to
  the Wi-Fi channel while Bluetooth is not allowed to hop, and
  release it. (**Likely**)
- `phy_get_fetx_delay`: the front-end TX delay (0 or 40) that
  Bluetooth timing must allow for (`spec/bandwidth.md` 4). (**Likely**)

### 2.4 Imported only by the Bluetooth controller or the test libraries

Not needed by a Wi-Fi-only image; listed for an image with the
Bluetooth controller or the RF test library (`spec/cal_bt_tx.md` 3
has the specifications and 3.4 the search for importers). Signatures
are from the original's debug information; no open header declares
these functions for the ESP32.

| Symbol | Signature | Imported by |
|--------|-----------|-------------|
| `phy_bt_power_track` | `void (bool enable)` | `libbtdm_app.a`, `libbttestmode.a`, `librftest.a` |
| `rx_gain_level` | `void (bool level)` | `librftest.a` |
| `set_tx_gain_table_bt` | `void (void)` | `libbttestmode.a`, `librftest.a` |

`librftest.a` also imports 29 variables of the library as data
symbols and `libbttestmode.a` two, so for those libraries the layout
of `spec/state.md` is an interface too.

## 3. What the library imports

From the firmware:

| Symbol | Provider |
|--------|----------|
| `phy_enter_critical`, `phy_exit_critical` | `esp_phy` component |
| `phy_printf` | `esp_phy` component |
| `esp_dport_access_reg_read` | ESP-IDF SoC support (register read safe against the dual-core DPORT erratum) |
| `rtc_get_xtal` | ESP-IDF `esp_hw_support` (RTC clock code) |
| `temprature_sens_read` | `librtc.a` |
| `set_xpd_sar` | `esp_phy` component (`phy_override.c`); the library carries a weak default that the component's version replaces |
| `__divsf3` | compiler runtime |

From ROM (addresses in `esp_rom/esp32/ld/`): `phy_get_romfuncs`,
`ets_delay_us`, `memcpy`, `sprintf`, `__divdf3`, `__divdi3`,
`__floatunsidf`, `__truncdfsf2`.

**Meaning (not normative).**

- `phy_enter_critical`, `phy_exit_critical`: interrupt lock around
  multi-step register sequences (**Known** from `esp_phy`).
- `esp_dport_access_reg_read`: on dual-core ESP32 revisions a read of
  certain peripheral registers can return wrong data when the other
  core accesses the bus at the same moment; this function reads
  safely (**Known**, ESP-IDF documents the erratum).
- `rtc_get_xtal`: crystal frequency in MHz (**Known**).
- `temprature_sens_read`: the on-chip temperature sensor, used as the
  reference for temperature compensation of TX power (**Likely**).
- `set_xpd_sar`: power control of the SAR ADC, shared with the ADC
  driver, which is why `esp_phy` overrides it to keep reference
  counts (**Known** from `phy_override.c`).
- `__divsf3`, `__divdf3`, `__floatunsidf`, `__truncdfsf2`: floating
  point, used only by the synthesiser divider calculation
  (**Likely**). `__divdi3`: 64-bit division in calibration arithmetic
  (**Guess**).

## 4. The ROM function table

Most ROM PHY code is reached through a table of function pointers that
ROM returns from `phy_get_romfuncs`.

- The table has 106 entries (424 bytes).
- At init the library stores the table address in `g_phyFuns` and
  overwrites 47 entries with its own functions. Two pairs of entries get
  the same function, so there are 45 distinct replacements.
- Afterwards both the library and ROM code call through the table, so a
  replaced entry also changes the behaviour of ROM functions that use it.
- `librtc.a` calls through the same table via `g_phyFuns`.

A replacement library therefore has three choices per entry: leave the
ROM function, install its own, or (for entries only it calls) bypass the
table. Which entries are replaced, by index, with each entry's signature
and the public ROM symbol behind it: `spec/rom_table.md`. The install
itself, entry by entry with the function of ours for each:
`spec/standalone.md` 2.

**Meaning (not normative).** What each entry does:
`spec/rom_table.md`, "Meaning of the entries". 106 entries of 4 bytes
are the 424 bytes (**Known** arithmetic). Two entries (72 and 96) are
empty.

## 5. How much code stands behind the interface

Reachable code in the original, following calls from the given entry
points (the library has 287 functions, 53 KB):

| Entry points | Functions | Code bytes |
|--------------|----------:|-----------:|
| `register_chipv7_phy` alone | 151 | 36417 |
| `chip_v7_set_chan_nomac` alone | 44 | 8878 |
| noise floor and TX power tracking (3 symbols) | 23 | 4498 |
| section 2.1 plus channel change and AGC | 162 | 37081 |
| all of sections 2.1 and 2.2 | 173 | 39135 |
| all 25 symbols | 177 | 39664 |

Boot-time initialisation with calibration is about nine tenths of the
work. Everything a MAC needs afterwards is small by comparison, and the
difference between "send one frame" and "run a station" is about ten
functions. This is what drives the milestone order in the roadmap.

The reachable set touches nine internal-I2C blocks and about 160
distinct peripheral register addresses.
