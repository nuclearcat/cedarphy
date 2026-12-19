# TX power tables and per-channel digital gain

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Conventions as in `spec/channel_change.md`. Powers and gains are in
units of 0.25 dB unless stated.

Status: the procedures a channel change runs are specified. Where the
stored calibration inputs come from (TX power calibration at init) and
the background tracking loop are not.

## Model

There are six **power levels**, 0 (highest) to 5 (lowest). The board's
init data gives a target power for each (`spec/init_data.md`, bytes
44..49) and, for each rate group, which level it uses (bytes 50..57).

There are 17 **rate classes**, indexed 0..16. Classes 0..7 and 8..15
both take their level from the per-rate table entry `i mod 8`; class 16
takes the 802.11b override. The hardware is told, per rate, which of
eight **gain slots** to use, and each slot holds a digital gain. Slots
0..5 belong to the six levels; slot 6 is a second copy of level 5 for
classes 8..15; slot 7 is for class 16.

Which class is which 802.11 rate is not established here; the register
layout in section 6 is.

## Inputs

From init data, via the board parameter block: target table, per-rate
level table `R[0..7]`, 11b override (enable, value), limit mode and
limit tables.

From the saved calibration block (`spec/state.md`; offsets are in that
block):

| Offset | Type | Meaning |
|-------:|------|---------|
| 4 | int16_t[4] | target power backoff at channels 1, 6, 11, 14 (low byte used) |
| 12 | uint16_t[5][4] | TX DC table: four words for each baseband gain index 0..4 |
| 52 | uint16_t[2] | TX IQ words: [0] for baseband gain index 0..3, [1] for index 4 |
| 90 | uint8_t[6] | calibrated target power per level |
| 96 | int8_t[4][6] | TX attenuation: for each anchor channel (1, 6, 11, 14), six levels |
| 182 | int16_t | tracking: accumulated attenuation correction |
| 184 | int8_t | tracking: correction power |
| 188 | uint16_t[2] | analogue gain as calibrated: [0] PA code, [1] baseband gain |

Other state: supply-voltage offset (int8_t), user backoff (int16_t, low
byte used), maximum power `Pmax` (int8_t), floor level `M` (uint8_t),
current analogue gain pair (PA code, baseband gain), "long range" flag,
"gain forced" flag, "tracking disabled" flag.

Outputs kept as state: level per class `IDX[0..16]`, target power per
class `TP[0..16]`, slot gains `GT[0..7]`.

## 1. Target power per level

Observed at 0x40082064..0x400820c8.

1. `b` = interpolation across channels (`spec/channel_change.md` 7.4)
   of the four backoff anchors at the current channel.
2. Call ROM-table entry 99 (`rom_target_power_add_backoff`) with
   (output `T[0..5]`, the six calibrated target powers, `b`).
3. For every level k = 0..5:
   `T[k] <- (T[k] + offset - (user backoff & 0xff)) mod 256`, where
   `offset` is the supply-voltage offset (both callers pass it) and
   only the low byte of the user backoff is used.

## 2. Level per rate class

Observed at 0x400823b0..0x40082425.

- `IDX[i] = max(R[i mod 8], M)` for i = 0..15
- `IDX[16] = max(o, M)` where `o` is the first 11b power index (init
  data byte 59) if the override enable (byte 58) is non-zero, else 0.
  The second index (byte 60) is not used on this path.

## 3. Per-channel digital gain

Observed at 0x40082680..0x40082915. Input: `channel`.

1. `T` = target power per level (section 1).
2. For each level k = 0..5: `G[k] = -interp(A[.][k], channel)`, where
   `A[j][k]` is the TX attenuation at anchor j and `interp` is the
   channel interpolation. `GT[k] <- G[k]`.
3. Compute `IDX` (section 2).
4. `GT[6] <- GT[5]`. `GT[7] <- GT[IDX[16]] + 6`.
5. `TP[i] <- T[IDX[i]]` for i = 0..16.
6. If the limit mode is 2 or 3, apply regulatory limits (section 4).
7. Write the per-rate slot selection (section 6, "normal").
8. Apply the gain table (section 7).

Returns 0.

## 4. Regulatory limits

Limits are level numbers: a limit of `n` means "no higher power than
level n". Values 0..5 name a level; values of 6 and more mean
`n - 5` dB below level 5.

### 4.1 Limits for a channel

Observed at 0x40082220..0x40082351. Output: `L0` (classes 0..7),
`L1` (class 16), `L2` (classes 8..15).

Let `a` be the first 20 MHz table, `c` the second 20 MHz table (both
indexed by channel 1..14), `w` the first 40 MHz table (5 bytes), `h`
the second (4 bytes). `n = channel - 3`.

Mode 2:

- `L0` = low nibble of `a[channel]`, `L1` = high nibble
- `L2`, for channels 3..11: nibble `n` of `w` (low nibble of
  `w[n div 2]` for even n, high for odd); otherwise 0

Mode 3, each value capped at 25:

