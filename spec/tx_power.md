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

**Meaning (not normative).**

- The six levels are the six output powers of the ESP32 data sheet,
  from 19.5 dBm for the most robust modulation down to 13 dBm for the
  least (**Known**: default table 78..52 in 0.25 dBm). Faster
  modulations get less power because they need a more linear PA.
- The rate classes (**Likely**; derivation in `spec/glossary.md`
  section 3.4): class `i` in 0..7 is HT MCS `i` on a 20 MHz channel,
  together with the 802.11g rate of the same modulation (6 and 9 Mbit/s
  with MCS0, 12 with MCS1, 18 with MCS2, 24 with MCS3, 36 with MCS4,
  48 with MCS5, 54 with MCS6). Class `8 + i` is MCS `i` on a 40 MHz
  channel. Class 16 is every 802.11b (DSSS/CCK) rate. This is the
  "mapping of rate classes to 802.11 rates" open point.
- A gain slot is one byte in the pair of registers 0x3ff46004 and
  0x3ff46008: a digital gain applied to the baseband samples
  (**Likely**). The hardware picks the slot per frame from the rate
  table of section 6. Six slots for six levels would do; slot 6 exists
  so a regulatory limit can lower 40 MHz rates without lowering the
  20 MHz ones, and slot 7 because 802.11b needs a different digital
  gain for the same power (**Likely**).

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

**Meaning (not normative).**

- Offset 4, backoff anchors: **Likely** a per-channel reduction of
  every target, in 0.25 dB, decided by TX calibration (**Guess**: where
  the measured PA output could not reach the top level cleanly).
- Offset 12, TX DC table, and offset 52, TX IQ words: **Likely** the
  results of the transmit carrier-leak (DC offset) and I/Q imbalance
  calibrations. The DC correction depends on the baseband gain
  setting, hence one row per gain index.
- Offset 90: **Likely** a copy of the init-data target table taken
  when TX power calibration ran, so stored calibration data stays
  consistent with the targets it was made for.
- Offset 96, TX attenuation: **Likely** for each anchor channel and
  level, the digital attenuation (0.25 dB) that makes the measured
  output equal the level's target with the calibrated analogue gain.
- Offset 182: **Likely** the sum of changes made through the user
  backoff interface. Offset 184: **Likely** the correction the
  closed-loop power tracking has accumulated from the power detector,
  0.25 dB.
- Offset 188: **Likely** the analogue gain at which calibration was
  done; the default pair is PA code 0x5f, baseband gain 0x120.
- Supply-voltage offset (0x3ffb025e): **Known**: nothing in the
  library writes it, so it is 0 and section 1 step 3 adds nothing.
  The correction measured at init for a low 3.3 V rail goes to the
  saved block only (offset 193, `spec/cal_tx_power.md` 4) and is
  applied inside the calibration. **Guess**: the variable is a hook
  for a firmware that sets it from outside.
- `Pmax`: the ceiling requested through the public `phy_set_most_tpw`
  (**Likely** the entry point behind section 5), 0.25 dBm.
- Floor level `M`: the highest-power level that still respects `Pmax`.
  No class may use a level with a smaller number.
  (**Known** from section 5)
- "Long range": the vendor's proprietary low-rate mode
  (`WIFI_PROTOCOL_LR`), switched by the public
  `phy_disable_low_rate` and its counterpart (**Likely**).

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

**Meaning (not normative).**

- ROM-table entry 99 (**Known**, read in the ROM): for the six levels,
  `out[k] = in[k] - min(b, 24)`, 8-bit. So the per-channel backoff is
  capped at 24 units, 6 dB. This settles the first open point.
- Step 3 then shifts all six levels together: down for a low supply
  voltage, down by the user backoff (**Likely**).
- `mod 256`: the targets are unsigned bytes; a wrap would need a
  backoff larger than the lowest target (52), which the cap prevents
  for the channel part but not for the user part (**Known**
  arithmetic).

## 2. Level per rate class

Observed at 0x400823b0..0x40082425.

- `IDX[i] = max(R[i mod 8], M)` for i = 0..15
- `IDX[16] = max(o, M)` where `o` is the first 11b power index (init
  data byte 59) if the override enable (byte 58) is non-zero, else 0.
  The second index (byte 60) is not used on this path.

