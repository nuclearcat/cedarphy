# Channel change

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`.

Status: top level, AGC gating, baseband reset and the synthesiser
retune sequence are specified; the retune helpers are in
`spec/synthesiser.md`. The other procedures are in the files referenced
from each step.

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
| current channel | int8_t | last channel set, 1..14 |
| current bandwidth configuration | int8_t | last value applied, see section 3 |
| calibration-done flags | uint32_t bit set | bit 4: per-channel synthesiser data has been prepared at init |
| frequency offset | int16_t | correction applied to the synthesiser |
| crystal select | uint8_t | board parameter block offset 1, resolved to 0..2 |
| skip-power-detect-once | bool | set by every channel change, consumed by TX power tracking |
| software retune in progress | bool | true during section 5 |
| hold Wi-Fi channel | bool | set by a Bluetooth-side entry point |
| keep hardware switching off | bool | set elsewhere; see section 6 |
| ch-14 filter enabled | bool | whether the Japan channel-14 TX filter handling is active |
| initialised, re-entry | bool, bool | both true when the PHY is being re-enabled after sleep, not first-time initialised |

The first three live in the saved calibration block. Its layout, as
far as hybrid builds need it, is in `spec/state.md`.

## 1. `chip_v7_set_chan_nomac(channel, bw_cfg)`

Observed at 0x400db024..0x400db10e.

Inputs: `channel` 1..14; `bw_cfg` bandwidth configuration (section 3).
Both arrive as 8-bit values and are treated as signed.

Steps, in order:

1. Read register 0x60033c00 once (a plain load, not through
   `esp_dport_access_reg_read`); the value is not used. Record
   `channel` as current channel. Set skip-power-detect-once.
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
6. Configure the spur filter (ROM-table entry 25, replaced by the
   library; `spec/spur.md`) with `(channel, frequency MHz, bw_cfg)`.
   This is the `bw_cfg` argument as passed, even when it is 4 or more.
7. Per-channel settings (section 7).
8. Leave the critical section.
9. If ch-14 filter handling is enabled: configure it (section 9) with
   "on" when `channel == 14`, else "off".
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

## 3. Bandwidth configuration

A small integer. Values 0..3 select a configuration; values of 4 and
above mean "keep what is set". Specified in `spec/bandwidth.md`.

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
   1. read `FST` repeatedly, with no delay, until bit 31 is 0;
   2. load the per-channel synthesiser data for `c`
      (`spec/synthesiser.md` section 2);
   3. `FSW[7:0] <- 2*c`.
4. Return `f`.

## 5. Software retune

Observed at 0x400dad14..0x400daecd.

Inputs: channel code `c`, frequency offset, crystal select.

1. Set "software retune in progress".
2. Save `FSW[19:16]`, then `FSW[23:20]`, with one read of `FSW` for
   each.
3. Turn hardware switching off (section 6).
4. `FSW` bit 8 <- 0.
5. `FSW[28:27] <- 2`.
6. `FSW[19:16] <- 0`, then `FSW[23:20] <- 0`.
7. Apply the frequency-offset correction (`spec/synthesiser.md`
   section 5) with `(frequency offset, crystal select)`.
8. Load the per-channel synthesiser data for `c` (`spec/synthesiser.md`
   section 2).
9. `FSW[7:0] <- 2*c`.
10. Lock loop, at most 12 passes. `prev` starts at 0.
    1. `FSW` bit 8 <- 1; delay 2 us.
    2. Wait: read `FSW`; if bit 31 is 1, done. Otherwise read `FSW`
       again; if bit 8 is 0, done; else repeat from the first read.
    3. `FSW` bit 8 <- 0; delay 40 us.
    4. Run the tuning-capacitor correction (`spec/synthesiser.md`
       section 4) for `c` with "Wi-Fi channel" true. It returns -1, 0 or +1: the direction it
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

1. Wait: read `FST`; if bit 31 is 0, done. Otherwise read `FSW`; if
   bit 8 is 1, done; else repeat from the read of `FST`.
2. `FSW` bit 25 <- 1.
3. `FSW` bit 8 <- 0.
4. Delay 2 us.

On, observed at 0x40083550..0x4008359a:

1. Unless "keep hardware switching off" is set: `FSW` bit 25 <- 0.
2. `AGC_E[23:16] <- 0x9c`.

## 7. Per-channel settings

Observed at 0x400d24d0..0x400d254a. Input: `channel`.

1. Set the noise floor (7.1) to the stored RX noise value (int16_t, from
   the saved calibration block).
2. Unless the PHY is being re-enabled (initialised and re-entry both
   true): rewrite the top of the RX gain table (`spec/rx_gain.md`).
3. Apply RX gain compensation (7.2) with offset 0.
4. Set the TX capacitor registers (7.3) from the stored TX capacitor
   values and `channel`.
5. Unless the PHY is being re-enabled: set per-channel digital gain
   (`spec/tx_power.md` section 3) for `channel`.

### 7.1 Set noise floor (ROM-table entry 33, replaced)

Observed at 0x400808bc..0x4008091d. Input: `noise`, int16_t, in units of
0.25 dBm.

1. Clamp `noise` to -392..-352 (-98..-88 dBm). Anything above -352
   becomes -352.
2. Register 0x3ff5c018: `[14:5] <- noise` as a 10-bit two's-complement
   value.
3. Same register: bit 4 <- 1.
4. If the CCA threshold correction (int8_t state, default 0) is non-zero:
   apply RX sensitivity with that value. Not reachable in the target
   firmware; see `spec/rx_gain.md`.

### 7.2 RX gain compensation

Observed at 0x40080ce8..0x40080d79. Input: `offset`, int8_t.

Channel group `g` from the current channel: 0 for channels 1..3, 1 for
4..8, 2 for 9..14. Two board parameters per group, both int8_t: RX gain
compensation `C[g]` and Bluetooth offset `B[g]` (from init data,
`spec/init_data.md`).

`v = C[g] + offset`

1. Register 0x3ff5c02c: `[7:0] <- v`
2. Register 0x3ff5c0a0: `[31:24] <- v`
3. Register 0x3ff5c0d0: `[16:9] <- B[g] + v - 18`

each truncated to 8 bits.

### 7.3 TX capacitor registers (ROM-table entry 91, replaced)

Observed at 0x40082e7c..0x40082efa. Inputs: twelve stored bytes `P`
(from TX capacitor calibration at init), `channel`.

Group `g = channel div 4` (channels 1..3, 4..7, 8..11, 12..14). Three
values `d[i] = P[3*g + i]`, i = 0..2.

Internal I2C block 0x6b, host 2, through ROM-table entry 40:

1. register 1 <- `d[0] | 0x60`
2. register 2 <- `(d[2] << 4) | d[1]`, truncated to 8 bits

### 7.4 Interpolation across channels (ROM-table entry 90, replaced)

Observed at 0x40081e20..0x40081ea0. Used by the gain procedures.

Inputs: four int8_t anchor values `d[0..3]`, valid at channels 1, 6, 11
and 14; `channel`. Output: int8_t, linear in frequency between anchors.

- channel 1..6: `d[0] + (d[1]-d[0]) * (channel-1) / 5`
- channel 7..11: `d[1] + (d[2]-d[1]) * (channel-6) / 5`
- channel 12..13: `d[2] + (d[3]-d[2]) * (channel-11) * 5 / 22`
- channel 14 and above: `d[3]`

Integer division truncating toward zero.

## 8. Baseband reset

Observed at 0x400d66c4..0x400d66f6.

1. `BBRST` bit 0 <- 1
2. delay 1 us
3. `BBRST` bit 0 <- 0

## 9. Channel-14 filter

Observed at 0x400d47b4..0x400d48a1. Input: on or off.

Channel 14 (Japan) needs a narrower TX spectrum. Internal I2C block
0x67, host 1, masked writes through ROM-table entry 42
(`rom_i2c_writeReg_Mask`: block, host, register, msb, lsb, data).
`F[]` are the filter capacitor codes of `spec/bandwidth.md` section 3.

On:

1. Register 0x3ff5c400: `[14:13] <- 1`
2. I2C register 3 `[6:0] <- 76`
3. I2C register 4 `[6:0] <- 78`
4. Set the maximum TX power (`spec/tx_power.md` section 5) to the channel-14 limit
   (int8_t state, initial value 48).

Off:

1. Register 0x3ff5c400: `[14:13] <- 3`
2. I2C register 3 `[6:0] <- F[0] - 2` in 20 MHz mode, `F[2] - 1` in
   40 MHz mode. The mode is the "40 MHz mode" flag of
   `spec/bandwidth.md` section 1, so after configuration 1 this writes
   the 40 MHz codes although the 20 MHz filter is in use. As observed.
3. I2C register 4 `[6:0] <- F[0]` in 20 MHz mode, `F[2]` in 40 MHz mode
4. Set the maximum TX power (`spec/tx_power.md` section 5) to the normal limit (int8_t
   state, initial value 78).

Power values are in 0.25 dBm (48 is 12 dBm, 78 is 19.5 dBm).
## Pending sub-procedures

None. Every step of a channel change is specified, down to ROM
functions that are kept and used as they are.
