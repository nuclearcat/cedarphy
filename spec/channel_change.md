# Channel change

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`.

Status: top level, AGC gating, baseband reset and the synthesiser
retune sequence are specified. Sub-procedures marked **(pending)** have
their inputs listed here and get their own section or file later.

## Conventions

- "Read" of a peripheral register means through
  `esp_dport_access_reg_read(address)`. Writes are plain 32-bit stores.
  Every update below is read-modify-write unless it says "write".
- `R[h:l] <- v` replaces that bit field and keeps the rest.
- Delays are `ets_delay_us`.

## Registers used

| Label | Address | Fields used here |
|-------|---------|------------------|
| `BBRST` | 0x3ff00024 (`DPORT_WIFI_BB_CFG_REG`) | bit 0: baseband reset |
| `AGC_A` | 0x3ff5c01c | [23:16] |
| `AGC_B` | 0x3ff5c030 | [5:4] |
| `AGC_C` | 0x3ff5c038 | bit 26 |
| `AGC_D` | 0x3ff5c080 | bit 0 |
| `AGC_E` | 0x3ff5c07c | [23:16] |
| `BBSEL` | 0x3ff5d008 | bit 29: selects hardware-driven retune |
| `FSW`  | 0x3ff4e0c4 | [7:0] channel code, bit 8 start, [19:16], [23:20], bit 25 hardware switching off, [28:27] mode, bit 31 done |
| `FST`  | 0x3ff4e168 | bit 31: hardware frequency switch busy |

Field meanings are inferred from use and are provisional.

## State kept by the library

| Item | Type | Meaning |
|------|------|---------|
| current channel | int8 | last channel set, 1..14 |
| current bandwidth configuration | int8 | last value applied, see section 3 |
| calibration-done flags | uint32 bit set | bit 4: per-channel synthesiser data has been prepared at init |
| frequency offset | int16 | correction applied to the synthesiser |
| crystal select | uint8 | from init data byte 1 |
| skip-power-detect-once | bool | set by every channel change, consumed by TX power tracking |
| software retune in progress | bool | true during section 5 |
| hold Wi-Fi channel | bool | set by a Bluetooth-side entry point |
| keep hardware switching off | bool | set elsewhere; see section 6 |
| ch-14 filter enabled | bool | whether the Japan channel-14 TX filter handling is active |
| initialised, re-entry | bool, bool | both true when the PHY is being re-enabled after sleep, not first-time initialised |

The first three live in the block that is saved in calibration data;
its layout is specified in `spec/cal_data.md` (pending).

## 1. `chip_v7_set_chan_nomac(channel, bw_cfg)`

Observed at 0x400db024..0x400db10e.

Inputs: `channel` 1..14; `bw_cfg` bandwidth configuration (section 3).
Both arrive as 8-bit values and are treated as signed.

Steps, in order:

1. Record `channel` as current channel. Set skip-power-detect-once.
2. Disable AGC (section 2).
3. Enter the critical section (`phy_enter_critical`), keeping its return
   value.
4. Retune the synthesiser (section 4) with `channel`, crystal select
   and the frequency offset. It returns the centre frequency in MHz.
5. Bandwidth:
   - if `bw_cfg >= 4`: re-apply the *current* bandwidth configuration
     (section 3) and leave it unchanged;
   - else if `bw_cfg` differs from the current one: apply `bw_cfg` and
     record it as current;
   - else nothing.
6. Call ROM-table entry 25 (spur filter coefficients, replaced by the
   library, **pending**) with `(channel, frequency MHz, bw_cfg)`.
7. Per-channel settings (section 7).
8. Leave the critical section.
9. If ch-14 filter handling is enabled: configure it **(pending)** with
   1 when `channel == 14`, else 0.
10. Reset the baseband (section 8).
11. Enable AGC (section 2).

## 2. AGC gating

`disable_wifi_agc()`, observed at 0x40080174..0x400801d9:

1. `AGC_A[23:16] <- 0x7f`
2. `AGC_C` bit 26 <- 1
3. `AGC_B[5:4] <- 0`
4. `AGC_D` bit 0 <- 1

`enable_wifi_agc()`, observed at 0x40080208..0x40080270:

1. `AGC_D` bit 0 <- 0
2. `AGC_B[5:4] <- 1`
3. `AGC_A[23:16] <- 0x0c`
4. `AGC_C` bit 26 <- 1

The same two functions are installed in ROM-table entries 0 and 2
(disable) and 1 and 3 (enable).

## 3. Bandwidth configuration **(pending)**

A small integer. Values below 4 select a configuration; values of 4 and
above mean "keep what is set". Digital part and analogue part are
separate procedures; both to be specified, including the mapping of
values to 20 MHz, 40 MHz upper and 40 MHz lower.

## 4. Synthesiser retune

Observed at 0x400daf0c..0x400dafd8.

Inputs: `channel`, crystal select, frequency offset. Output: centre
frequency in MHz.

If calibration-done flag bit 4 is clear, the ROM routine in table entry
61 (`rom_set_channel_freq`) is called with the same three arguments and
its result returned. After a normal init the bit is set, and the
following applies.

1. Channel code `c` and frequency `f`:
   - channel 1..13: `c = 12 + 5*(channel-1)`, `f = 2412 + 5*(channel-1)`
   - channel 14: `c = 84`, `f = 2484`
   - anything else: log an error, use channel 1 values.

   `c` is the offset in MHz from 2400.
2. If `BBSEL` bit 29 is 0: software retune (section 5) with
   `(c, frequency offset, crystal select)`.
3. Otherwise, hardware retune:
   1. wait until `FST` bit 31 is 0;
   2. load the per-channel synthesiser data for `c` **(pending)**;
   3. `FSW[7:0] <- 2*c`.
4. Return `f`.

## 5. Software retune

Observed at 0x400dad14..0x400daecd.

Inputs: channel code `c`, frequency offset, crystal select.

1. Set "software retune in progress".
2. Save `FSW[19:16]` and `FSW[23:20]`.
3. Turn hardware switching off (section 6).
4. `FSW` bit 8 <- 0.
5. `FSW[28:27] <- 2`.
6. `FSW[19:16] <- 0`, then `FSW[23:20] <- 0`.
7. Apply the frequency-offset correction **(pending)** with
   `(frequency offset, crystal select)`.
8. Load the per-channel synthesiser data for `c` **(pending)**.
9. `FSW[7:0] <- 2*c`.
10. Lock loop, at most 12 passes. `prev` starts at 0.
    1. `FSW` bit 8 <- 1; delay 2 us.
    2. Wait until `FSW` bit 31 is 1 or `FSW` bit 8 reads 0.
    3. `FSW` bit 8 <- 0; delay 40 us.
    4. Run the tuning-capacitor correction **(pending)** for `c` with
       "Wi-Fi channel" true. It returns -1, 0 or +1: the direction it
       stepped the capacitor, or 0 when no step was needed.
    5. Stop if the result is 0, or if it is the opposite sign of
       `prev` (the setting is oscillating around the target).
       Otherwise `prev <- result` and repeat.
11. Clear "software retune in progress".
12. Restore `FSW[19:16]`, then `FSW[23:20]`, from step 2.
13. `FSW[28:27] <- 0`.
14. Unless "hold Wi-Fi channel" is set, turn hardware switching back on
    (section 6).

## 6. Hardware frequency switching on/off

Exported as `phy_dis_hw_set_freq()` and `phy_en_hw_set_freq()`
(imported by `librtc.a`).

Off, observed at 0x4008336c..0x400833c3:

1. Wait until `FST` bit 31 is 0, or `FSW` bit 8 is 1.
2. `FSW` bit 25 <- 1.
3. `FSW` bit 8 <- 0.
4. Delay 2 us.

On, observed at 0x40083550..0x4008359a:

1. Unless "keep hardware switching off" is set: `FSW` bit 25 <- 0.
2. `AGC_E[23:16] <- 0x9c`.

## 7. Per-channel settings

Observed at 0x400d24d0..0x400d254a. Input: `channel`.

1. Call ROM-table entry 33 (set noise floor, replaced by the library,
   **pending**) with the stored RX noise value (int16, from the saved
   calibration block).
2. Unless the PHY is being re-enabled (initialised and re-entry both
   true): rewrite the RX gain table **(pending)**.
3. Apply RX compensation **(pending)** with argument 0.
4. Call ROM-table entry 91 (TX capacitor registers, replaced by the
   library, **pending**) with the stored TX capacitor values and
   `channel`.
5. Unless the PHY is being re-enabled: set per-channel digital gain
   **(pending)** for `channel`.

## 8. Baseband reset

Observed at 0x400d66c4..0x400d66f6.

1. `BBRST` bit 0 <- 1
2. delay 1 us
3. `BBRST` bit 0 <- 0

## Pending sub-procedures

In rough order of the work they need:

| Procedure | Used in | Notes |
|-----------|---------|-------|
| per-channel synthesiser data load | 4, 5 | internal-I2C writes to the synthesiser block |
| tuning-capacitor correction | 5 | reads lock indication, steps a capacitor code |
| frequency-offset correction | 5 | |
| bandwidth configuration, digital and analogue | 1 | |
| spur filter coefficients (table entry 25) | 1 | 486 bytes of code in the original |
| set noise floor (table entry 33) | 7 | |
| RX gain table rewrite | 7 | |
| RX compensation | 7 | |
| TX capacitor registers (table entry 91) | 7 | |
| per-channel digital gain | 7 | largest piece, includes TX power tables |
| ch-14 filter | 1 | |