**Meaning (not normative).** Level numbers grow as power falls, so
`max(R, M)` means "the level the board asks for, but not more power
than the ceiling allows" (**Known** from the ordering). Without the
802.11b override, 802.11b uses level 0, the highest; with the default
table that is 19.5 dBm, the data sheet's 802.11b figure (**Known**).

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
8. Apply the gain table (section 7), with the floor level `M` as
   off-table reference (section 9.1, path B).

Returns 0.

**Meaning (not normative).**

- Step 2: the attenuation was calibrated at four channels; it is
  interpolated to this channel and negated to give a gain relative to
  digital full scale (**Likely**).
- Step 4, `+ 6`: 802.11b gets 1.5 dB more digital gain than the OFDM
  level it shares (**Known** arithmetic). **Guess**: the DSSS/CCK
  modulator's samples have a smaller RMS level than the OFDM
  modulator's for the same register scale, and 1.5 dB evens that out.
- Step 4, `GT[6] <- GT[5]`: slot 6 starts as a copy of the lowest
  level for the 40 MHz classes; only a regulatory limit makes it
  differ (**Likely**).
- `TP` is what the power tracking loop compares the detector reading
  against for the rate that was just sent (**Likely**).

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

**Meaning (not normative).**

- **Known** (regulatory practice): limits differ per channel because
  emissions must fall off at the band edges (FCC restricted bands just
  below 2400 and above 2483.5 MHz), and per modulation because
  802.11b concentrates its power in less bandwidth and so hits power
  spectral density limits (ETSI) first. The three outputs are those
  three cases: `L0` OFDM in 20 MHz, `L1` 802.11b, `L2` OFDM in
  40 MHz.
- **Known** (public per-country records, `spec/init_data.md`): the CE
  record sets every channel to 0x42, i.e. `L0` = 2 and `L1` = 4; the
  FCC record sets `L0` = 2 on channels 1 and 11..14 and 1 elsewhere.
  This confirms the nibble order.
- `n = channel - 3`: 40 MHz centre channels run from 3 (primary 1,
  secondary 5) to 11 (primary 13, secondary 9) (**Known**).
- `d = 4 * (lim - 5)`: whole dB below level 5 (**Known** arithmetic).
  Mode 2 nibbles reach 15, i.e. 10 dB below; mode 3 is capped at 25,
  20 dB below.
- 4.2 step 2: at the band edges the 20 MHz and 802.11b limits that
  matter are those of the primary channel, which is two channel
  numbers from the centre (**Likely**). It is done only for centre
  channels 3, 4 and 10, 11, **Guess** because only there does the
  primary sit on an edge channel with a different limit.
- 4.2 step 3, "then, for i >= 8 only": a 40 MHz class never uses slot
  5 once limits are active; it uses slot 6, so that lowering it does
  not disturb 20 MHz frames (**Likely**).
- The "later class can overwrite" remark: all classes of one group
  share one limit, so every write to `GT[5]` or `GT[6]` carries the
  same value in practice (**Known** from the steps).

## 5. Set the maximum TX power

Observed at 0x400d41f0..0x400d422a and 0x400804d8..0x40080687.
Input: `p`, int8_t.

1. `Pmax <- p`.
2. `T` = target power per level.
3. Comparisons here take `Pmax` as a signed 8-bit value and `T[]` as
   unsigned 8-bit values, both widened to int.
   If `Pmax < T[5]` (below the lowest level): "tracking disabled" <- 1.
   With `diff = (T[5] - Pmax) mod 256` (an unsigned 8-bit value) pick a
   PA code:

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

**Meaning (not normative).**

- This is **Likely** the routine behind the public `phy_set_most_tpw`
  (declared and called by CedarMAC with a value in 0.25 dBm), and the
  effective maximum is what `phy_get_most_tpw` reports.
- Step 4, the normal case: the ceiling is at or above the lowest
  level. Levels that would exceed it are simply not used (`M`), and
  the PA runs at full gain (low nibble 0xf) (**Likely**).
