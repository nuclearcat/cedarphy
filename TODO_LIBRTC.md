# TODO: Integrate `librtc.a` Replacement into `cedarphy`

This document captures the full survey, clean-room M1 specification, IRAM/CMake/linker design, and emulator integration plan for absorbing Espressif's classic-ESP32 `librtc.a` into `cedarphy`.

> **Clean-room notice.** Every statement below follows `cedarphy`'s clean-room rules (`README.md`). Only public/inter-binary symbol names, ROM linker-script names, public SoC register definitions, anonymous reference-ELF addresses, and behavioural specifications appear here. Zero private internal names, disassembly, or decompiler output from `librtc.a` are included.

A working, verified prototype of RTC-M1 already exists in the sibling repo `../cedarrtc/` (commit `c7d744c`, dual `MIT OR Apache-2.0`, 200/200 emulator seed equivalence, passing hybrid, standalone, and combined CedarMAC + `cedarphy` + standalone `cedarrtc` ESP-IDF v6.1.1 builds).

---

## 1. Why `librtc.a` Belongs in `cedarphy`

1. **Same ESP-IDF component and directory**: `librtc.a` exists **only** for the original `esp32` target, lives in `components/esp_phy/lib/esp32/librtc.a` beside `libphy.a`, and is linked by the same `components/esp_phy/CMakeLists.txt`. On newer Espressif chips its only non-dead subsystem (`bt_bb_init_cmplx*`) became `libbtbb.a` in that same directory.
2. **Tight mutual coupling with `libphy.a`**:
   - `libphy.a`'s only call into `librtc.a` is `temprature_sens_read`.
   - `coex_bt_high_prio` directly updates PHY/baseband registers (`0x3ff5c080` `AGC_D`, `0x3ff5d040` `WDI`) and MAC coexistence timing (`0x60033d38`, the same `3200` constant written by `cedarphy` init).
   - RTC-M2 imports 5 `libphy.a` functions (`phy_dis_hw_set_freq`, `phy_en_hw_set_freq`, `phy_force_wifi_chan`, `phy_unforce_wifi_chan`, `phy_get_fetx_delay`) — all 5 are **already implemented** in `cedarphy` M1/M2.
3. **Tiny live surface & zero duplicated tooling**:
   - RTC-M1 (all Wi-Fi-only firmwares, including CedarMAC) is **2 stateless functions** (507 bytes in archive, 427 bytes linked).
   - RTC-M1 + RTC-M2 (all Wi-Fi + Bluetooth + Coexistence firmwares) is **9 functions** (2,044 bytes).
   - `cedarphy/analysis/cedar/env.py` already parameterizes `blob(target, lib="libphy.a")` and `check_pin(target, lib="libphy.a")`.
4. **Clean two-repo user story**: **CedarMAC** replaces `esp_wifi/lib`, and **`cedarphy`** replaces `esp_phy/lib` (`libphy.a` + `librtc.a`) with a single `EXTRA_COMPONENT_DIRS` entry.

---

## 2. Reference Blob & Archive Anatomy

- **Source**: ESP-IDF v6.1.1, `components/esp_phy/lib/esp32/librtc.a`
- **Pin (`ref/esp32/librtc.a.sha256`)**:
  ```
  e3411aeeb48d1da8acd304808290196baa0d6a2397db1a0c7741abee85dade61  librtc.a
  ```
- **Reference ELF placement** (used for all `Observed at` addresses below):
  - `iram`: `0x40080000` (length `0x18000`)
  - `stub`: `0x40098000` (length `0x08000`) — external function placeholders
  - `irom`: `0x400d0000` (length `0x100000`)
  - `dram`: `0x3ffb0000` (length `0x20000`)
  - External data pointer `g_phyFuns`: `0x3ffc8000`
  - `drom`: `0x3f400000` (length `0x100000`)

| Target | Arch | Objects | `.text` (bytes) | Function bodies (bytes) | `.data` (bytes) | `.bss` (bytes) | `.rodata` (bytes) | Functions | External undef | From ROM ld | Overlapping ROM ld | DWARF |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| esp32 | Xtensa | 7 (1 empty) | 23200 | 17923 | 4 | 36 (33 + 3 pad) | 216 | 80 (all global) | 17 | 2 | 0 | **yes** |

