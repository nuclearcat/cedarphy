# State shared with the original library (hybrid builds)

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.

## Why this exists

In milestones M1 and M2 the original library still performs
initialisation and calibration, and our code takes over individual
entry points. Our code then needs values the original computed at init:
filter capacitor codes, TX capacitor values, the noise floor, flags.
Those live in the original's global variables.

So for hybrid builds the layout of that state is an interface between
two binaries, and is recorded here as offsets. A standalone build (M3
onwards) owns its state and is free to lay it out differently; only the
calibration data format (`spec/cal_data.md`) stays fixed.

The original's variable names are needed to link against it in a
hybrid build. They appear only in the hybrid shim source, not in specs
or in the portable implementation. Here the blocks are identified by
address in the reference ELF.

## Saved calibration block

196 bytes at 0x3ffb0058. Fields specified so far:

| Offset | Type | Meaning | Spec |
|-------:|------|---------|------|
| 0 | uint32_t | calibration-done flags; bit 4: per-channel synthesiser data prepared | channel change 4 |
| 4 | int16_t[4] | target power backoff anchors | tx power 1 |
| 12 | uint16_t[5][4] | TX DC table | tx power 8 |
| 52 | uint16_t[2] | TX IQ words | tx power 8 |
| 56 | uint16_t[4] | RX IQ words | rx gain |
| 64 | uint8_t[12] | TX capacitor values, 4 channel groups x 3 | channel change 7.3 |
| 78 | int16_t | RX noise floor, 0.25 dBm | channel change 7.1 |
| 80 | uint8_t | raw RC calibration code `r`, 0..63 (written by the measurement, read by nothing) | cal synth rc 4.1 |
| 81 | int8_t | current channel | channel change 1 |
| 82 | uint8_t | 40 MHz mode flag | bandwidth 1 |
| 83 | int8_t | current bandwidth configuration | channel change 1 |
| 84 | uint8_t[4] | filter capacitor codes `F[0..3]` | bandwidth 3 |
| 88 | uint8_t[2] | Bluetooth filter capacitor codes (the same value twice) | init baseband 2, cal synth rc 4.1 |
| 90 | uint8_t[6] | calibrated target power per level | tx power 1 |
| 96 | int8_t[4][6] | TX attenuation, anchor x level | tx power 3 |
| 176 | uint8_t | RX gain maximum (table entries minus 1) | rx gain |
| 178 | int16_t | smoothed noise estimate | runtime 1.2 |
| 180 | int16_t | tracking: error accumulator | tx tracking |
| 182 | int16_t | accumulated attenuation correction (written by the user backoff code, read by tracking) | tx power 7 |
| 184 | int8_t | tracking: correction power | tx power 7, tx tracking |
| 185 | int8_t | tracking: second running total of the same steps | tx tracking |
| 188 | uint16_t[2] | calibrated analogue gain: PA code, baseband gain | tx power 5 |


**Meaning (not normative).** This block is **Likely** everything the
library must not lose across modem sleep and wants to get back from
stored calibration data: results of the init-time calibrations plus
the few run-time settings that describe the radio's current state.

- Offset 0, the flags: **Likely** one bit per calibration step that
  has been completed. Bits seen besides bit 4 (none of them is
  normative yet): bit 3 = frequency memory reloaded from stored data;
  bit 13 = hardware channel sequencer programmed; bit 18 = TX
  capacitor tuning done; bit 21 = noise floor measured; bit 22 =
  supply voltage and temperature reference taken; bit 23 = RC filter
  calibration done.
- Offsets 4, 12, 52, 90, 96, 182, 184, 188: TX calibration results
  and tracking state; see the meaning notes in `spec/tx_power.md`.
- Offset 56, RX IQ words: **Likely** receive I/Q imbalance
  corrections, one per baseband gain range, 11 bits each.
- Offset 64: tuning-capacitor codes of the TX output network for four
  groups of channels (**Likely**).
- Offset 78: the noise floor in force, 0.25 dBm (**Likely**). Init
  measures it on channels 1, 6 and 11 and keeps the lowest reading;
  the periodic noise check then tracks it.