- Step 3, a ceiling below the lowest level: digital gain alone would
  cost too much DAC resolution, so the PA itself is turned down. The
  table gives, for each PA low-nibble setting, how much output drops:
  8, 18, 24, 32, 44, 56, 68, 92 units = 2, 4.5, 6, 8, 11, 14, 17,
  23 dB (**Known** arithmetic; the figures agree with the PA table of
  section 9, where 0x5a is 18 and 0x55 is 44 units below 0x5f). The
  thresholds 9, 19, 25, ... are each "one more than the reduction", so
  the smallest reduction that reaches the ceiling is chosen
  (**Known** arithmetic).
- "Tracking disabled" in that case: **Likely** the power detector is
  not accurate at such low output, so closed-loop correction is
  stopped.
- PA code: **Likely** the high nibble selects the driver stage gain
  and is kept from calibration; the low nibble switches output-stage
  segments. The low nibble is not monotonic in its numeric value (4
  gives less power than 2 in the table of section 9), so it is a set
  of segment enables, not a number.
- "Limit changed" tells the tracking loop to restart its averaging
  (**Guess**).

## 6. Per-rate slot selection registers

Observed at 0x40081ef4..0x40082051. One argument, of which only the
low 8 bits are used: not zero selects the "normal" form, zero the
"fixed" form. One call does one form only. Plain writes, no
read-modify-write except where stated. Each register holds eight 4-bit
fields, field n at bits `[4n+3:4n]`.

"Normal" (argument 1 at every call site: section 3 step 7 and
`spec/runtime.md`):

1. Registers 0x3ff4504c, 0x3ff45050, 0x3ff45054, 0x3ff45058 (q = 0..3):
   fields 0..3 hold `sel(8 + 2q)`, fields 4..7 hold `sel(9 + 2q)`,
   where `sel(r) = IDX[m[r - 8]]` and
   `m = {5, 3, 1, 0, 6, 4, 2, 0}`.
2. If "long range" is set: 0x3ff4504c `[31:16] <- 0x7777`;
   0x3ff45050 `[15:0] <- 0x7777` (read-modify-write).
3. Registers 0x3ff4505c, 0x3ff45060, 0x3ff45064, 0x3ff45068 (q = 0..3):
   fields 0..2 = `IDX[2q]`, field 3 = `IDX[2q + 8]`,
   fields 4..6 = `IDX[2q + 1]`, field 7 = `IDX[2q + 9]`.

"Fixed" (argument 0; the only caller is step B9 of initialisation,
`spec/init_baseband.md` 1), eight writes in this order: 0x3ff4506c <- 0xfedcba98; 0x3ff45070,
0x3ff45074, 0x3ff45078 <- 0xffffffff; 0x3ff4503c, 0x3ff45040,
0x3ff45044, 0x3ff45048 <- 0x77777777.

Slot 7 in the first group is what makes class 16 (and long range) use
`GT[7]`.

**Meaning (not normative).** See `spec/glossary.md` section 3.4 for
the table these registers form (**Likely**).

- Sixteen registers hold 128 four-bit entries, indexed by the 7-bit
  hardware rate code `rate * 4 + sub`. One register covers two
  consecutive `rate` values; within it, field `sub` belongs to the
  even rate and field `4 + sub` to the odd one. (**Likely**)
- Step 1 covers rates 8..15, the 802.11g rates in hardware order 48,
  24, 12, 6, 54, 36, 18, 9 Mbit/s. `m` converts that order into the
  MCS of equal modulation, so each 802.11g rate uses the slot of its
  MCS twin. All four `sub` fields get the same slot. (**Likely**)
- Step 3 covers rates 16..23, HT MCS0..7. `sub` 0..2 use the 20 MHz
  class and `sub` 3 the 40 MHz class, which is how `sub` = 3 is known
  to mean 40 MHz. (**Likely**)
- "Fixed" covers rates 0..7 (802.11b) with 0x77777777: slot 7 for
  every 802.11b rate. These four registers are written only by the
  "fixed" form; in the "normal" form they keep that value from init
  (**Likely**). So the argument is not "rate-dependent selection on
  or off": the "fixed" form writes the eight registers that never
  change (rates 0..7 and 24..31) once at init, and the "normal" form
  writes the eight that depend on the channel's levels (rates 8..23)
  (**Known** from the two register sets being disjoint).