- All 80 functions are global (0 file-local) and compiled with `-ffunction-sections`.
- `components/esp_phy/linker.lf` maps the entire `librtc.a` archive to `noflash_text` (IRAM).

---

## 3. Complete Consumer & Link Interface Survey

Scanned across all 36 ESP32 `.a` archives in ESP-IDF v6.1.1 plus open sources and CedarMAC (`../esp32-wifi-test`): **26** symbols are imported externally; the other **54** functions are unreferenced legacy pre-IDF members.

### 3.1 Consumers

| Consumer | Kind | Role |
| --- | --- | --- |
| `esp_phy` component | open, `components/esp_phy/src/phy_init.c` | calls `coex_bt_high_prio()` during ESP32 PHY enable |
| CedarMAC radio layer | open, `components/cedarmac/esp32_radio.c` | calls `coex_bt_high_prio()` during Wi-Fi radio bring-up |
| `libphy.a` | binary, `esp_phy/lib/esp32/` | calls `temprature_sens_read()` |
| `libnet80211.a` | binary, `esp_wifi/lib/esp32/` | calls `coex_bt_high_prio()` |
| `libcoexist.a` | binary, `esp_coex/lib/esp32/` | calls `force_wifi_mode`, `unforce_wifi_mode` |
| `libbtdm_app.a` | binary, `bt/controller/lib_esp32/esp32/` | calls `bt_bb_init_cmplx`, `bt_bb_init_cmplx_reg` |
| `librftest.a` (optional) | binary, `esp_phy/lib/esp32/` | cert/test mode only (`CONFIG_ESP_PHY_ENABLE_CERT_TEST`) |
| `libbttestmode.a` (optional) | binary, `esp_phy/lib/esp32/` | BT test mode only (`CONFIG_ESP_PHY_ENABLE_CERT_TEST`) |

### 3.2 Exported Symbols by Milestone

#### RTC-M1: Wi-Fi-only (2 symbols)

| Symbol | C signature | ABI parameter / return widths | Consumers | Reference ELF range (size) |
| --- | --- | --- | --- | --- |
| `coex_bt_high_prio` | `void coex_bt_high_prio(void)` | no args; `void` (`a2` left unspecified, observed `0x7fffffff`) | `esp_phy`, CedarMAC, `libnet80211.a`, `librftest.a`, `libbttestmode.a` | `0x400d0b70`–`0x400d0c9c` (301 B) |
| `temprature_sens_read` | `uint8_t temprature_sens_read(void)` | no args; unsigned 8-bit **zero-extended** to 32 bits in `a2` (`0..255`) | `libphy.a`, `librftest.a` | `0x400d1364`–`0x400d1431` (206 B) |

Note: `temprature_sens_read` omits the second `e` in the binary ABI and must retain that exact link name.

#### RTC-M2: Bluetooth & Coexistence (4 symbols)

| Symbol | C signature | Consumers | Reference ELF range (size) |
| --- | --- | --- | --- |
| `bt_bb_init_cmplx` | `void (void)` | `libbtdm_app.a`, `libbttestmode.a` | `0x400d05dc`–`0x400d06fd` (290 B) |
| `bt_bb_init_cmplx_reg` | `void (void)` | `libbtdm_app.a`, `librftest.a` | `0x400d071c`–`0x400d075e` (67 B) |
| `force_wifi_mode` | `void (uint32_t)` | `libcoexist.a`, `librftest.a`, `libbttestmode.a` | `0x400d0990`–`0x400d0a39` (170 B) |
| `unforce_wifi_mode` | `void (void)` | `libcoexist.a`, `libbttestmode.a` | `0x400d0a74`–`0x400d0afd` (138 B) |

#### RTC-M3: RF/BT Certification Test Helpers (20 symbols)

Only linked when `CONFIG_ESP_PHY_ENABLE_CERT_TEST` is enabled.

