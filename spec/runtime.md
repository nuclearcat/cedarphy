# Run-time entry points

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`. Conventions as in `spec/channel_change.md`:

- "Read" of a peripheral register means through
  `esp_dport_access_reg_read(address)`; a "plain load" is an ordinary
  32-bit load. Writes are plain 32-bit stores.
- `R[h:l] <- v` is one read of `R` followed by one write of `R` with
  that field replaced by the low bits of `v` and all other bits as
  read. Every numbered field update below is its own read and write,
  also when two consecutive updates touch the same register. The write
  is made even when the value does not change.
- Delays are `ets_delay_us`.

Status: every entry point listed in section "Entry points" is
specified completely. Procedures that other files already specify are
referred to, not repeated.

## Entry points

| Symbol | Signature (as declared by the consumer) | Section |
|--------|------------------------------------------|---------|
| `read_hw_noisefloor` | `int (void)` | 1.1 |
| `noise_check_loop` | `void (int enable, int update)` | 1.2 |
| `bb_wdt_int_enable` | `void (uint8_t enable)` | 2.1 |
| `bb_wdt_timeout_clear` | `void (void)` | 2.2 |
| `ant_dft_cfg` | `void (bool default_ant)` | 3.1 |
| `ant_tx_cfg` | `void (uint8_t ant0)` | 3.2 |
| `ant_rx_cfg` | `void (bool auto_en, uint8_t ant0, uint8_t ant1)` | 3.3 |
| `phy_force_wifi_chan` | `void (void)` | 4.1 |
| `phy_unforce_wifi_chan` | `void (void)` | 4.2 |
| `phy_get_fetx_delay` | `uint16_t (void)` | 5 |
| `phy_disable_low_rate` | `void (void)` | 6 |
| `phy_wifi_enable_set` | `void (uint8_t enable)` | 7.1 |
| `phy_init_param_set` | `void (uint8_t param)` | 7.2 |
| `phy_get_rf_cal_version` | `uint32_t (void)` | 8.1 |
| `get_phy_version_str` | `char * (void)` | 8.2 |
| `phy_set_most_tpw` | `void (int8_t power)` | 9.1 |
| `phy_get_most_tpw` | `int8_t (void)` | 9.2 |
| `set_rx_sense` | `void (int dbm)` | 10 |

Functions declared `void` leave an unspecified value in the return
register; nothing may rely on it.

Arguments narrower than a register are taken from the low bits of the
argument register, as each section says. The upper bits are ignored, so
a caller that passes 256 for a `uint8_t` passes 0.

## Registers used

Labels already in use elsewhere keep their name.

| Label | Address | Fields used here |
|-------|---------|------------------|
| `NF` | 0x3ff5c018 | bit 4, [14:5] (through the noise floor setter), bit 27 |
| `NFM` | 0x3ff5c050 | [9:0] measured noise |
| `NGATE` | 0x3ff5d044 | bit 0 |
| `NARM` | 0x3ff5d050 | bit 0 |
| `WDR` | 0x3ff5d03c | bit 30 |
| `WDI` | 0x3ff5d040 | bit 29, bit 30, bit 31 |
| `ANT` | 0x3ff5c11c | bit 1, bit 3, bit 11 |
| `ANT_A` | 0x3ff45104 | [11:8], [19:16], [27:24] |
| `ANT_B` | 0x3ff45108 | [3:0], [11:8], [19:16], [27:24] |
| `ANT_C` | 0x3ff4510c | [3:0], [11:8], [19:16], [27:24] |
| `ANT_D` | 0x3ff45110 | [3:0] |
| `BTHOP` | 0x3ff51040 | bit 0 |
| `BBSEL` | 0x3ff5d008 | bit 29 |
| `FSW` | 0x3ff4e0c4 | bit 8, bit 25, [28:27], bit 31 |
| `FST` | 0x3ff4e168 | bit 31 |
| `AGC_E` | 0x3ff5c07c | [23:16] (through "hardware switching on") |
| `AGC_D` | 0x3ff5c080 | [7:6] |
| `TXDLY` | 0x3ff450d0 | bit 30 |
| `LR_A` | 0x3ff5c860 | bit 10, bit 11 |
| `LR_B` | 0x3ff5c87c | bit 11 |
| `AGC_A` | 0x3ff5c01c | [23:16] |
| `SNS_A` | 0x3ff5c010 | [31:23] |
| `SNS_B` | 0x3ff5c014 | [31:23] |
| `SNS_C` | 0x3ff5c0cc | [9:0], [19:10], [29:20] |
| `SNS_D` | 0x3ff5c044 | [7:0] |
| `SNS_E` | 0x3ff5c124 | [23:16] |
| (time) | 0x60033c00 | whole word, plain load |

Field meanings are inferred from use and are provisional.

**Meaning (not normative).** Given with each procedure.

## State

Addresses in the reference ELF. Every symbol below is global in the
original (upper-case type letter in `symbols.txt`); none is
file-local. Meaning names are those of `spec/state.md` where the
variable is already listed there; "new" marks variables this file adds.

| Address | Type | Size | Meaning | Read / written by |
|---------|------|-----:|---------|-------------------|
| 0x3ffb0002 | int8_t | 1 | maximum TX power `Pmax`, initial value 78 | written 9.1 |
| 0x3ffb0039 | uint8_t | 1 | init option bit (new) | written 7.2 |
| 0x3ffb003e | int8_t | 1 | CCA threshold correction | written 10; read by the noise floor setter |
| 0x3ffb0040 | uint8_t | 1 | long range flag | written 6 |
| 0x3ffb0043 | uint8_t | 1 | keep hardware switching off | written 4.1, 4.2 |
| 0x3ffb0045 | uint8_t | 1 | floor level `M` | written 9.1 |
| 0x3ffb0048 | uint8_t | 1 | limit changed flag | written 9.1; read 9.2 |
| 0x3ffb004c | int16_t | 2 | last noise measurement, 0.25 dBm (new) | written 1.2 |
| 0x3ffb004e | uint8_t | 1 | alternate noise mapping flag (new) | read 1.2 |
| 0x3ffb0228 | char[40] | 40 | version string buffer (new) | written 8.2 |
| 0x3ffb0250 | int8_t | 1 | effective maximum TX power | written 9.1; read 9.2 |
| 0x3ffb02a5 | uint8_t | 1 | software retune in progress | read 4.1, 4.2 |
| 0x3ffb02a6 | uint8_t | 1 | hold Wi-Fi channel | written 4.1, 4.2 |

Fields of the saved calibration block (196 bytes at 0x3ffb0058):

| Offset | Type | Meaning | Read / written by |
|-------:|------|---------|-------------------|
| 78 | int16_t | RX noise floor, 0.25 dBm | read and written 1.2 |
| 81 | int8_t | current channel | read 9.1 |
| 178 | int16_t | smoothed noise estimate, 0.25 dBm (new) | read and written 1.2 |

Field of the board parameter block (94 bytes at 0x3ffb01a8):

| Offset | Type | Meaning | Read by |
|-------:|------|---------|---------|
| 14 | uint8_t | first entry of the target TX power table | 9.2 |

Section 9.1 and section 6 also read and write everything that
`spec/tx_power.md` sections 3, 5 and 6 list (targets, `IDX`, `GT`,
`TP`, analogue gain pair, tracking flags); that state is not repeated
here.

None of the new variables has a non-zero initial value.

**Meaning (not normative).**

- 0x3ffb0039: **Known** from the public header (`esp_phy_init.h`:
  "param is 1 means combo module") that it tells init the PHY is
  shared with Bluetooth. Init code reads it (observed at 0x40081d68 and
  0x400d416a, both in procedures not specified yet); **Likely** it
  decides whether the Wi-Fi receiver is left enabled after init.
- 0x3ffb004c: the raw reading of the last noise check, kept for
  reporting only (**Likely**; nothing in the library reads it).
- 0x3ffb004e: nothing in the library writes it. **Guess**: another
  binary (the vendor MAC) sets it while it scans, to make the noise
  floor follow the measurement more loosely; in a CedarMAC image it
  stays 0.
- Offset 178 was listed as **Likely** "smoothed noise estimate" in
  `spec/state.md`; section 1.2 confirms it (**Known** from the steps).

## 1. Noise floor

### 1.1 `read_hw_noisefloor()`

Observed at 0x400d201c..0x400d202f.

1. Read `NF` once.
2. Return `((value >> 5) & 0x3ff) - 1024` as a signed integer. The
   result is always in -1024..-1.

No write, no state.

**Meaning (not normative).** The 10-bit field `NF[14:5]` is the noise
floor the receiver currently assumes, in 0.25 dBm, two's complement
(**Likely**, `spec/channel_change.md` 7.1). Subtracting 1024 is the
correct sign extension only for fields with the top bit set, i.e. for
negative values; a field value below 512 (a non-negative noise floor,
which does not occur) would come back 1024 too low (**Known**
arithmetic). CedarMAC rounds the result to dBm with `(x + 2) >> 2`
(**Known** from its source).

### 1.2 `noise_check_loop(enable, update)`

Observed at 0x400d20f4..0x400d224b.

`enable` is not used at all. Of `update` only the low 8 bits are
used, as zero or non-zero.

`est` is the smoothed noise estimate (saved block offset 178), `nf`
the RX noise floor (saved block offset 78); both int16_t.

1. `NGATE` bit 0 <- 0.
2. `NARM` bit 0 <- 1.
3. `NF` bit 27 <- 1.
4. `NF` bit 27 <- 0.
5. Read `NFM` once. `f` = its bits [9:0]; `meas = f - 1024`
   (-1024..-1). Store `meas` in the last noise measurement variable.
6. If `f < 621` or `f > 683` (that is, `meas` outside -403..-341):
   go to step 11. Nothing else changes.
7. `m = clamp(meas, -392, -352)`.
8. Update the estimate from its previous value `p` (signed):

   | Condition | New `est` | Stored? |
   |-----------|-----------|---------|
   | `p < m` | `floor((3*p + m + 1) / 4)` | yes |
   | `p == m` | `p` | no (left as it is) |
   | `m < p` and `m >= p - 16` | `floor((3*m + p + 1) / 4)` | yes |
   | `m < p - 16` | `p - 12` | yes |

   Arithmetic is 32-bit; the result is kept as int16_t. `floor`
   rounds toward minus infinity (an arithmetic shift right by 2).
9. New noise floor:
   - if the alternate noise mapping flag is non-zero:
     `nf <- est` when `est < -383`, otherwise
     `nf <- (est - 384) / 2` with the division truncating toward zero;
     the low 16 bits are stored. Continue with step 10.
   - otherwise: if `nf + 4 < est` or `est < nf - 4`, `nf <- est`
     and continue with step 10. If `est` is within 4 of `nf` on
     either side, go to step 11: `nf` is not changed and step 10 is
     skipped.
10. If `update` is non-zero: call the noise floor setter through
    ROM-table entry 33 (`spec/channel_change.md` 7.1) with the stored
    `nf`.
11. `NGATE` bit 0 <- 1.

Steps 1 to 5 and step 11 always run, so the trace is five register
updates and one read, plus the setter's accesses when step 10 runs.

As observed: in the two weighted rows of step 8 the original rounds
with `(s + 1) >> 2` when `s - 2 < 0` and with `(s - 2) >> 2`
otherwise, where `s` is the weighted sum. With the value ranges that
reach those rows `s` is always negative, so only the first form
occurs; it is what the table gives.

**Meaning (not normative).**

- One step of noise floor tracking, called periodically by the MAC
  while associated (**Known** from CedarMAC's source, which calls it
  with (1, 1) and then reads the result with `read_hw_noisefloor`).
- Steps 1 to 4 and 11: `NGATE` bit 0 is **Likely** the gate of the
  hardware noise measurement; it is closed while the result is read
  and the measurement restarted, and opened again at the end. `NARM`
  bit 0 re-arms it and the pulse on `NF` bit 27 restarts the
  estimator (**Guess** on the exact roles; the order is what matters).
- `NFM[9:0]`: the hardware's own noise estimate, same format as the
  field in `NF`: 0.25 dBm, negative (**Likely**).
- Step 6: -403..-341 is -100.75..-85.25 dBm (**Known** arithmetic). A
  reading outside is taken as not being noise (a frame was on the air,
  or the measurement had not finished) and is dropped (**Likely**).
- Step 7: the same -98..-88 dBm limits the setter applies (**Known**).
- Step 8 is an asymmetric low-pass filter (**Known** from the table):
  when the measurement is above the estimate the estimate moves a
  quarter of the way up; when it is below by up to 4 dB (16 units)
  the estimate moves three quarters of the way down; when it is below
  by more, the estimate drops a fixed 3 dB. So the estimate follows a
  falling noise floor quickly and a rising one slowly: a burst of
  interference raises readings, while a low reading can only be real
  (**Likely** reasoning).
- Step 9, normal case: hysteresis of 1 dB, so the receiver's
  thresholds are not rewritten for every small change (**Known**
  arithmetic, **Likely** purpose).
- Step 9, alternate mapping: for an estimate at or above -95.75 dBm
  the noise floor is set to the midpoint between the estimate and
  -96 dBm (`(est - 384) / 2` is `(est + (-384)) / 2`) (**Known**
  arithmetic). **Guess**: a more conservative setting used while
  scanning.
- `enable` unused: **Likely** a leftover of an older interface.

## 2. Baseband watchdog

### 2.1 `bb_wdt_int_enable(enable)`

Observed at 0x40080704..0x4008072d.

1. `WDI` bit 30 <- bit 0 of `enable`.

Only bit 0 of the argument is used: 2 disables. As observed.

### 2.2 `bb_wdt_timeout_clear()`

Observed at 0x4008073c..0x40080756.

1. `WDI` bit 29 <- 1.

### 2.3 Watchdog reset enable (internal, used by section 4)

Observed at 0x40083304..0x4008334b. Input: `on`, 8 bits.

1. `WDR` bit 30 <- bit 0 of `on`.
2. `WDI` bit 31 <- bit 0 of `on`.

**Meaning (not normative).**

- The baseband has a watchdog on its receive state machine
  (**Likely**). `WDI` bit 30 enables its interrupt and writing 1 to
  bit 29 acknowledges a pending one (**Likely**; CedarMAC enables the
  interrupt at radio setup and calls the clear function from its
  handler, **Known** from its source).
- 2.3: `WDR` bit 30 and `WDI` bit 31 **Likely** let the watchdog
  reset the baseband by itself instead of, or as well as, interrupting.
  It is switched on only while the radio is held on the Wi-Fi channel
  (section 4).
- Bit 29 is never written back to 0; **Likely** it is
  write-one-to-clear or self-clearing. Note that every later update of
  `WDI` writes back whatever bit 29 reads as.

## 3. Antenna selection

All arguments are taken as 8-bit values. "Low nibble" is bits [3:0] of
that value, "bit 0" its lowest bit.

### 3.1 `ant_dft_cfg(default_ant)`

Observed at 0x400d4310..0x400d4336.

1. `ANT` bit 11 <- bit 0 of `default_ant`.

### 3.2 `ant_tx_cfg(ant0)`

Observed at 0x400d4580..0x400d4599, with its two parts at
0x400d434c..0x400d4391 and 0x400d4470..0x400d44ae. `a` = low nibble
of `ant0`.

1. `ANT_A[11:8] <- a`
2. `ANT_A[19:16] <- a`
3. `ANT_B[27:24] <- a`
4. `ANT_C[3:0] <- a`

Steps 1 and 2 are the Wi-Fi part, steps 3 and 4 the Bluetooth part.
The Wi-Fi part takes two antenna arguments in the original (one per
field); this entry point passes `ant0` for both.

### 3.3 `ant_rx_cfg(auto_en, ant0, ant1)`

Observed at 0x400d45a4..0x400d45c9, with its two parts at
0x400d43c0..0x400d445b and 0x400d44dc..0x400d4576. `e` = bit 0 of
`auto_en`, `a` = low nibble of `ant0`, `b` = low nibble of `ant1`.

1. `ANT` bit 1 <- `e`
2. `ANT_A[27:24] <- a`
3. `ANT_B[3:0] <- a`
4. `ANT_B[11:8] <- b`
5. `ANT_B[19:16] <- b`
6. `ANT` bit 3 <- `e`
7. `ANT_C[11:8] <- a`
8. `ANT_C[19:16] <- a`
9. `ANT_C[27:24] <- b`
10. `ANT_D[3:0] <- b`

Steps 1 to 5 are the Wi-Fi part, steps 6 to 10 the Bluetooth part.

**Meaning (not normative).**

- **Known** from the public antenna code (`phy_ant_update` in
  `phy_common.c`): the three functions are called together, with the
  default antenna (0 or 1), the TX antenna and the RX configuration
  (automatic diversity on or off, and the two antennas).
- `ANT_A` .. `ANT_D` hold a row of 4-bit fields, one every 8 bits,
  running on from 0x3ff45104 bit 8 to 0x3ff45110 bit 0. Each field is
  **Likely** the 4-bit pattern driven on the external antenna-switch
  lines in one situation. In order (**Likely** from which entry point
  writes which field): Wi-Fi TX (two fields), Wi-Fi RX on antenna 0
  (two fields), Wi-Fi RX on antenna 1 (two fields), Bluetooth TX (two
  fields), Bluetooth RX on antenna 0 (two fields), Bluetooth RX on
  antenna 1 (two fields). **Guess**: the pair of fields per situation
  is "while active" and "while idle", or the two halves of a
  switch-over.
- `ANT` bit 1 and bit 3: automatic RX antenna selection for Wi-Fi and
  for Bluetooth (**Likely**). Bit 11: which antenna is the default
  when selection is not automatic (**Likely**).
- The antenna arguments are not antenna numbers but the 4-bit
  `enabled_ant0` / `enabled_ant1` values of the public antenna
  configuration, picked by the caller according to the antenna mode
  (**Known** from `phy_common.c`); hence 4-bit fields.

## 4. Holding the radio on the Wi-Fi channel

Imported by `librtc.a`. Neither function takes arguments.

### 4.1 `phy_force_wifi_chan()`

Observed at 0x40083414..0x4008352f.

1. `key = phy_enter_critical()`.
2. "Hold Wi-Fi channel" <- 1. "Keep hardware switching off" <- 1.
3. Watchdog reset enable (2.3) with 1.
4. `BTHOP` bit 0 <- 0.
5. `t0` = plain load of 0x60033c00.
6. Wait:
   1. read `BBSEL`; if bit 29 is 0, go to step 7;
   2. `t` = plain load of 0x60033c00; if `(t - t0) mod 2^32 > 100`,
      go to step 8;
   3. repeat from 6.1.
7. (Bluetooth released the radio.) Turn hardware switching off
   (`spec/channel_change.md` 6, "Off"). Go to step 10.
8. (Timed out.) Turn hardware switching off (same procedure). If
   "software retune in progress" is non-zero, go to step 10.
9. Run the sequencer once in Wi-Fi mode:
   1. `FSW` bit 8 <- 0.
   2. `FSW[28:27] <- 2`.
   3. `FSW` bit 8 <- 1.
   4. Wait: read `FSW`; if bit 31 is 1, done. Otherwise read `FSW`
      again; if bit 8 is 0, done; else repeat from the first read.
   5. `FSW` bit 8 <- 0.
10. `phy_exit_critical(key)`.

There is no delay in the wait of step 6; the first time comparison
comes after the first read of `BBSEL`. The wait of step 9.4 has no
timeout.

### 4.2 `phy_unforce_wifi_chan()`

Observed at 0x400837cc..0x4008385a.

1. `key = phy_enter_critical()`.
2. "Hold Wi-Fi channel" <- 0. "Keep hardware switching off" <- 0.
3. Watchdog reset enable (2.3) with 0.
4. If "software retune in progress" is zero:
   1. Wait: read `FST`; if bit 31 is 0, done. Otherwise read `FSW`;
      if bit 8 is 1, done; else repeat from the read of `FST`.
   2. `FSW[28:27] <- 0`.
5. Turn hardware switching on (`spec/channel_change.md` 6, "On").
   The flag it tests was cleared in step 2, so it always clears `FSW`
   bit 25 here, then sets `AGC_E[23:16]`.
6. `BTHOP` bit 0 <- 1.
7. `phy_exit_critical(key)`.

**Meaning (not normative).** All **Likely** unless marked.

- Purpose: the Bluetooth side asks for the radio to stay on the Wi-Fi
  channel for a while (no hopping), and later releases it. The two
  state flags are the interlocks `spec/channel_change.md` already
  describes: with "hold Wi-Fi channel" set a software retune does not
  re-enable hardware switching at its end, and with "keep hardware
  switching off" set nobody else clears `FSW` bit 25.
- `BTHOP` (0x3ff51040, in the Bluetooth baseband) bit 0: **Guess**
  "Bluetooth may request frequency changes"; cleared for the duration
  of the hold.
- 4.1 step 6: `BBSEL` bit 29 says Bluetooth currently drives channel
  selection. The code gives it up to 100 time units to finish; the
  counter at 0x60033c00 is **Likely** in microseconds, so 100 us.
  Unsigned subtraction makes the comparison safe across counter
  wrap-around (**Known** arithmetic).
- 4.1 step 7: once Bluetooth has let go, the sequencer already holds
  the Wi-Fi channel (the last channel change wrote it), so inhibiting
  hardware switching is enough.
- 4.1 steps 8 and 9: if Bluetooth did not let go in time, the
  sequencer is fired by hand in Wi-Fi mode (`FSW[28:27]` = 2, data
  from the channel data registers, see `spec/channel_change.md` 5) to
  put the synthesiser back on the Wi-Fi channel. It is skipped when a
  software retune is in progress, because that retune is doing the
  same thing and owns the sequencer.
- 4.2 step 4: the mode is returned to 0 (memory-driven) only after any
  hardware-triggered switch has finished, and not at all while a
  software retune is running, which restores the mode itself.
- 2.3 during the hold: **Guess** with hopping inhibited a stuck
  receive state machine would not be cleared by the next hop, so the
  watchdog is allowed to reset the baseband itself.
- Unlike the software retune (`spec/channel_change.md` 5, step 10)
  step 9 has no 2 us delay after setting bit 8 (**Known** from the
  steps).

## 5. `phy_get_fetx_delay()`

Observed at 0x4008391c..0x40083939.

1. Read `TXDLY` once.
2. Return 0 if bit 30 is 1, otherwise 40.

**Meaning (not normative).** As in `spec/bandwidth.md` section 4 and
`spec/interface.md`: the delay of the TX front end that Bluetooth
timing must allow for; bit 30 is **Likely** "front-end TX delay
bypassed". Units **Guess** ticks of a fast baseband clock.

## 6. `phy_disable_low_rate()`

Observed at 0x400d4b4c..0x400d4ba1.

1. Long range flag <- 0.
2. `LR_A` bit 10 <- 0.
3. `LR_A` bit 11 <- 0.
4. `LR_B` bit 11 <- 0.
5. Write the per-rate slot selection registers, "normal" form
   (`spec/tx_power.md` section 6). Its step 2 does not run, because
   the flag was cleared in step 1.

Steps 2 and 3 are two separate read-modify-writes of the same register.

**Meaning (not normative).**

- Turns off the vendor's long-range mode (`WIFI_PROTOCOL_LR`,
  **Known** as a public feature): the three bits are **Likely** the
  receiver's enables for long-range detection and decoding, and step 5
  takes the two long-range rate codes off gain slot 7
  (`spec/tx_power.md` section 6).
- Step 5 rewrites all eight registers from the current `IDX` table,
  whatever it holds; called before the first channel change it writes
  zeros (**Known** from the steps and from a trace with cleared
  state).
- The counterpart that enables long range (observed just before this
  function, at 0x400d4ad4..0x400d4b29, link name
  `phy_enable_low_rate`) is not called by CedarMAC; the stock Wi-Fi
  library imports it. It is specified in `spec/standalone.md` 1.4.3.

## 7. Option setters

### 7.1 `phy_wifi_enable_set(enable)`

Observed at 0x40080860..0x4008089c. The low 8 bits of `enable` are
tested for zero.

- non-zero: `AGC_D[7:6] <- 0`
- zero: `AGC_D[7:6] <- 3`

One read and one write either way.

### 7.2 `phy_init_param_set(param)`

Observed at 0x400d5b90..0x400d5ba0.

1. Init option bit <- bit 0 of `param` (stored as 0 or 1).

No hardware access.

**Meaning (not normative).**

- 7.1: **Known** from the public header: "enable wifi receiving mode
  as default" or close it. The two bits are **Likely** a forced-idle
  control of the Wi-Fi receiver: 3 keeps it shut while only Bluetooth
  uses the radio. CedarMAC calls it with 1 when Wi-Fi takes the PHY
  and 0 when it releases it (**Known** from its source).
- 7.2: see the State section. On the classic ESP32 the `esp_phy`
  component calls it with 1 before every init
  (`SOC_PHY_COMBO_MODULE`, **Known**).

## 8. Version information

### 8.1 `phy_get_rf_cal_version()`

Observed at 0x400d355c..0x400d3563. Returns the constant 4863
(0x12ff). No hardware access, no state.

### 8.2 `get_phy_version_str()`

Observed at 0x400d3754..0x400d3772.

Formats a string into the 40-byte version string buffer with the ROM's
`sprintf` and returns the buffer's address. The string is built on
every call from the number of 8.1 in decimal and three constant
strings, separated by commas:

    4863,a3a4459,Oct 28 2025,14:30:06

(33 characters and the terminating zero.) No hardware access.

**Meaning (not normative).**

- 8.1: **Known** from `phy_init.c`: the component clears bit 16 of
  the value and compares it with the version word at the start of
  stored calibration data; on a mismatch the data is discarded and a
  full calibration runs. A replacement whose calibration data layout
  differs must return a different number, and one that wants to accept
  data stored by the original must return this one.
- 8.2: **Likely** version number, source revision, build date and
  build time of the original; the ESP-IDF log line "phy_version ..."
  prints the string (**Known** from `phy_init.c`). The component only logs it, so a
  replacement is free to return its own text; the fields are given so
  the original can be recognised.
- The number is the same in both, so the calibration format version
  is simply the library version (**Known**).

## 9. TX power ceiling

### 9.1 `phy_set_most_tpw(power)`

Observed at 0x400d41f0..0x400d422c (with 0x400804d8..0x40080687).

This is exactly the procedure "Set the maximum TX power" of
`spec/tx_power.md` section 5, with `p` = the low 8 bits of `power`
taken as int8_t. Confirmed from the code and from traces. For
reference, the order of its effects:

1. `Pmax <- p`.
2. Steps 2 to 5 of that section: targets, tracking disabled flag,
   effective maximum, PA code stored as current, analogue gain memory
   written; the level found is then stored as floor level `M`.
3. Per-channel digital gain (`spec/tx_power.md` section 3) for the
   current channel (saved block offset 81).
4. Limit changed flag <- 1.

No critical section is taken at this level.

One correction to `spec/tx_power.md` section 5 step 3: `diff` is
`(T[5] - Pmax) mod 256`, an unsigned 8-bit value, before it is
compared with the thresholds of the table. The two readings differ
only when `T[5] - Pmax` is 256 or more (for example `T[5]` = 200
and `Pmax` = -100 give 300, which the original treats as 44 and
answers with PA low nibble 5 and effective maximum `T[5] - 44`).
With targets in their real range (52..78) and any `Pmax` the
difference stays below 256 and the table as written there is right.

### 9.2 `phy_get_most_tpw()`

Observed at 0x400d423c..0x400d425b.

- If the limit changed flag equals 1 (exactly 1, not merely non-zero):
  return the effective maximum TX power.
- Otherwise: return byte 14 of the board parameter block (the first
  entry of the target TX power table, init data byte 44).

Either byte is returned zero-extended (0..255); the consumer declares
the result `int8_t` and so sees its low 8 bits. No hardware access.

**Meaning (not normative).**

- **Known** from CedarMAC's source: the argument and the result are
  in 0.25 dBm, and the MAC reads the result back after setting a
  limit because the PHY rounds the request to what it can produce
  (the target of the highest level that fits, or one of the reduced
  PA settings).
- Before any limit was set the answer is the board's top target
  power, 78 = 19.5 dBm with default init data (**Known** arithmetic).
- "Exactly 1": the flag is only ever written as 1 by this library,
  so the distinction matters only for a hybrid build that copies
  state bytes around (**Known** from the steps).
- The internal channel-14 filter procedure
  (`spec/channel_change.md` 9) calls 9.1 too, so after the first
  channel change with channel-14 handling enabled the flag is set and
  9.2 reports the effective maximum (**Known** from the call graph).

## 10. RX sensitivity: `set_rx_sense(dbm)`

Observed at 0x400d1d74..0x400d2013. Also called by the noise floor
setter (`spec/channel_change.md` 7.1 step 4) with the stored CCA
threshold correction, whenever that is non-zero.

`s` = the low 8 bits of the argument as int8_t (-128..127).

1. CCA threshold correction <- `s`.
2. Read `NF` once. `n = ((value >> 5) & 0x3ff) - 1024` (-1024..-1).
   `h = (n + 1) / 2`, dividing with truncation toward zero (`n + 1`
   is never positive, so this rounds up: -3 gives -1, -2 gives 0).
3. `t = 2*s - h` (range -256..765). `u = 4*s + 1024` (range
   512..1532).
4. Eight field updates, in this order, each one read and one write.
   Each field takes its default value when `s` is 0 or the condition
   in the third column holds, and the computed value otherwise:

   | # | Field | Default when `s == 0` or | Default | Otherwise |
   |--:|-------|--------------------------|--------:|-----------|
   | 1 | `AGC_A[23:16]` | `t <= 18` | 18 | `t & 0xff` |
   | 2 | `SNS_A[31:23]` | `t <= 12` | 12 | `t & 0x1ff` |
   | 3 | `SNS_B[31:23]` | `t <= 2` | 2 | `t & 0x1ff` |
   | 4 | `SNS_C[9:0]` | `u <= 680` | 680 | `u & 0x3ff` |
   | 5 | `SNS_C[19:10]` | `u <= 654` | 654 | `u & 0x3ff` |
   | 6 | `SNS_C[29:20]` | `u <= 680` | 680 | `u & 0x3ff` |
   | 7 | `SNS_D[7:0]` | `t <= -2` | 254 | `t & 0xff` |
   | 8 | `SNS_E[23:16]` | `t <= 32` | 32 | `t & 0xff` |

   Comparisons are signed. Updates 4, 5 and 6 are three separate
   read-modify-writes of `SNS_C`.

Nothing else is read or written; no return value.

Oddities, as observed:

- The 8-bit fields take `t` modulo 256, so a `t` above 127 is
  stored as a negative number if the hardware reads the field as
  signed (and a `t` above 255 wraps completely). `t` exceeds 127
  for example with `s` = -40 and a noise floor of -106.75 dBm.
- `AGC_A[23:16]` is also written by `enable_wifi_agc` (always
  0x0c) and `disable_wifi_agc` (0x7f), `spec/channel_change.md` 2.
  A channel change calls the noise floor setter before it re-enables
  the AGC, so the value of update 1 is replaced by 0x0c at the end of
  every channel change, and the default here (18) is not the value
  (12) the AGC procedures use.
- With `s` = 0 everything is set to its default once, and the noise
  floor setter no longer calls this procedure.

**Meaning (not normative).**

- **Known** from CedarMAC's source: the argument is a level in dBm
  (`radio_phy_sense(int8_t dbm)` passes it straight through), used by
  its optional ESP-IDF API layer.
- `u = 4*s + 1024`, masked to 10 bits, is `4*s` as a 10-bit two's
  complement number: the level `s` in 0.25 dBm, the format of the
  noise floor field (**Known** arithmetic). The defaults 680 and 654
  are -344 and -370 in that format: -86 dBm and -92.5 dBm. So
  updates 4 to 6 set three absolute thresholds to `s` dBm, but never
  below their defaults: 4 and 6 follow `s` only above -86 dBm, 5
  only above -92.5 dBm (**Known** arithmetic). **Likely** these are
  the energy-detect / CCA and signal-detect levels of the three
  receivers (OFDM, 802.11b, and a third), which is why the state
  variable is called a CCA threshold correction in
  `spec/state.md`.
- `t = 2*s - h`: `h` is the noise floor in force in 0.5 dBm (half
  of the 0.25 dBm field, rounded), and `2*s` the requested level in
  0.5 dBm, so `t` is the requested level expressed as a distance
  above the noise floor, in 0.5 dB steps (**Known** arithmetic).
  Updates 1, 2, 3, 7 and 8 are therefore thresholds relative to the
  noise floor, with defaults 9, 6, 1, -1 and 16 dB, raised to the
  requested distance when that is larger (**Likely**). This is also
  why the noise floor setter re-applies the procedure: when the noise
  floor moves, the same absolute level is a different distance
  (**Likely**).
- Overall (**Likely**): "do not react to signals weaker than `s`
  dBm". Raising the thresholds trades range for immunity to distant
  co-channel traffic; `s` = 0 restores normal sensitivity.
- `SNS_A` and `SNS_B` have 9-bit fields at [31:23] and `SNS_D`,
  `SNS_E`, `AGC_A` 8-bit ones; which detector each belongs to is
  not known (**Guess**: packet-detect and signal-drop thresholds of
  the OFDM and 802.11b receivers). A second routine in the original
  (observed at 0x400d4284..0x400d4303, not an entry point of the
  target firmware and not specified) writes `SNS_A`, `SNS_B` and
  `SNS_D` directly from one byte, which supports reading them as one
  family of sensitivity thresholds.
- Default of update 7, 254: -2 as a signed byte, -1 dB (**Known**
  arithmetic).

## Relation to other specifications

Points where this file confirms, extends or disagrees with others:

- `spec/rx_gain.md`, "RX sensitivity": the procedure is specified in
  section 10 here. It is reachable: CedarMAC's `radio_phy.c` calls
  `set_rx_sense` when built with its ESP-IDF API layer
  (`CONFIG_CEDARMAC_IDF_API`). After such a call the CCA threshold
  correction is non-zero and every noise floor set (channel change,
  noise check) runs section 10 again.
- `spec/state.md`, value ranges: the CCA threshold correction is
  then any int8_t, not only 0.
- `spec/tx_power.md` section 5: confirmed as the body of
  `phy_set_most_tpw`; `diff` is 8-bit (section 9.1 here).
- `spec/channel_change.md` 6 and 7.1: used as they are; traces of
  sections 1.2 and 4 here agree with them.
- `spec/interface.md` section 2.3: the four Bluetooth-glue functions
  it leaves open are sections 4 and 5 here (and
  `spec/channel_change.md` 6). Its notes on `noise_check_loop`,
  `read_hw_noisefloor`, `phy_wifi_enable_set`,
  `phy_disable_low_rate` and the watchdog functions agree with what
  is specified here; the smoothing of the noise check is asymmetric
  (section 1.2 step 8), not a plain 3:1 average.
- `spec/glossary.md` 1.4: 0x3ff5d044 and 0x3ff5d050 are `NGATE` and
  `NARM` here; 0x3ff5d03c and 0x3ff5d040 are `WDR` and `WDI`.

## Open points

- What each sensitivity register controls (section 10) is inferred
  only from arithmetic. Whether the hardware reads the 8-bit fields
  as signed decides how the wrap-around oddity behaves on the air.
- The alternate noise mapping flag (0x3ffb004e) has no writer in this
  library. If another binary in a target image writes it, that
  binary links against the original's symbol and a hybrid build has
  to keep the variable where it is.
- The time base of 0x60033c00 (microseconds is **Likely**) fixes the
  real length of the wait in 4.1.
- Not yet compared by `analysis/emu/compare.py`; checked against
  traces of the original only.
