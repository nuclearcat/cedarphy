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

Addresses in the reference ELF, to be filled in as each is needed by
the shim: frequency offset, applied frequency correction, the
skip-power-detect-once flag, software-retune-in-progress,
hold-Wi-Fi-channel, keep-hardware-switching-off, Wi-Fi-channels-only,
channel-14 filter enable, initialised and re-entry flags, CCA threshold
correction, the 20-byte channel data image and its 11-entry source map,
and the two maximum-TX-power values.