| Symbol | C signature | Consumers | Reference ELF range (size) |
| --- | --- | --- | --- |
| `BT_init_rx_filters` | `void (uint16_t)` | `libbttestmode.a` | `0x400d0278`–`0x400d04cb` (596 B) |
| `BT_tx_8m_enable` | `void (unsigned int)` | `libbttestmode.a` | `0x400d0028`–`0x400d00a5` (126 B) |
| `BT_tx_if_init` | `void (unsigned int, unsigned int, unsigned int, unsigned int)` | `libbttestmode.a` | `0x400d00d0`–`0x400d0165` (150 B) |
| `force_bt_mode` | `void (void)` | `librftest.a`, `libbttestmode.a` | `0x400d0874`–`0x400d0951` (222 B) |
| `adc1_read` | `uint16_t (uint8_t, uint8_t)` | `librftest.a` | `0x400d24d0`–`0x400d24ef` (32 B) |
| `adc2_read` | `uint16_t (uint8_t, uint8_t)` | `librftest.a` | `0x400d25e8`–`0x400d2607` (32 B) |
| `dac_out` | `void (uint8_t, uint8_t, uint16_t, uint16_t, uint16_t)` | `librftest.a` | `0x400d14ec`–`0x400d174f` (612 B) |
| `pm_check_mac_idle` | `bool (void)` | `librftest.a` | `0x400d5a80`–`0x400d5a86` (7 B) |
| `pm_goto_sleep` | `uint8_t (uint32_t)` | `librftest.a` | `0x400d0dfc`–`0x400d0e5b` (96 B) |
| `pm_mac_deinit` | `void (void)` | `librftest.a` | `0x400d0ef0`–`0x400d0efa` (11 B) |
| `pm_mac_init` | `void (void)` | `librftest.a` | `0x400d0f30`–`0x400d0f4a` (27 B) |
| `pm_set_sleep_cycles` | `void (uint32_t)` | `librftest.a` | `0x400d0d70`–`0x400d0d9e` (47 B) |
| `pm_wakeup_opt` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d0d24`–`0x400d0d4f` (44 B) |
| `rtc_pads_funsel` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d2f30`–`0x400d3233` (772 B) |
| `rtc_pads_muxsel` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d2b90`–`0x400d2e9b` (780 B) |
| `rtc_pads_pd` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d4220`–`0x400d4423` (516 B) |
| `rtc_pads_pu` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d3fb8`–`0x400d41bb` (516 B) |
| `rtc_pads_slpie` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d38c0`–`0x400d3bbf` (768 B) |
| `rtc_pads_slpoe` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d3630`–`0x400d382f` (512 B) |
| `rtc_pads_slpsel` | `void (uint32_t, uint32_t)` | `librftest.a` | `0x400d32c8`–`0x400d35cb` (772 B) |

#### RTC-M4: Unreferenced Legacy Functions (54 functions)

Out of scope; unused by ESP-IDF v6.1.1.

### 3.3 Imported Symbols (17 total)

From ROM linker scripts (2):

| Symbol | ROM address | Used by |
| --- | --- | --- |
| `ets_delay_us` | `0x40008534` | M1 (`temprature_sens_read`), M2, M3, M4 |
| `uart_div_modify` | `0x400090cc` | M4 only |

From firmware (15: 1 data pointer, 14 functions):

| Symbol | Kind | Provider | Used by |
| --- | --- | --- | --- |
| `esp_dport_access_reg_read` | function | ESP-IDF SoC support | M1, M2, M3, M4 |
| `g_phyFuns` | data pointer | `libphy.a` / `cedarphy` | M4 only |
| `phy_close_rf` | function | `libphy.a` / `cedarphy` | M4 only |
| `phy_dis_hw_set_freq` | function | `libphy.a` / `cedarphy` | M2 (already in `cedarphy` M1) |
| `phy_en_hw_set_freq` | function | `libphy.a` / `cedarphy` | M2 (already in `cedarphy` M1) |
| `phy_force_wifi_chan` | function | `libphy.a` / `cedarphy` | M2 (already in `cedarphy` M2) |
| `phy_get_fetx_delay` | function | `libphy.a` / `cedarphy` | M2/M3 (already in `cedarphy` M2) |
| `phy_unforce_wifi_chan` | function | `libphy.a` / `cedarphy` | M2 (already in `cedarphy` M2) |
| `rtc_printf` | function | `esp_phy` (`lib_printf.c`) | M4 only |
| `rtc_dbias_cfg` | function | vanished legacy external | M4 only |
| `rtc_init_clk` | function | vanished legacy external | M4 only |
| `rtc_sleep_set_wakeup_time` | function | vanished legacy external | M3 (`pm_set_sleep_cycles`) |
| `rtc_slowck_cali` | function | vanished legacy external | M4 only |
| `rtc_slp_prep` | function | vanished legacy external | M4 only |
| `rtc_time_get` | function | vanished legacy external | M3 (`pm_set_sleep_cycles`) |

### 3.4 `g_phyFuns` ROM-Table Usage

Slot indices match `spec/rom_table.md`:

- Slot 41 (`0xa4`, `rom_i2c_readReg_Mask`): 2 M4 functions (`0x400d0ca4`, `0x400d0cc8`)
- Slot 42 (`0xa8`, `rom_i2c_writeReg_Mask`): 2 M4 functions (`0x400d17c4`, `0x400d1938`)

RTC-M1, RTC-M2, and RTC-M3 make **zero** calls through `g_phyFuns` and **zero** internal-I2C accesses.

### 3.5 Reachable-Code Closure

| Entry-point set | Functions | Function-body bytes | MMIO literals | ROM-table slots | Outside calls |
| --- | ---: | ---: | ---: | --- | --- |
| RTC-M1 (2 symbols) | 2 | 507 | 10 | 0 | `esp_dport_access_reg_read`, `ets_delay_us` |
| RTC-M1 + M2 (6 symbols) | 9 | 2,044 | 35 | 0 | M1 + 5 `phy_*` helpers |
| RTC-M1 + M2 + M3 (26 symbols) | 32 | 9,803 | 69 | 0 | M1+M2 + `rtc_sleep_set_wakeup_time`, `rtc_time_get` |
| Full archive | 80 | 17,923 | 121 | 2 (41, 42) | 16 functions + `g_phyFuns` |

Zero unresolved indirect calls across the entire 80-function archive.

---

## 4. Static State Survey (`.data` and `.bss`)

Both RTC-M1 functions are **completely stateless** (zero `.data`, `.bss`, or `.rodata` reads/writes; no hybrid state shim is needed for RTC-M1).

For future RTC-M2/M3 reference, all 11 static variables in `librtc.a` are global (0 file-local):

| Address | Section | Size (bytes) | Type / width | Binding | Initial value | Touched by RTC-M1 |
| --- | --- | ---: | --- | --- | --- | :---: |
| `0x3ffb0000` | `.data` | 4 | `uint32_t` | global | `0xffffffff` | no |
| `0x3ffb0004` | `.bss` | 4 | `uint32_t` | global | 0 | no |
| `0x3ffb0008` | `.bss` | 4 | `uint32_t` | global | 0 | no |
| `0x3ffb000c` | `.bss` | 1 | `uint8_t` | global | 0 | no |
| `0x3ffb000d` | `.bss` | 1 | `uint8_t` | global | 0 | no |
| `0x3ffb000e` | `.bss` | 1 | `uint8_t` | global | 0 | no |
| `0x3ffb000f` | `.bss` | 1 | `bool` (1 byte) | global | 0 | no |
| `0x3ffb0010` | `.bss` | 1 | `uint8_t` | global | 0 | no |
| `0x3ffb0014` | `.bss` | 4 | `uint32_t` | global | 0 | no |
| `0x3ffb0018` | `.bss` | 4 | `uint32_t` | global | 0 | no |
| `0x3ffb001c` | `.bss` | 12 | struct (3 × `uint32_t`) | global | 0 | no |

The 3 bytes at `0x3ffb0011`–`0x3ffb0013` are alignment padding before `0x3ffb0014`. `.rodata` (216 bytes) holds constants and two jump tables (40 B at `0x3f400090`, 32 B at `0x3f4000b8`) belonging to non-M1 code.

---

## 5. Normative RTC-M1 Specification (Trace-Verified 200/200 Seeds)

### Conventions

- Every register read uses `esp_dport_access_reg_read(addr)` — **including** `0x6000xxxx` / `0x6003xxxx` APB-aliased addresses. Neither function uses a plain volatile load.
- Every register write is a plain 32-bit volatile store (with `memw` barrier).
- Every numbered RMW step is a **separate** read followed by a **separate**, **unconditional** write (never coalesce consecutive steps on the same register; never skip writes when unchanged).
- Delays call ROM `ets_delay_us(us)`.
- Zero branches, zero loops, zero polling, no `FORCED_BITS` required in the emulator.

### Register & Alias Glossary

| Address (as accessed) | Alias | Public name (if any) | Bits used | Meaning & confidence |
| --- | --- | --- | --- | --- |
| `0x3ff48844` | `0x60008844` | `SENS_SAR_SLAVE_ADDR3_REG` | `[29:22]` (`SENS_TSENS_OUT`) | Read-only raw 8-bit unsigned temperature code. Bit 30 (`SENS_TSENS_RDY_OUT`) is not polled. **Known** (`sens_reg.h`). |
| `0x3ff4884c` | `0x6000884c` | `SENS_SAR_TSENS_CTRL_REG` | `[23:16]` (`SENS_TSENS_CLK_DIV`), bit 24 (`SENS_TSENS_POWER_UP`), bit 25 (`SENS_TSENS_POWER_UP_FORCE`), bit 26 (`SENS_TSENS_DUMP_OUT`) | Clock divider (set to 2 and left there), software power/dump control. **Known** (`sens_reg.h`). |
| `0x3ff5c080` | `0x6001c080` | `AGC_D` (`cedarphy` label) | `[7:6]` | Wi-Fi receiver enable/mode bits; cleared to match `phy_wifi_enable_set(1)`. **Likely**. |
| `0x3ff5d040` | `0x6001d040` | `WDI` (`cedarphy` label) | bit 31 | Baseband watchdog / top-level control bit (`cedarphy` init sets it; `coex_bt_high_prio` clears it). **Likely**. |
| `0x600041c4` | `0x3ff441c4` | `GPIO_FUNC37_IN_SEL_CFG_REG` | bit 6 (`GPIO_FUNC37_IN_INV_SEL`) | Inverts GPIO matrix input signal 37 (`GPIO_BT_ACTIVE_IDX`). **Known** (`gpio_reg.h`, `gpio_sig_map.h`). |
| `0x600310d0` | `0x3ff710d0` | none | `[7:4]`, bit 0 | Coexistence arbitration word 1 (paired with `0x60031300`). **Likely**. |
| `0x60031300` | `0x3ff71300` | none | `[7:4]`, bit 0 | Coexistence arbitration word 2 (paired with `0x600310d0`). **Likely**. |
| `0x60033d30` | `0x3ff73d30` | none | bit 0, `[27:24]`, `[23:20]` | MAC coexistence control register (bit 0 = 1, `[27:24]` = 1, `[23:20]` = 4). **Guess**. |
| `0x60033d38` | `0x3ff73d38` | none | `[31:16]`, `[15:0]` | MAC coexistence parameter pair: `0x0c80` (3200, matches `cedarphy` init) / `0x000a` (10). **Likely** (value match), **Guess** (unit). |
| `0x60033d40` | `0x3ff73d40` | none | `[5:3]` | MAC coexistence mode/priority select (written to `2`). **Guess**. |

### 5.1 `void coex_bt_high_prio(void)`

Observed at `0x400d0b70`–`0x400d0c9c` (301 bytes). 13 separate RMWs (26 MMIO accesses):

| Step | Address | Operation | Clear mask (AND) | Set value (OR) |
| ---: | --- | --- | --- | --- |
| 1 | `0x3ff5c080` | `[7:6] <- 0` | `0xffffff3f` | `0x00000000` |
| 2 | `0x600310d0` | `[7:4] <- 0` | `0xffffff0f` | `0x00000000` |
| 3 | `0x60031300` | `[7:4] <- 0` | `0xffffff0f` | `0x00000000` |
| 4 | `0x60033d30` | `bit 0 <- 1` | `0xffffffff` | `0x00000001` |
| 5 | `0x60033d30` | `[27:24] <- 1` | `0xf0ffffff` | `0x01000000` |
| 6 | `0x60033d30` | `[23:20] <- 4` | `0xff0fffff` | `0x00400000` |
| 7 | `0x60033d38` | `[31:16] <- 0x0c80` | `0x0000ffff` | `0x0c800000` |
| 8 | `0x60033d38` | `[15:0] <- 0x000a` | `0xffff0000` | `0x0000000a` |
| 9 | `0x60033d40` | `[5:3] <- 2` | `0xffffffc7` | `0x00000010` |
| 10 | `0x600041c4` | `bit 6 <- 1` | `0xffffffff` | `0x00000040` |
| 11 | `0x600310d0` | `bit 0 <- 1` | `0xffffffff` | `0x00000001` |
| 12 | `0x60031300` | `bit 0 <- 1` | `0xffffffff` | `0x00000001` |
| 13 | `0x3ff5d040` | `bit 31 <- 0` | `0x7fffffff` | `0x00000000` |

Oddities preserved: `esp_dport_access_reg_read` even on `0x6000xxxx`/`0x6003xxxx`; steps 4–6 and 7–8 not merged; steps 4, 10, 11, 12 write back unconditionally even if already set.

### 5.2 `uint8_t temprature_sens_read(void)`

Observed at `0x400d1364`–`0x400d1431` (206 bytes). 17 register accesses + 2 delays = 19 trace entries:

1. `0x3ff4884c`: RMW `[23:16] <- 2` (`(v & 0xff00ffffu) | 0x00020000u`).
2. `0x3ff4884c`: RMW `bit 25 <- 1` (`v | 0x02000000u`).
3. `0x3ff4884c`: RMW `bit 24 <- 0` (`v & 0xfeffffffu`).
4. `0x3ff4884c`: RMW `bit 24 <- 1` (`v | 0x01000000u`).
5. `ets_delay_us(100)`.
6. `0x3ff4884c`: RMW `bit 26 <- 1` (`v | 0x04000000u`).
7. `ets_delay_us(2)`.
8. `raw = reg_read(0x3ff48844)`.
9. `0x3ff4884c`: RMW `bit 26 <- 0` (`v & 0xfbffffffu`).
10. `0x3ff4884c`: RMW `bit 24 <- 0` (`v & 0xfeffffffu`).
11. `0x3ff4884c`: RMW `bit 25 <- 0` (`v & 0xfdffffffu`).
12. Return `(uint8_t)((raw & 0x3fc00000u) >> 22)` (**zero-extended** to 32 bits in `a2`).

Oddities preserved: misspelled link name; `SENS_TSENS_RDY_OUT` not polled; `SENS_TSENS_CLK_DIV` left at `2` (hw default `6`); bit 24 pulsed low→high with no delay; all 8 RMWs separate and unconditional; `0x3ff48844` read before clearing bits 26/24/25; unsigned zero-extension (e.g. `0xf6`, `0xf1`, `0xb1`).

---

## 6. Concrete `cedarphy` Integration Blueprint

### 6.1 Source & Target Files (Reusing `cedar_hal.h`)

Zero new HAL primitives are required for RTC-M1 — reuse `cedar_hal_reg_read`, `cedar_hal_reg_write`, and `cedar_hal_delay_us` from `src/cedar_hal.h`.

| Destination in `cedarphy` | Purpose | Source / notes |
| --- | --- | --- |
| `ref/esp32/librtc.a.sha256` | Pin `librtc.a` hash | Copy from `../cedarrtc/ref/esp32/librtc.a.sha256` |
| `spec/rtc_interface.md`, `spec/rtc_state.md`, `spec/rtc_wifi.md` | Normative specs | Adapt from `../cedarrtc/spec/{interface,state,wifi_rtc}.md` (merge M1 registers into `spec/glossary.md`) |
| `src/cedar_rtc.h`, `src/cedar_rtc_coex.c`, `src/cedar_rtc_tsens.c` | Portable C11 M1 implementation | Adapt `../cedarrtc/src/cedar_rtc_*` to call `cedar_hal_reg_read`, `cedar_hal_reg_write`, `cedar_hal_delay_us` |
| `target/esp32/cedar_rtc_wrap_list.h` | `CEDAR_RTC_WRAP(coex_bt_high_prio)` and `CEDAR_RTC_WRAP(temprature_sens_read)` | Keep separate from `cedar_wrap_list.h` so `librtc.a` can switch standalone independently of `libphy.a` |
| `target/esp32/cedar_rtc_wrap_esp32.c` | Defines `__wrap_*` (hybrid) or direct symbols (`CEDARPHY_RTC_STANDALONE_BUILD=1`) + call counters | Adapt from `../cedarrtc/target/esp32/cedar_rtc_wrap_esp32.c` |
| `idf/cedarphy/linker.lf` | Selective IRAM placement | **Critical**, see 6.2 below |
| `idf/cedarphy/verify_rtc.cmake` | Post-build map check for standalone RTC | Copy from `../cedarrtc/idf/cedarrtc/verify_rtc.cmake`, changing `libcedarrtc.a` -> `libcedarphy.a` |
| `tests/test_rtc.c` | Host ASan/UBSan unit tests | Adapt from `../cedarrtc/tests/test_wifi_rtc.c` and `test_wrap.c` |

Note on `cedarphy` M4: once supply/temperature calibration moves out of `libphy.a` hooks into `src/`, it can call `cedar_rtc_temprature_sens_read()` directly or via `cedar_hal`.

### 6.2 Critical IRAM Pitfall (`idf/cedarphy/linker.lf`)

`esp-idf/components/esp_phy/linker.lf` places all of `librtc.a` in `noflash_text` (IRAM), while `cedarphy`'s PHY code resides in flash.

If `cedar_rtc_coex.c` / `cedar_rtc_tsens.c` are placed in IRAM, **every function they call must also be in IRAM (or ROM)** so running with flash cache disabled can never fault. Add `LDFRAGMENTS "linker.lf"` to `idf/cedarphy/CMakeLists.txt` with:

```
[mapping:cedarphy_rtc]
archive: libcedarphy.a
entries:
    cedar_rtc_coex (noflash_text)
    cedar_rtc_tsens (noflash_text)
    cedar_rtc_wrap_esp32 (noflash_text)
    cedar_hal_esp32:cedar_hal_reg_read (noflash)
    cedar_hal_esp32:cedar_hal_reg_write (noflash)
    cedar_hal_esp32:cedar_hal_delay_us (noflash)