- `L1 = a[channel]`, `L0 = c[channel]`
- `L2`, for channels 3..11: `w[n]` for n = 0..4, `h[n-5]` for
  n = 5..8; otherwise 0

Any other mode: all 0.

### 4.2 Applying them

1. Limits for `channel`.
2. If `channel` is 3 or 4 and the bandwidth configuration is 2: take
   `L0` and `L1` from the limits of `channel - 2`. If `channel` is
   10 or 11 and the configuration is 3: from `channel + 2`. (For 40 MHz
   the channel passed is the centre; this looks up the primary.)
3. For i = 0..15, with `lim = L0` for i < 8 and `L2` otherwise:
   - if `IDX[i] < lim`:
     - `lim < 6`: `IDX[i] <- lim`, `TP[i] <- T[lim]`
     - else, with `d = 4 * (lim - 5)`: `TP[i] <- T[5] - d`; for
       i < 8, `IDX[i] <- 5` and `GT[5] <- G[5] - d`; for i >= 8,
       `IDX[i] <- 6` and `GT[6] <- G[5] - d`
   - then, for i >= 8 only: if `IDX[i] == 5`, `IDX[i] <- 6`
4. Class 16: if `IDX[16] < L1`:
   - `L1 < 6`: `IDX[16] <- L1`, `TP[16] <- T[L1]`,
     `GT[7] <- G[L1] + 6`
   - else, with `d = 4 * (L1 - 5)`: `TP[16] <- T[5] - d`,
     `GT[7] <- G[5] + 6 - d`

All arithmetic is 8-bit. Step 3 runs in ascending i, so a later class
can overwrite `GT[5]` or `GT[6]` set by an earlier one.

## 5. Set the maximum TX power

Observed at 0x400d41f0..0x400d422a and 0x400804d8..0x40080687.
Input: `p`, int8_t.

1. `Pmax <- p`.
2. `T` = target power per level.
3. Comparisons here take `Pmax` as a signed 8-bit value and `T[]` as
   unsigned 8-bit values, both widened to int.
   If `Pmax < T[5]` (below the lowest level): "tracking disabled" <- 1.
   With `diff = T[5] - Pmax` pick a PA code:

   | `diff` | PA low nibble | effective maximum |
   |---------|--------------:|-------------------|
   | < 9  | 14 | `T[5] - 8` |
   | < 19 | 10 | `T[5] - 18` |
   | < 25 | 7  | `T[5] - 24` |
   | < 33 | 6  | `T[5] - 32` |
   | < 45 | 5  | `T[5] - 44` |
   | < 57 | 2  | `T[5] - 56` |
   | < 69 | 1  | `T[5] - 68` |
   | else | 0  | `T[5] - 92` |

   PA code <- (calibrated PA code & 0xf0) | nibble. `M <- 5`.
4. Otherwise: "tracking disabled" <- 0. `M` is the highest level whose
   target does not exceed `Pmax`: 5 if `Pmax < T[4]`, 4 if
   `Pmax < T[3]`, 3 if `Pmax < T[2]`, 2 if `Pmax < T[1]`, 1 if
   `Pmax < T[0]`, else 0. Effective maximum is `T[M]`.
   PA code <- (low byte of calibrated PA code) | 0x0f.
5. Store the PA code as current and write the analogue gain memory
   (section 8) with (PA code, current baseband gain).
6. Run per-channel digital gain (section 3) for the current channel.
7. Raise the "limit changed" flag.

The effective maximum is stored for reporting.

## 6. Per-rate slot selection registers

Observed at 0x40081ef4..0x40082051. Plain writes, no read-modify-write
except where stated. Each register holds eight 4-bit fields, field n at
bits `[4n+3:4n]`.

"Normal":

1. Registers 0x3ff4504c, 0x3ff45050, 0x3ff45054, 0x3ff45058 (q = 0..3):
   fields 0..3 hold `sel(8 + 2q)`, fields 4..7 hold `sel(9 + 2q)`,
   where `sel(r) = IDX[m[r - 8]]` and
   `m = {5, 3, 1, 0, 6, 4, 2, 0}`.
2. If "long range" is set: 0x3ff4504c `[31:16] <- 0x7777`;
   0x3ff45050 `[15:0] <- 0x7777` (read-modify-write).
3. Registers 0x3ff4505c, 0x3ff45060, 0x3ff45064, 0x3ff45068 (q = 0..3):
   fields 0..2 = `IDX[2q]`, field 3 = `IDX[2q + 8]`,
   fields 4..6 = `IDX[2q + 1]`, field 7 = `IDX[2q + 9]`.

"Fixed" (used elsewhere, when rate-dependent selection is turned off),
eight writes in this order: 0x3ff4506c <- 0xfedcba98; 0x3ff45070,
0x3ff45074, 0x3ff45078 <- 0xffffffff; 0x3ff4503c, 0x3ff45040,
0x3ff45044, 0x3ff45048 <- 0x77777777.

Slot 7 in the first group is what makes class 16 (and long range) use
`GT[7]`.