- "Fixed" also writes rates 24..31 (MCS with short guard interval)
  with slots 8..15. **Guess**: the slot field is four bits wide and
  slots 8..15 select something other than the eight gain bytes, for
  instance "same as the long-guard-interval rate"; unverified.
- Step 2, long range: 0x3ff4504c `[31:16]` is rate 9 and 0x3ff45050
  `[15:0]` is rate 10. **Likely**: in long-range mode the hardware
  uses these two codes for the two long-range rates, and they are
  sent at the 802.11b power (slot 7). The library's power tracking
  makes the same assumption: with long range on it books rate codes 9
  and 10 under class 16.

## 7. Apply the gain table

Observed at 0x400825c0..0x40082663.

1. `base = correction power - accumulated attenuation correction`
   (offsets 184 and 182).
2. `x = base + GT[5] + 20`.
3. Analogue gain selection (section 9) with `x` and a copy of the
   current analogue gain pair, Wi-Fi mode, and the off-table
   reference of the path this procedure was called on (section 9.1:
   `M` from section 3, 0 from the tracking loop). It returns the adjusted `x'`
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

**Meaning (not normative).** All **Likely** unless marked.

- Total TX gain is split between an analogue part (PA code and
  baseband gain, coarse steps, common to all rates) and a digital part
  (per slot, 0.25 dB). This procedure chooses the analogue part once
  and puts the remainder in the digital gains. (**Likely**)
- `base`: the closed-loop correction minus the user backoff, i.e. the
  amount by which all gains must move from their calibrated values.
  (**Likely**)
- `x = base + GT[5] + 20`: the analogue gain is chosen for the lowest
  level, with 20 units (5 dB) of margin. Section 9 returns the
  smallest table gain not below `x`, so afterwards
  `DG[5] = base + GT[5] - x' <= -20`: the lowest level always keeps at
  least 5 dB of digital attenuation, and the highest level, 26 units
  above it with the default targets, ends near +6 (**Known**
  arithmetic from the steps). The aim is to keep every level inside
  the range where the DAC is neither clipping nor wasting resolution.
- The clamp -127..30: -31.75..+7.5 dB. +7.5 dB is the most digital
  boost the DAC headroom allows (**Guess**).
- "Gain forced" is a test facility that freezes the registers.
  (**Guess**)
- TX/RX force off: the analogue gain entries and the digital gains
  are changed together while the radio is parked, so no frame goes out
  with a mixture of old and new settings. The field `[11:8]` of
  0x3ff460a0 holds two force pairs; 8 then 0xa parks, 2 then 0
  releases, with 1 us between writes for the analogue side to follow
  (**Guess** on the exact bit roles).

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

**Meaning (not normative).**

- The gain memory is the table the hardware consults to drive the
  analogue blocks' control lines directly (the "parallel bus" of the
  public `rom_pbus_*` names): one 64-bit entry per gain setting, RX
  entries from address 0, Bluetooth RX from 128, TX at 110..117
  (**Likely**).
- Step 1: register 0x3ff46000 `[25:18]` tells the hardware where the
  TX entries start, 110 (**Likely**).
- Eight entries, 110..117, all identical: **Likely** one per gain
  slot. The hardware could apply a different analogue setting per
  slot; this library gives all slots the same one and differentiates
  digitally.
- Baseband gain codes 0x20, 0xa0, 0x120, 0x30 are 9-bit control words
  for the TX baseband amplifier (**Likely**); the index only selects
  which row of DC corrections goes with them. **Guess**: bits [8:6]
  (0, 2, 4) step one stage and bits [5:4] another.
- The packing (**Known** arithmetic, taking `B` as the low and `A` as
  the high half of a 64-bit entry, and all operands at their natural
  widths):

  | Bits | Width | Content |
  |------|------:|---------|
  | 8..0 | 9 | baseband gain code rotated left by 3 |
  | 9 | 1 | unused |
  | 16..10 | 7 | PA code |
  | 25..17 | 9 | TX DC word 3 |
  | 34..26 | 9 | TX DC word 2 |
  | 43..35 | 9 | TX DC word 1 |
  | 52..44 | 9 | TX DC word 0 |
  | 63..53 | 11 | TX IQ word |

  The widths add up to exactly 64, which is why the "overlapping bits"
  never actually collide for in-range values: the DC words are 9-bit
  DAC codes, the IQ word is 11 bits, the PA code 7 bits. **Likely**
  the four DC words are the I and Q offsets at two points of the TX
  chain, and the IQ word packs a gain and a phase correction.