```

Verify that all three HAL wrappers stay trivial (calling IRAM `esp_dport_access_reg_read`, inline volatile store, and ROM `ets_delay_us`). This puts ~500 bytes total in IRAM while keeping the rest of `cedarphy` in flash.

### 6.3 Independent Standalone-RTC vs Hybrid-PHY CMake Logic

Until `cedarphy` M4 finishes calibration, `libphy.a` remains hybrid, whereas **`librtc.a` can be dropped 100% standalone today** for Wi-Fi-only builds (`!CONFIG_BT_ENABLED && !CONFIG_ESP_PHY_ENABLE_CERT_TEST`).

Add to `idf/cedarphy/CMakeLists.txt` (tested in `../cedarrtc/idf/cedarrtc/CMakeLists.txt` against ESP-IDF v6.1.1, including with CedarMAC + hybrid `cedarphy`):

```cmake
set(cedar_rtc_default OFF)
if(NOT CONFIG_BT_ENABLED AND NOT CONFIG_ESP_PHY_ENABLE_CERT_TEST AND NOT CEDARPHY_PASSTHROUGH)
    set(cedar_rtc_default ON)
endif()
option(CEDARPHY_RTC_STANDALONE "Replace librtc.a completely instead of hybrid --wrap" ${cedar_rtc_default})