- Offsets 81..83: the tuned channel, whether the analogue filters are
  in 40 MHz mode, and the bandwidth configuration (**Known** from
  use).
- Offset 84: `F[0]` and `F[2]` are transmit filter codes for 20 and
  40 MHz, `F[1]` and `F[3]` the receive filter codes (**Likely**;
  `spec/bandwidth.md` section 3).
- Offset 176: index of the last RX gain table entry (**Likely**).
- Gaps in the table are fields no specified procedure reads yet.
  **Likely** contents of some of them: offset
  178 the smoothed noise estimate of the periodic check. Offset 192
  is three fields written by the supply and temperature reference
  (**Known**, `spec/cal_tx_power.md` 4 and 8): 192 uint8_t
  temperature code at calibration, 193 int8_t supply correction
  (0.25 dB, 0 or negative), 194 uint16_t supply reading.

## Board parameter block

94 bytes at 0x3ffb01a8, filled from init data (`spec/init_data.md`).
Fields specified so far:

| Offset | Type | Meaning |
|-------:|------|---------|
| 0 | uint8_t | parameter version, copied from init data byte 0 |
| 1 | uint8_t | crystal select, resolved to 0..2 |
| 2 | int8_t[3] | RX gain compensation `C[g]` |
| 5 | int8_t[3] | second RX compensation: init data `P[32+g] + P[35+g]`, low 8 bits |
| 8 | int8_t[3] | third RX compensation: -30 in each |
| 11 | int8_t[3] | Bluetooth RX offset `B[g]` |
| 14 | uint8_t[6] | target TX power table (init data 44..49) |
| 20 | uint8_t[8] | per-rate level table `R[0..7]` (50..57) |
| 28 | uint8_t | 11b override enable (58) |
| 29 | uint8_t[2] | 11b power indexes (59..60) |
| 31 | uint8_t | regulatory limit mode (61) |
| 32 | uint8_t[14] | first 20 MHz limit table, channels 1..14 (62..75) |
| 46 | uint8_t[5] | first 40 MHz limit table (76..80) |
| 51 | uint8_t | power-detector option (81) |
| 52 | uint8_t[4] | second 40 MHz limit table (82..85) |
| 78 | uint8_t | forced frequency offset enable (105) |
| 79 | int8_t | forced frequency offset (106) |
| 80 | uint8_t[14] | second 20 MHz limit table, channels 1..14 (107..120) |
| 60, 62, 64 | uint16_t, uint8_t, uint16_t | spur source 1: numerator, denominator, enable mask |
| 66, 68, 70 | same | spur source 2 |
| 72, 74, 76 | same | spur source 3 |


The parse of `spec/init_data.md` writes offsets 0..55, the nine spur
fields and 78..93, all of them on every call (seen as stores in the
emulator). Offsets 0 and 5..10 have no reader in any run made so far
(init from stored data, full calibration, wake, close), but they are
part of what init writes: a hybrid build that takes the parse over
writes them back like the others, and the comparison harness compares
them. With ESP-IDF's default init data they hold 3; -20, -20, -18;
-30, -30, -30.

**Meaning (not normative).** A parsed, resolved copy of the init data:
the crystal selector is already 0..2 and the big-endian spur fields
are host-order words (**Known** from `spec/init_data.md`). Field
meanings are in the table added to `spec/init_data.md`.

## RX DC tables

| Address | Type | Meaning |
|---------|------|---------|
| 0x3ffb0120 | uint32_t[34] | RF DC words: entries 0..8 per Bluetooth RF gain, entries 9..19 per Wi-Fi RF gain (9..17 written at init), entries 20..33 per channel 1..14 |
| 0x3ffb0218 | uint32_t[4] | baseband DC words |
| 0x3ffb0012 | uint8_t | `n_bb` of `spec/rx_gain.md` |
| 0x3ffb001d | uint8_t | RF gain setting for the top entries |


**Meaning (not normative).**

- The receiver has a DC offset that depends on the analogue gain in
  use, so calibration measures a correction for every gain setting and
  the gain table carries it along (**Likely**; standard for a
  direct-conversion receiver).