- One entry write: `MC[15:8]` is the address; the low byte is a
  byte-lane mask, 0xf0 for the half taking `B` and 0x0f for the half
  taking `A`; bit 16 is the write strobe. `0x100f0` and `0x1000f` are
  just those three fields combined (**Likely**).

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
   PA code (compared as 16-bit values). If none matches, `ref` is
   the caller's off-table reference (section 9.1), taken as an
   unsigned 16-bit value.
2. `rel[i] = gain[i] - ref`, kept as 16-bit values.
3. Find the first i with `rel[i] < x`. Select `j = i - 1`, or 0 if
   i is 0, or 15 if there is no such i (entry 16 is never selected).
4. `x' = rel[j]`; PA code <- code[j].
5. Wi-Fi mode only: baseband gain <- 0x120.

The original has a further branch that would set baseband gain 0x30
and `x' = rel[0] + 8`; its condition cannot be true as the code
stands, so it is omitted.

### 9.1 The reference for a PA code that is not in the table

The routine takes four arguments (address of `x`, address of the PA
code, address of the baseband gain, mode). It keeps `ref` in the
register that a fifth argument would arrive in and assigns it only
when a table code matches. Without a match `ref` is the low 16 bits of
what that register holds on entry, which is the caller's register a14
at the call: a value no caller puts there on purpose. What it is
depends on the call path. The case is reachable: section 5 step 3
produces the codes 0x5e, 0x57, 0x56, 0x52, 0x51, 0x50 (calibrated high
nibble 5; likewise 0x6e, 0x67, ... for 6 and 7), none of them in the
table.

A reimplementation passes the reference explicitly. Normative values:

| Path | Caller of the selection | Off-table reference | Status |
|------|-------------------------|---------------------|--------|
| A | analogue gain choice of the TX power calibration (`spec/cal_tx_power.md` 5.3 step 5) | 0 | as the original, always |
| B | apply the gain table (section 7) when it is step 8 of the per-channel digital gain (section 3): channel set, `phy_set_most_tpw` (section 5 step 6), and every other caller of section 3 | the floor level `M` as it is when section 3 step 3 runs | as the original, except in the two situations below |
| C | apply the gain table (section 7) called by the tracking loop (`spec/tx_tracking.md` 2.5) | 0 | deliberate deviation: the original's value is not determined |
| D | the Bluetooth TX gain table (`spec/init_baseband.md` 4.2) | 0 | deliberate deviation: the original's value is not determined |
| E | the Bluetooth TX power calibration (`spec/cal_bt_tx.md` 2.1 step 4.6) | 8 | as the original, always (`spec/cal_bt_tx.md` 2.4) |

Why, per path (observed with the register file modelled as on the
chip, `analysis/emu/xtensa.py` "Register windows"):

- **A.** The attenuation search called just before
  (`spec/cal_tx_power.md` 2, 0x400d7fc0..0x400d81e1) keeps the
  constant 0 in the register that the caller sees as a14 and returns
  with it. The caller's code between that return and the call of the
  selection does not write it, and the register is inside the caller's
  own window all that time, so an interrupt does not change it. Always
  0. The path does not arise from the entry points: the pair is a
  table code when the calibration runs.
- **B.** Section 7 neither writes the register nor calls anything
  before the selection. The physical register was last written by the
  routine of section 2 (0x400823b0..0x40082425), an earlier callee of
  section 3 at the same call depth, which holds `M` in it. Of what
  section 3 does between its steps 3 and 8, the limits (4) and the
  slot selection (6) do not write it. So `ref = M`. Since an
  off-table code is only produced by section 5 step 3, which sets
  `M` to 5 in the same step, the reference is 5 in every case the
  entry points can produce, and the result is the one a current code
  of 0x6f (gain 5) would give.

  Two situations in which the original's value can differ, and
  where `M` is then a deliberate deviation:

  1. "Long range" set: the slot selection calls
     `esp_dport_access_reg_read` twice (section 6 step 2), and the
     register is register a6 of that function's window. The function
     belongs to the firmware. As ESP-IDF v6.1.1 builds it with the
     DPORT workaround it writes its a2, a8 and a9 (read in the test
     firmware); without the workaround its source is a single load.
     Either way a6 is left alone and the value stays `M`. A firmware whose
     version of the function writes its a6 would change it.
  2. An interrupt taken while section 3's own instructions run
     between its steps 3 and 8: the register is then beyond the
     running routine's window, where the calls of an interrupt
     handler (and a task switch) put their own values. The channel set
     runs section 3 inside its critical section
     (`spec/channel_change.md` 1) and is safe; `phy_set_most_tpw`
     and the user backoff routine (0x400d2384) take none. While section
     7 or the selection itself runs the register is inside the running
     window and an interrupt preserves it.