if(CEDARPHY_RTC_STANDALONE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CEDARPHY_RTC_STANDALONE_BUILD=1)
    set(cedar_rtc_stub_dir "${CMAKE_CURRENT_BINARY_DIR}/standalone")
    set(cedar_rtc_empty_c "${cedar_rtc_stub_dir}/cedar_rtc_empty.c")
    set(cedar_rtc_empty_obj "${cedar_rtc_stub_dir}/cedar_rtc_empty.obj")
    set(cedar_rtc_stub_lib "${cedar_rtc_stub_dir}/librtc.a")
    file(MAKE_DIRECTORY "${cedar_rtc_stub_dir}")
    file(CONFIGURE OUTPUT "${cedar_rtc_empty_c}" CONTENT "typedef int cedar_rtc_empty_tu;\n" NEWLINE_STYLE UNIX)
    add_custom_command(
        OUTPUT "${cedar_rtc_stub_lib}"
        COMMAND "${CMAKE_C_COMPILER}" -c "${cedar_rtc_empty_c}" -o "${cedar_rtc_empty_obj}"
        COMMAND "${CMAKE_COMMAND}" -E rm -f "${cedar_rtc_stub_lib}"
        COMMAND "${CMAKE_AR}" crs "${cedar_rtc_stub_lib}" "${cedar_rtc_empty_obj}"
        DEPENDS "${cedar_rtc_empty_c}"
        VERBATIM)
    add_custom_target(cedarphy_rtc_stub DEPENDS "${cedar_rtc_stub_lib}")
    set_property(TARGET esp_phy_librtc PROPERTY IMPORTED_LOCATION "${cedar_rtc_stub_lib}")
    add_dependencies(esp_phy_librtc cedarphy_rtc_stub)
    add_dependencies(${COMPONENT_LIB} cedarphy_rtc_stub)
    idf_component_get_property(cedar_esp_phy_lib esp_phy COMPONENT_LIB)
    target_link_libraries(${cedar_esp_phy_lib} INTERFACE ${COMPONENT_LIB})
    foreach(name ${cedar_rtc_wrap_syms})
        target_link_options(${COMPONENT_LIB} INTERFACE "SHELL:-u ${name}")
    endforeach()
    # Attach deferred POST_BUILD verify_rtc.cmake on EXECUTABLE (see ../cedarrtc/idf/cedarrtc/CMakeLists.txt)