- An "RF DC word" packs two 9-bit corrections for the RF stage: the
  value for the word of parallel bus 2 in the high half and the value
  for the word of bus 3 in the low half (**Known**,
  `spec/cal_rx.md` 0; **Guess** that bus 2 is the in-phase arm); a
  "baseband DC word" the same for the baseband stage.
  256 is the neutral value (**Likely**: the Bluetooth entries use 256
  where Wi-Fi uses a measured value, `spec/rx_gain.md`).
- Entries 9..19 by RF gain and 20..33 by channel: at the highest RF
  gain the offset depends noticeably on the LO frequency, so it is
  measured per channel; at lower gains one value per gain suffices
  (**Likely**). Entries 0..8 are the Bluetooth RF gain set (**Known**,
  `spec/cal_rx.md` 3.3). Of the Wi-Fi RF gain entries init writes
  9..17 (nine RF gain settings); 18 and 19 stay 0. With twelve
  settings the twelfth would land on index 20, which is channel 1's
  word and is overwritten by the per-channel pass.
- `n_bb` = 22 and RF gain setting 0x5c: the top 24 table entries all
  use the highest RF gain, 0x5c, and differ only in baseband gain
  (**Known** from `spec/rx_gain.md`).

## Single variables

Addresses in the reference ELF. "Size" is the storage size in bytes.
Booleans are one byte, zero or non-zero.

| Address | Type | Meaning | Size |
|---------|------|---------|-----:|
| 0x3ffb0000 | int8_t | channel-14 maximum TX power | 1 |
| 0x3ffb0001 | int8_t | normal maximum TX power | 1 |
| 0x3ffb0002 | int8_t | maximum TX power Pmax | 1 |
| 0x3ffb0008 | uint16_t[2] | current analogue gain: PA code, baseband gain | 4 |
| 0x3ffb002c | uint8_t | transmit filter corner parameter for 40 MHz, `P40` (`spec/init_baseband.md` 2) | 1 |
| 0x3ffb002d | uint8_t | transmit filter corner parameter for 20 MHz, `P20` | 1 |
| 0x3ffb002e | uint8_t | calibration tone attenuation start, initially 60 (`spec/cal_tx_power.md` 3 and 5) | 1 |
| 0x3ffb003e | int8_t | CCA threshold correction | 1 |
| 0x3ffb0040 | uint8_t | long range flag | 1 |
| 0x3ffb0041 | uint8_t | channel-14 filter handling enabled | 1 |
| 0x3ffb0042 | uint8_t | re-entry | 1 |
| 0x3ffb0043 | uint8_t | keep hardware switching off | 1 |
| 0x3ffb0044 | uint8_t | initialised | 1 |
| 0x3ffb0045 | uint8_t | floor level M | 1 |
| 0x3ffb0046 | int16_t | user backoff | 2 |
| 0x3ffb0048 | uint8_t | limit changed flag | 1 |
| 0x3ffb0049 | uint8_t | tracking disabled flag | 1 |
| 0x3ffb0250 | int8_t | effective maximum TX power | 1 |
| 0x3ffb0255 | uint8_t | gain forced flag | 1 |
| 0x3ffb0257 | uint8_t | skip-power-detect-once flag | 1 |
| 0x3ffb025e | int8_t | supply-voltage offset | 1 |
| 0x3ffb0264 | uint8_t[17] | level per rate class IDX[0..16] | 17 |
| 0x3ffb0278 | int8_t[8] | slot gains GT[0..7] | 8 |
| 0x3ffb0280 | uint8_t[17] | target power per rate class TP[0..16] | 17 |
| 0x3ffb02a2 | int16_t | applied frequency correction | 2 |
| 0x3ffb02a5 | uint8_t | software retune in progress | 1 |
| 0x3ffb02a6 | uint8_t | hold Wi-Fi channel | 1 |
| 0x3ffb02a7 | uint8_t | Wi-Fi channels only | 1 |
| 0x3ffb02a8 | int16_t | frequency offset | 2 |
| 0x3ffb02ac | uint8_t[20] | channel data image D[0..19] | 20 |
| 0x3ffb02c0 | uint8_t[11] | channel data source map S[0..10] | 11 |