- **C.** The tracking loop does not run section 2. The register holds
  what the last unrelated callee at that depth left: in emulated
  sequences a left-over of an internal I2C access, of the critical
  section functions of the firmware, of `phy_printf` when the print
  argument is set, or a stack address; never one value. The path is
  not reached with an off-table code from the entry points: the step
  that produces such a code sets "tracking disabled", and the loop
  then applies nothing.
- **D.** The Bluetooth gain table's eight calls see an unrelated value
  and then values the selection itself left. The Bluetooth PA code is
  a table code in every run (initially 0x7a; the Bluetooth power
  calibration leaves table codes).
- **E.** The register holds the constant 8 when the Bluetooth TX
  power calibration calls the selection, on every path
  (`spec/cal_bt_tx.md` 2.4).

Measured on the chip (`ROADMAP.md`, TX power ceiling sweep): with
ceilings that give an off-table code the original's two digital gain
registers differ from those computed with reference 0 by three units
in every byte. That is what reference 5 gives there (the selection
lands one table entry higher, 8 units, less the 5), and it is not
what 0 gives.


**Meaning (not normative).**

- Gains are in 0.25 dB relative to PA code 0x5f, the default operating
  point (**Likely**): +2.5 dB for 0x7f down to -39.75 dB.
- High nibble 7, 6, 5 with low nibble 0xf gives +10, +5, 0: 1.25 dB
  per step of the driver stage. Low nibble 0xf, 0xa, 0x5 at high
  nibble 5 or 7 gives 0, -18, -44 (**Known** from the table).
- Bluetooth mode shares the table: the same PA serves both radios
  (**Likely**).
- Step 3 picks the smallest gain that is still at least `x`, so the
  digital gain never has to make up a shortfall (**Known** from the
  steps).
- Wi-Fi always ends with baseband gain 0x120; the unreachable branch
  for 0x30 with +8 (2 dB) looks like an abandoned "extra boost" option
  (**Guess**).
- The off-table reference (9.1): **Known** that the variable is not
  initialised and where each value comes from. **Likely** the authors
  took the current code to be a table code always and expected
  section 5's "tracking disabled" to keep the path quiet; the
  per-channel gain procedure still runs through it. The true gain of
  a code such as 0x5e relative to 0x5f is about -8 units by the table
  of section 5, so the original, which computes as if it were +5,
  ends 13 units (3.25 dB) off in its split between analogue and
  digital gain; the limit is still honoured in the analogue part,
  which section 5 sets directly (**Known** arithmetic).

## Open points

- ROM-table entry 99 (`rom_target_power_add_backoff`) is used as a
  black box.
- Mapping of rate classes to 802.11 rates.
- The tracking values at offsets 182 and 184 are produced by the
  background TX power loop (M2).
- Section 9.1, path B, situation 1: whether the
  `esp_dport_access_reg_read` of the firmware in use leaves its
  register a6 alone can be read in that firmware's disassembly.

**Meaning (not normative), on the open points.** Entry 99 is settled
(section 1). The rate mapping is given as **Likely** in the model
section and in `spec/glossary.md` 3.4; a transmit test that changes
one slot's gain and observes which rates change power would confirm
it.

## Additions from the init work

- Besides the eight Wi-Fi TX gain memory entries at 110..117 there are
  eight Bluetooth ones at 118..125, and Bluetooth digital attenuation
  registers at 0x3ff4600c and 0x3ff46010 (`spec/init_baseband.md` 4).