elseif(NOT CEDARPHY_PASSTHROUGH)
    # Pin-check esp_phy_librtc against ref/esp32/librtc.a.sha256, then:
    foreach(name ${cedar_rtc_wrap_syms})
        target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${name}")
        target_link_options(${COMPONENT_LIB} INTERFACE "SHELL:-u __wrap_${name}")
    endforeach()
endif()
```

### 6.4 Analysis & Emulator Adaptations (`cedarphy/analysis/`)

Only three small differences exist compared to `libphy.a` analysis:

1. **`g_phyFuns` as external DRAM data** (for M4 analysis): in `extract.py`, place `g_phyFuns` in DRAM (`0x3ffc8000`) instead of `STUB_BASE`; in `machine.py`, write the address of `g_phyFuns_instance` (`0x3ffae0c4`) into `addr["g_phyFuns"]`.
2. **ROM-table slot lookup without `g_phyFuns` struct**: in `inventory.py`, read the 106 function pointers directly from `g_phyFuns_instance` in `esp32_rev0_rom.elf` when analysing `librtc.a`.
3. **MMIO range & `compare.py` cases**: widen `MMIO` in `machine.py` to cover `0x3ff00000..0x3ff82000`, `0x50000000..0x50002000`, and `0x60000000..0x60040000`, and add `coex_bt_high_prio` (void) and `temprature_sens_read` (u8) cases (verifying `.data`/`.bss` stay untouched and return value is zero-extended).

---

## 7. Next Steps Checklist

- [ ] Copy `ref/esp32/librtc.a.sha256` and merge specs (`spec/rtc_interface.md`, `spec/rtc_state.md`, `spec/rtc_wifi.md`, glossary entries).
- [ ] Add `src/cedar_rtc*`, `target/esp32/cedar_rtc_wrap*`, `idf/cedarphy/linker.lf`, `idf/cedarphy/verify_rtc.cmake`, and `CEDARPHY_RTC_STANDALONE` logic in `idf/cedarphy/CMakeLists.txt`.
- [ ] Add host tests (`make -C tests check`) and `compare.py` RTC-M1 cases (target: 200/200 seeds identical).
- [ ] Verify ESP-IDF v6.1.1 builds: hybrid RTC, standalone RTC (`No stock librtc.a archive.`), and CedarMAC + `cedarphy` (with standalone RTC).
- [ ] Bench-test on M5StickC (ESP32): confirm `coex_bt_high_prio` and `temprature_sens_read` call counts, plausible temperature sensor readings, and identical `tests/idf_radio` behaviour with zero `librtc.a` linked.
- [ ] **RTC-M2**: specify, implement, and trace-verify `bt_bb_init_cmplx`, `bt_bb_init_cmplx_reg`, `force_wifi_mode`, `unforce_wifi_mode` (7 additional functions, 1,537 bytes) to allow standalone `librtc.a` removal with `CONFIG_BT_ENABLED=y`.
- [ ] **RTC-M3** (optional): the 20 `librftest.a` / `libbttestmode.a` helpers (`CONFIG_ESP_PHY_ENABLE_CERT_TEST`).
- [ ] Update `cedarphy/README.md` and `cedarphy/ROADMAP.md` (and archive/mark `../cedarrtc` superseded once merged).