## 7. Apply the gain table

Observed at 0x400825c0..0x40082663.

1. `base = correction power - accumulated attenuation correction`
   (offsets 184 and 182).
2. `x = base + GT[5] + 20`.
3. Analogue gain selection (section 9) with `x` and a copy of the
   current analogue gain pair, Wi-Fi mode. It returns the adjusted `x'`
   and a new pair. The new pair is used in step 6.2 only; the stored
   current pair is not changed.
4. `delta = base - x'`, kept as a 16-bit value; `delta + GT[k]` is
   taken as a signed 16-bit value before clamping.
5. For k = 0..7: `DG[k] = clamp(delta + GT[k], -127, 30)`, through
   ROM-table entry 11 (value, 30, -127).
6. Unless "gain forced" is set:
   1. TX/RX force off, enter (below)
   2. write the analogue gain memory (section 8) with the new pair
   3. register 0x3ff46004 <- `DG[0..3]`, 0x3ff46008 <- `DG[4..7]`,
      one byte per slot, slot 0 in the low byte
   4. TX/RX force off, leave

TX/RX force off, register 0x3ff460a0 field `[11:8]`, observed at
0x400820fc..0x40082187:

- enter: `<- 8`, delay 1 us, `<- 0xa`, delay 1 us
- leave: `<- 2`, delay 1 us, `<- 0`, delay 1 us

## 8. Analogue gain memory

Observed at 0x400803f4..0x400804b8 and 0x4008006c..0x400800cc.
Inputs: PA code, baseband gain (both uint16_t).

1. Register 0x3ff46000 `[25:18] <- 110`.
2. Baseband gain index `g` (ROM-table entry 67, replaced): 0x20 -> 1,
   0xa0 -> 2, 0x120 -> 3, 0x30 -> 4, anything else -> 0.
3. `w[0..3]` = the TX DC words for `g`; `e` = TX IQ word [0] if
   `g < 4`, else [1].
4. `A = w[0] << 12 | w[1] << 3 | w[2] >> 6 | e << 21`
5. `B = w[3] << 17 | w[2] << 26 | PA << 10 | (bb >> 6 & 0xff) | (bb & 0x3f) << 3`

   32-bit, overlapping bits OR together. Reproduce as observed.
6. For address 110..117: write one gain memory entry (ROM-table entry
   13, replaced) with `(A, B, address)`.

One gain memory entry, registers `MC` = 0x3ff45034 and `MD` =
0x3ff45038:

1. `MD <- B`
2. `MC[17:0] <- (address << 8) + 0x100f0`
3. `MD <- A`
4. `MC[17:0] <- (address << 8) + 0x1000f`
5. `MC[17:16] <- 0`

## 9. Analogue gain selection

Observed at 0x4008249c..0x400825a1.

Inputs: requested gain `x` (int16_t), current PA code, mode (Wi-Fi or
Bluetooth). Outputs: `x'`, new PA code, and in Wi-Fi mode a baseband
gain.

Fixed table of 17 PA codes with their gain:

| i | PA code | gain | i | PA code | gain |
|--:|--------:|-----:|--:|--------:|-----:|
| 0 | 0x7f | 10 | 9 | 0x54 | -65 |
| 1 | 0x6f | 5 | 10 | 0x44 | -71 |
| 2 | 0x5f | 0 | 11 | 0x60 | -84 |
| 3 | 0x7a | -8 | 12 | 0x40 | -96 |
| 4 | 0x5a | -18 | 13 | 0x20 | -113 |
| 5 | 0x69 | -25 | 14 | 0x10 | -127 |
| 6 | 0x75 | -34 | 15 | 0x00 | -151 |
| 7 | 0x55 | -44 | 16 | 0x00 | -159 |
| 8 | 0x74 | -55 | | | |

1. `ref` = gain of the first entry whose PA code equals the current
   PA code (compared as 16-bit values). If none matches, use 0.

   The original leaves `ref` uninitialised in that case: it uses
   whatever an unrelated register held. The case is reachable: section
   5 step 3 produces codes such as 0x5e that are not in the table, for
   instance on channel 14 with the default limits. What the original
   then does on real hardware is not determined by its code and needs
   measurement.
2. `rel[i] = gain[i] - ref`.
3. Find the first i with `rel[i] < x`. Select `j = i - 1`, or 0 if
   i is 0, or 15 if there is no such i (entry 16 is never selected).
4. `x' = rel[j]`; PA code <- code[j].
5. Wi-Fi mode only: baseband gain <- 0x120.

The original has a further branch that would set baseband gain 0x30
and `x' = rel[0] + 8`; its condition cannot be true as the code
stands, so it is omitted.

## Open points

- ROM-table entry 99 (`rom_target_power_add_backoff`) is used as a
  black box.
- Mapping of rate classes to 802.11 rates.
- The tracking values at offsets 182 and 184 are produced by the
  background TX power loop (M2).
- Not yet cross-checked against a register trace.
