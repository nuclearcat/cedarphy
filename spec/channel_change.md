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
| `AGC_B` | 0x3ff5c030 | [5:4]; bit 8 (ROM-table entries 0..3 only) |
| `AGC_C` | 0x3ff5c038 | bit 26 |
| `AGC_D` | 0x3ff5c080 | bit 0 |
| `AGC_E` | 0x3ff5c07c | [23:16] |
| `BBSEL` | 0x3ff5d008 | bit 29: selects hardware-driven retune |
| `FSW`  | 0x3ff4e0c4 | [7:0] channel code, bit 8 start, [19:16], [23:20], bit 25 hardware switching off, [28:27] mode, bit 31 done |
| `FST`  | 0x3ff4e168 | bit 31: hardware frequency switch busy |

Field meanings are inferred from use and are provisional.

**Meaning (not normative).** Register by register, with confidence
labels, in `spec/glossary.md` section 1. In short: `BBRST` is the
baseband reset (**Likely**); `AGC_A..AGC_E` belong to the receiver's
gain control and detection logic (**Likely**); `FSW` and `FST` are the
control and status words of the hardware channel-switch sequencer,
which replays a list of internal I2C writes for a channel
(**Likely**); `BBSEL` bit 29 says that the Bluetooth baseband currently
owns channel selection (**Likely**).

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

**Meaning (not normative).**

- *calibration-done flags*: **Likely** one bit per init-time
  calibration step, set when its result is in the saved block, so that
  a wake from sleep or a boot with stored calibration data can skip the
  step. Bit 4 means the frequency memory holds a calibrated record for
  every channel; while it is clear the only way to tune is the slow ROM
  routine that calibrates the VCO on the spot.
- *frequency offset*: **Likely** crystal error correction in units of
  1/1024 MHz (about 1 kHz) at the carrier, supplied by the MAC from its
  carrier-offset estimate or forced from init data.
- *skip-power-detect-once*: **Likely** the power detector sample taken
  around a retune is not trustworthy, so the next TX power tracking
  pass discards one.
- *software retune in progress*, *hold Wi-Fi channel*, *keep hardware
  switching off*: **Likely** coexistence interlocks. The first stops
  the background capacitor tracking from touching the sequencer while a
  retune steps it; the other two are set when Bluetooth-side code pins
  the radio to the Wi-Fi channel and must not have hardware hopping
  re-enabled behind its back.
- *initialised, re-entry*: **Likely** together they mean "waking up,
  hardware tables still valid", in which case the gain memory and the
  digital gain registers kept their contents and need no rewrite.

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

**Meaning (not normative).** The name: **Guess** "chip v7" is the
vendor's internal generation number of this radio; "nomac" says this
variant leaves stopping and restarting the MAC to the caller (CedarMAC
does that itself around the call).

- Step 1: 0x60033c00 is **Likely** a free-running microsecond counter
  in the MAC block (the library uses it for timeouts elsewhere). Here
  the value is discarded: a time stamp left over from timing code. It
  has no hardware effect, but it is a bus access and so appears in
  traces.
- Steps 2 and 11 bracket everything so the receiver cannot react to
  the transient (**Likely**).
- Steps 3 and 8: the retune and the memory writes are multi-access
  sequences on shared registers (**Likely**).
