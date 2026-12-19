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
calibration data format (`spec/cal_data.md`, pending) stays fixed.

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
| 81 | int8_t | current channel | channel change 1 |
| 82 | uint8_t | 40 MHz mode flag | bandwidth 1 |
| 83 | int8_t | current bandwidth configuration | channel change 1 |
| 84 | uint8_t[4] | filter capacitor codes `F[0..3]` | bandwidth 3 |
| 90 | uint8_t[6] | calibrated target power per level | tx power 1 |
| 96 | int8_t[4][6] | TX attenuation, anchor x level | tx power 3 |
| 176 | uint8_t | RX gain maximum (table entries minus 1) | rx gain |
| 182 | int16_t | tracking: accumulated attenuation correction | tx power 7 |
| 184 | int8_t | tracking: correction power | tx power 7 |
| 188 | uint16_t[2] | calibrated analogue gain: PA code, baseband gain | tx power 5 |

## Board parameter block

94 bytes at 0x3ffb01a8, filled from init data (`spec/init_data.md`).
Fields specified so far:

| Offset | Type | Meaning |
|-------:|------|---------|
| 1 | uint8_t | crystal select, resolved to 0..2 |
| 2 | int8_t[3] | RX gain compensation `C[g]` |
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

## RX DC tables

| Address | Type | Meaning |
|---------|------|---------|
| 0x3ffb0120 | uint32_t[34] | RF DC words: entries 9..19 per RF gain, entries 20..33 per channel 1..14 |
| 0x3ffb0218 | uint32_t[4] | baseband DC words |
| 0x3ffb0012 | uint8_t | `n_bb` of `spec/rx_gain.md` |
| 0x3ffb001d | uint8_t | RF gain setting for the top entries |

## Single variables

Addresses in the reference ELF. "Size" is the storage size in bytes.
Booleans are one byte, zero or non-zero.

| Address | Type | Meaning | Size |
|---------|------|---------|-----:|
| 0x3ffb0000 | int8_t | channel-14 maximum TX power | 1 |
| 0x3ffb0001 | int8_t | normal maximum TX power | 1 |
| 0x3ffb0002 | int8_t | maximum TX power Pmax | 1 |
| 0x3ffb0008 | uint16_t[2] | current analogue gain: PA code, baseband gain | 4 |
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
analogue gain pair (PA code 0x5f, baseband gain 0x120), `n_bb` 22, RF gain setting
0x5c.

## Using this from a hybrid build

The portable code keeps its own state structure. A hybrid shim copies
the values in from these locations before calling an entry point and
copies changed values back afterwards, so that the original's later
code (tracking, sleep, calibration data export) sees them.

Copy-back must not disturb anything the entry point did not change: a
byte that was imported and not modified is written back with exactly
the value it had (a flag stored as 0x9c stays 0x9c). Flags the entry
point sets or clears are written as 1 or 0.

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
| CCA threshold correction | 0 (only the unreachable RX sensitivity procedure sets it; `spec/rx_gain.md`) |
| current PA code | any; see `spec/tx_power.md` section 9 |