Initial values that are not zero (from the library's data image):
channel-14 maximum TX power 48, normal maximum and `Pmax` 78,
analogue gain pair (PA code 0x5f, baseband gain 0x120), `P40` 195,
`P20` 95, `n_bb` 22, RF gain setting
0x5c.


**Meaning (not normative).**

- 48 = 12 dBm, 78 = 19.5 dBm (**Known** arithmetic). 78 is the
  highest entry of the default target table, i.e. "no extra ceiling".
- PA code 0x5f with baseband gain 0x120 is the reference point of the
  PA gain table, gain 0 (**Known** from `spec/tx_power.md` section 9).
- Supply-voltage offset: 0.25 dB, added to all targets
  (`spec/tx_power.md` 1). **Known**: nothing in the library writes
  it, so it stays 0; the correction measured at init for a low 3.3 V
  rail is kept in the saved block at offset 193 instead
  (`spec/cal_tx_power.md` 4).
- User backoff: **Likely** 0.25 dB, set through a vendor API that
  lowers all targets.
- "Applied frequency correction" and "frequency offset": the offset is
  what the caller asked for (units of 1/1024 MHz, **Likely**); the
  applied value is the same converted to divider units, remembered so
  that only the difference is added next time (**Known** from
  `spec/synthesiser.md` section 5).
- The three one-byte interlocks at 0x3ffb02a5..0x3ffb02a7 belong to
  Wi-Fi/Bluetooth coexistence (**Likely**; `spec/channel_change.md`).
- `IDX`, `GT`, `TP`: outputs of the per-channel TX gain procedure,
  kept because the tracking loop reads them between channel changes
  (**Likely**).


## Variables specified in other files

`spec/runtime.md` and `spec/tx_tracking.md` each have a "State"
section listing the further single variables their procedures use,
with addresses, types and initial values. Those tables are part of the
shared state for a hybrid build in the same way as the ones here.

## Using this from a hybrid build

The portable code keeps its own state structure. A hybrid shim copies
the values in from these locations before calling an entry point and
copies changed values back afterwards, so that the original's later
code (tracking, sleep, calibration data export) sees them.

Copy-back must not disturb anything the entry point did not change: a
byte that was imported and not modified is written back with exactly
the value it had (a flag stored as 0x9c stays 0x9c). Flags the entry
point sets or clears are written as 1 or 0.


**Meaning (not normative).** The copy-in, run, copy-out scheme exists
only because two implementations share one radio during the
transition. The rule about writing back untouched bytes unchanged
protects against the original using a "boolean" byte as a counter or
bit set somewhere that has not been specified yet (**Guess**; no such
case is known).

## Value ranges

The original does not check these; outside them it reads past its own
tables. An implementation may do anything memory-safe there, and the
comparison harness only generates values inside them.

| Item | Range |
|------|-------|
| current channel, channel arguments | 1..14 |
| bandwidth configuration (stored) | 0..3 |
| per-rate levels, 11b power index, floor level `M` | 0..5 |
| limit mode | 0, 2 or 3 |
| channel data source map entries | 0..27 |
| `n_bb` | 0..28, and `n_bb + 2 <=` RX gain maximum `+ 1` |
| CCA threshold correction | any int8_t (`set_rx_sense` sets it; `spec/runtime.md` 10) |
| current PA code | any; see `spec/tx_power.md` section 9 |

## Additions from the init work

- Saved block offset 120, `uint8_t[9]`: Bluetooth PA code per level.
  Offset 129, `int8_t[9]`: Bluetooth digital attenuation per level.
  Each array has nine bytes of storage, of which the first eight
  (120..127, 129..136) are used and recomputed on every boot
  (`spec/init_baseband.md` 4). Bytes 128 and 137 are never read or
  written one by one; they only travel with the whole block in the
  restore and copy-out of `spec/cal_data.md` (checked in the
  emulator: no access to them in an init from stored data or in a
  full calibration other than those two block copies).
- `n_bb` and the RF gain setting for the top entries are 28 and 0x50
  after init, not their link-time values 22 and 0x5c.