- Step 5: values 4 and above are a way for internal callers to retune
  without touching the bandwidth (**Known** from the logic; the
  library's own noise calibration passes 10).
- Step 6 passes the raw argument, so with "keep" the spur code sees a
  value >= 2 and assumes the 40 MHz half-bandwidth. **Guess**: an
  oversight in the original that is harmless because the "keep" form
  is only used internally before spur sources matter.
- Step 9 after step 8: the channel-14 filter path ends in the "set
  maximum TX power" procedure, which is long and takes its own
  protection; **Guess** that is why it sits outside the critical
  section.
- Step 10: **Likely** flushes baseband state from the old channel.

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

Neither function is in the ROM table; both are only called directly.
After the install, ROM-table entries 0 and 2 hold one routine and
entries 1 and 3 another, each a single read-modify-write of bit 8 of
`AGC_B` (`spec/init_entry.md`). (An earlier version of this section
said the two AGC functions were installed there; that was wrong.)

**Meaning (not normative).**

- `AGC_A[23:16]`: **Likely** a detection threshold; 0x7f is the largest
  positive signed byte, so "never", and 0x0c (12) is the working value
  (**Guess**: 12 dB above the noise floor).
- `AGC_B[5:4]`: **Likely** AGC run mode, 0 = stopped, 1 = running.
- `AGC_D` bit 0: **Likely** a hold that parks the receiver.
- `AGC_C` bit 26: **Guess** a restart request that latches the new
  mode; written on both paths and never cleared by software.
- The order is deliberate (**Likely**): on disable the threshold is
  raised first, so nothing new is detected while the loop is being
  stopped; on enable the hold is released first and the threshold is
  restored after the loop runs again.
- ROM-table entries 0..3: the ROM has a short pair acting on bit 29 of
  `AGC_B` and a long pair that also touches bit 29 of 0x3ff5c038; the
  library replaces all four with one pair acting on bit 8 of `AGC_B`
  (**Known**). What bit 8 does is a **Guess**: a receiver hold used
  while the MAC is being protected (`spec/init_entry.md`).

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

**Meaning (not normative).**

- `c = 12 + 5*(channel-1)`: **Known** the channel centre in MHz above
  2400 (channel 1 is 2412 MHz, channels are 5 MHz apart, channel 14 is
  2484 MHz). `f` is the same in absolute MHz; 0x96c = 2412,
  0x9b4 = 2484.
- The ROM fallback (flag bit 4 clear) **Likely** computes the divider
  and runs a full VCO calibration for the one frequency. It is used
  during init before the frequency memory exists.
- Step 2 and 3: **Likely** if Bluetooth is not driving the radio
  (`BBSEL` bit 29 = 0) the software fires the sequencer itself; if it
  is, the software waits for any hop in progress to finish, puts the
  Wi-Fi channel's data in place and writes the channel code, and the
  sequencer applies it when the coexistence hardware next gives the
  radio to Wi-Fi.
- `FSW[7:0] <- 2*c`: **Likely** the channel code sits in bits [7:1].
  **Guess**: bit 0 distinguishes a TX from an RX entry for Bluetooth.
- The busy-wait on `FST` has no timeout (**Known** from the steps); a
  stuck sequencer would hang here.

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

**Meaning (not normative).** All **Likely** unless marked.

- Steps 2 and 12: `FSW[19:16]` and `FSW[23:20]` are sequencer timing
  fields (**Guess**: settle delays used when the baseband triggers a
  hop). They are zeroed while software single-steps the sequencer and
  put back afterwards.
- Step 5 and 13: `FSW[28:27]` = 2 selects "Wi-Fi channel" mode, in
  which each I2C step takes its data byte from the channel data
  registers instead of straight from the frequency memory. 0 is the
  normal, memory-driven mode. (**Likely**)
- Step 7: the crystal correction is applied to the stored divider words
  before the record is copied out in step 8, so the copy is already
  corrected. (**Likely**)
- Step 10.1: bit 8 is "go"; the 2 us delay gives the hardware time to
  clear the done flag from the previous run. (**Likely**)
- Step 10.2: bit 31 is "done". The alternative exit (bit 8 read back as
  0) covers hardware that clears the request itself. (**Likely**)
- Step 10.3: 40 us is the PLL settling time allowed before the VCO
  comparator is read (**Guess**: a few loop time constants).
- Step 10.4 and 10.5: the VCO's switched-capacitor code found at init
  goes stale as the chip warms up. The comparator says in which
  direction the tuning voltage has left its comfortable window; one
  capacitor step is taken and the sequence is run again with the new
  code. Stopping on a sign reversal prevents hunting between two
  adjacent codes. Twelve passes bound the time: twelve steps is far
  more drift than temperature produces between two channel changes.
  (**Likely**)
- The whole loop costs about 45 us per pass plus the register traffic.
  (**Known** arithmetic from the delays)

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

**Meaning (not normative).** All **Likely**.

- "Off" first waits until no hardware-triggered switch is running
  (`FST` bit 31 = 0), or until it sees that software itself has a
  request pending (bit 8), then sets the inhibit bit 25 and withdraws
  any pending request. The 2 us delay lets an I2C transfer that had
  just started finish. (**Likely**)
- "On" clears the inhibit unless Bluetooth-side code asked for it to
  stay. (**Likely**)
- `AGC_E[23:16] <- 0x9c`: 0x9c is -100 as a signed byte. **Guess**: a
  receiver level (dBm) that some path with hardware switching off
  changes and that must be back at -100 for normal operation.
- These two are exported because `librtc.a` and the internal I2C
  write path also need to stop the sequencer before they use the same
  I2C masters by hand. (**Likely**)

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

**Meaning (not normative).** Each step moves one calibrated quantity
to its value for the new channel (**Likely**). Steps 2 and 5 are
skipped on wake-up because the gain memory and the gain registers keep
their contents through modem sleep and the PHY wakes on the channel it
slept on (**Likely**).

### 7.1 Set noise floor (ROM-table entry 33, replaced)

Observed at 0x400808bc..0x4008091d. Input: `noise`, int16_t, in units of
0.25 dBm.

1. Clamp `noise` to -392..-352 (-98..-88 dBm). Anything above -352
   becomes -352.
2. Register 0x3ff5c018: `[14:5] <- noise` as a 10-bit two's-complement
   value.
3. Same register: bit 4 <- 1.
4. If the CCA threshold correction (int8_t state, default 0) is non-zero:
   apply RX sensitivity with that value (`spec/runtime.md` section 10,
   with the correction sign-extended as its argument).

**Meaning (not normative).**

- The noise floor is the reference from which the receiver derives its
  detection and CCA levels, and from which RSSI is reported
  (**Likely**).
- -352..-392 in 0.25 dBm is -88..-98 dBm (**Known** arithmetic).
  Thermal noise in 20 MHz is -101 dBm; with a noise figure of a few dB
  a healthy receiver reads about -96 dBm (CedarMAC's notes report -96
  on this board). The clamp keeps a bad measurement, taken while
  another station was transmitting, from desensitising the receiver by
  more than 10 dB (**Likely**).
- Bit 4: **Likely** "use the software value" as opposed to the
  hardware's running estimate.
- The field holds 10 bits, so -352 is stored as 0x2a0 (**Known**).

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

**Meaning (not normative).**

- The front end's gain varies a little over the band, so the board
  designer gives one correction per third of the band; the default
  init data has -4, -4, -2 (**Known** from the public default table,
  bytes 32..34).
- The three registers are **Likely** the same RSSI/gain offset for
  three receivers: OFDM, 802.11b and Bluetooth.
- Units: **Guess** 0.25 dB, in which case the defaults are -1 and
  -0.5 dB and the constant 18 is 4.5 dB. With the default Bluetooth
  offset of 24 the third register gets `C[g] + 6`.
- The `offset` argument: **Likely** lets a mode that deliberately
  detunes the receive front end (to survive a strong blocker) tell the
  baseband how much gain it gave up. The channel path always passes 0.

### 7.3 TX capacitor registers (ROM-table entry 91, replaced)

Observed at 0x40082e7c..0x40082efa. Inputs: twelve stored bytes `P`
(from TX capacitor calibration at init), `channel`.

Group `g = channel div 4` (channels 1..3, 4..7, 8..11, 12..14). Three
values `d[i] = P[3*g + i]`, i = 0..2.

Internal I2C block 0x6b, host 2, through ROM-table entry 40:

1. register 1 <- `d[0] | 0x60`
2. register 2 <- `(d[2] << 4) | d[1]`, truncated to 8 bits

**Meaning (not normative).**

- Block 0x6b is **Likely** the RF transmitter. The three values are
  tuning-capacitor codes of its output network, found at init by
  maximising the detected power of a test tone (`rom_rfcal_txcap` is
  the ROM name of that calibration).
- Groups of four channels: the network is broad, so one setting per
  20 MHz is enough (**Likely**). The calibration measures three
  frequencies and copies the third group's result to the fourth
  (**Likely**).
- `0x60`: **Likely** two fixed configuration bits (6 and 5) of
  register 1 that must be kept set while the low nibble is replaced.
- Register 2 packs two codes: low nibble `d[1]`, bits [6:4] `d[2]`
  (**Likely**; init writes these as a 4-bit and a 3-bit field).

### 7.4 Interpolation across channels (ROM-table entry 90, replaced)

Observed at 0x40081e20..0x40081ea0. Used by the gain procedures.

Inputs: four int8_t anchor values `d[0..3]`, valid at channels 1, 6, 11
and 14; `channel`. Output: int8_t, linear in frequency between anchors.

- channel 1..6: `d[0] + (d[1]-d[0]) * (channel-1) / 5`
- channel 7..11: `d[1] + (d[2]-d[1]) * (channel-6) / 5`
- channel 12..13: `d[2] + (d[3]-d[2]) * (channel-11) * 5 / 22`
- channel 14 and above: `d[3]`

Integer division truncating toward zero.

**Meaning (not normative).**

- Anchors at channels 1, 6, 11 and 14 are 2412, 2437, 2462 and
  2484 MHz (**Known**). TX calibration is run on those four channels
  only and everything between is interpolated (**Likely**).
- `/ 5`: five channels between anchors, 25 MHz (**Known**).
- `* 5 / 22`: channel 14 is 22 MHz above channel 11, and channels 12
  and 13 are 5 and 10 MHz above it, so the weight is
  `5 * (channel - 11) / 22` (**Known** arithmetic).

## 8. Baseband reset

Observed at 0x400d66c4..0x400d66f6.

1. `BBRST` bit 0 <- 1
2. delay 1 us
3. `BBRST` bit 0 <- 0

**Meaning (not normative).** `DPORT_WIFI_BB_CFG_REG` bit 0 is
**Likely** a level-sensitive reset of the baseband digital logic. One
microsecond is 80 cycles of the 80 MHz baseband clock, ample for a
synchronous reset. Register contents survive it (the settings written
earlier in the channel change are still in force afterwards); only
state machines and filter history are cleared (**Likely**).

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

**Meaning (not normative).**

- **Known** (regulatory): channel 14 exists only in Japan, is limited
  to 802.11b (DSSS/CCK) and has a tighter transmit spectral mask than
  channels 1..13.
- 0x3ff5c400 `[14:13]`: **Likely** selects the digital TX pulse-shaping
  filter, 1 = the narrow channel-14 shape, 3 = normal.
- I2C registers 3 and 4 of block 0x67 are **Likely** the capacitor
  codes of the analogue TX low-pass filter; a larger code is more
  capacitance and a lower corner. 76 and 78 are fixed, not calibrated.
  **Guess**: `F[0]` comes out near 64 on a typical chip (its formula
  spans about 38..88, see `spec/bandwidth.md`), so 78 is roughly a
  fifth more capacitance and a correspondingly narrower filter. With the filter on the two registers differ
  by 2; with it off they differ by 2 at 20 MHz and by 1 at 40 MHz, as
  the steps above give (**Guess**: two filter stages with staggered
  corners).
- The power ceilings: 48 is 12 dBm and 78 is 19.5 dBm (**Known**
  arithmetic). The lower ceiling keeps the PA linear enough to meet
  the channel-14 mask (**Likely**).
- The "40 MHz codes with the 20 MHz filter" oddity after configuration
  1 is **Guess** a latent defect in the original, invisible in
  practice because configuration 1 is not used together with leaving
  channel 14.
## Pending sub-procedures

None. Every step of a channel change is specified, down to ROM
functions that are kept and used as they are.
