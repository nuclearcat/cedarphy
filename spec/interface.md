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

Espressif's own Wi-Fi MAC (`libpp.a`, `libnet80211.a`) and the
Bluetooth controller import further symbols. They are out of scope until
a firmware that uses them is a target.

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
specified separately (`spec/init_data.md`, `spec/cal_data.md`, to be
written).

### 2.2 Used by CedarMAC

Declared in CedarMAC's `main/esp32_radio.c`.

| Symbol | Signature | When called |
|--------|-----------|-------------|
| `chip_v7_set_chan_nomac` | `void (uint8_t center, uint8_t side)` | every channel change |
| `disable_wifi_agc` | `void (void)` | before restarting the MAC on a channel change |
| `enable_wifi_agc` | `void (void)` | after it |
| `phy_disable_low_rate` | `void (void)` | radio setup |
| `noise_check_loop` | `void (int enable, int update)` | periodically while associated |
| `read_hw_noisefloor` | `int (void)` | after a noise check |
| `tx_pwctrl_background` | `void (int enable, int update)` | every few TX completions |
| `bb_wdt_int_enable` | `void (uint8_t enable)` | radio setup and teardown |
| `bb_wdt_timeout_clear` | `void (void)` | baseband watchdog interrupt |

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
and the public ROM symbol behind it: `spec/rom_table.md` (to be written).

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
