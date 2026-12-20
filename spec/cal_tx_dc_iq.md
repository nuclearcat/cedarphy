# TX DC calibration and TX IQ calibration, Wi-Fi and Bluetooth

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF; ROM addresses are
those of the revision 0 ROM ELF. Unit 7 of `spec/init_overview.md`
(steps B3 and B7 of the baseband half, `spec/init_baseband.md` 1) and
the two calibrations of unit 10 that reuse its routines (the first two
steps of B10, `spec/init_baseband.md` 4.1). These are the bodies behind
four hooks:

| Hook | Flags bit | Section |
|------|----------:|--------:|
| `cedar_hook_tx_dc_cal` | 19 | 3 |
| `cedar_hook_tx_iq_cal` | 14 | 8 |
| `cedar_hook_bt_tx_dc_cal` | 12 | 4 |
| `cedar_hook_bt_tx_iq_cal` | 11 | 9 |

Status: every procedure below was replayed against emulator traces of
the original (section 12). One branch cannot be reached (section 6).

The short answer to "are the Bluetooth variants the same routines":

- **DC.** Not the same driver. Wi-Fi uses ROM-table entry 69
  (section 3); Bluetooth has a driver of its own (section 4). Both run
  the same search (entry 70, section 2) once per baseband gain
  setting. Section 4 lists the differences.
- **IQ.** The same routine does one calibration for both (section 7);
  it is called with other arguments by two different drivers
  (sections 8 and 9). Section 9 lists the differences.

Specified elsewhere and only called here: the parallel bus primitives
and sample clock gates (ROM-table entries 43, 46, 47, 48, 49, 52, 54,
55, 15, 16: `spec/init_defaults.md` 3 and 4.1), the internal I2C
accessors (entry 42 with 38, 40, 37, 39: `spec/init_defaults.md` 2), the
baseband gain index (entry 67: `spec/tx_power.md` 8), and from
`spec/cal_tx_power.md` section 1: TX calibration mode on (1.1),
calibration mode off (entry 73, 1.2), tone on (entry 17, 1.3), tone
off (entry 19, 1.4), one detector conversion (entry 76, 1.5) and the
linear tone power (entry 77, 1.7).

## Contents

0. Conventions, registers, notation
1. Small ROM-table entries: 68, 10, 74, 80
2. Entry 70: the DC search
3. Entry 69: TX DC calibration (step B3)
4. Bluetooth TX DC calibration
5. Entry 78: one pair of tone power measurements
6. The correction search
7. One TX IQ calibration
8. TX IQ calibration (step B7)
9. Bluetooth TX IQ calibration
10. Hook-level contracts
11. State
12. How this was checked
13. Open points
14. Corrections to other specifications

## 0. Conventions, registers, notation

As in `spec/cal_tx_power.md` 0, in short:

- "Read" of a peripheral register is through
  `esp_dport_access_reg_read(address)`; **plain load** means the
  original reads the address directly (here only ROM entries 17, 19,
  47 and 74 do that, on the 0x6000xxxx view of the register).
- Writes are plain 32-bit stores. `R[h:l] <- v` and "bit n <- b" are
  one read followed by one write that replaces the field and keeps the
  rest; every such line is its own read-modify-write.
- Delays are `ets_delay_us`.
- "Entry n" is a call through the ROM function table (`g_phyFuns`,
  pointer at 0x3ffb0034). "Directly" means the original calls the
  routine by address; for trace equivalence the two are the same.
- "Force (b, w) <- v" is entry 46 with (bus `b`, word `w`, value `v`):
  five accesses when the strobe is not busy.
- `s8(v)`, `s16(v)`: the low 8 or 16 bits of `v` taken as a signed
  number. `u8(v)`, `u16(v)`: the low bits as an unsigned number.
  "Truncating" division rounds toward zero. `>>` on a signed value is
  an arithmetic shift.
- `S` is the saved calibration block at 0x3ffb0058, `S[i]` its byte
  `i`, `S16[i]` the 16-bit little-endian value at offset `i`.
  "Flags" is the 32-bit word `S[0..3]`. `PA` and `BB` are the current
  analogue gain pair: the uint16_t at 0x3ffb0008 (PA code) and at
  0x3ffb000a (baseband gain).
- `w(g)`, the **gain weight** of a baseband gain code `g` (16 bits):
  `u8(((g >> 6) AND 0xff) + 6 * n)` where `n` is the number of bits
  set in `g AND 0x3f`. (The original adds 6 in a loop over the six
  bits, keeping 8 bits; the result is the same.)

Registers (labels of existing specs reused; `DCC` and `IQC` are new
and provisional):

| Label | Address | Fields used here |
|-------|---------|------------------|
| `DCC` | 0x3ff4e04c | [23:0] control, bit 24 done, bit 30 and bit 31 comparator results, [31:24] kept on writes |
| `IQC` | 0x3ff450dc (entry 74 uses 0x600050dc) | [4:0] gain correction, [10:5] phase correction, bit 11, bit 12 |
| `TONE1` | 0x3ff460b8 | whole word saved and restored; [27:0] written by entry 78; [27:24] |
| `TSTEP` | 0x3ff450a8 | [1:0] |
| `PF`, `TRX` | 0x3ff46094, 0x3ff460a0 | through the parallel bus entries and entries 15, 16 only |
| `PRD0` | 0x3ff460a8 (used as 0x600060a8) | [8:0], through entry 47 with (1, 1) |
| detector set | `spec/cal_tx_power.md` 0 | through entries 71, 76, 75 only |

Internal I2C: block 0x67, host 1, register 0, bit 6 (through entry 10
only).

**Meaning (not normative).**

- `DCC`: control and result register of a pair of comparators that
  look at the DC level of the transmit baseband, one per arm
  (**Likely**: nothing else in the library touches it, and the search
  of section 2 is driven by its two top bits only). Bit 0 is written 1
  for the whole measurement and 0 at the end, bit 1 goes 0 then 1 to
  start one comparison, bit 24 reports that the comparison is finished
  (**Likely**, from the sequence; the wait has no time-out). The
  remaining control bits are always written as 0x113cf0 (bits 4..7,
  10..13, 16, 20): **Guess** settling and averaging times of the
  comparison. Bit 31 belongs to the words of bus 2 and bit 30 to the
  words of bus 3 (**Known** from the steps): a set bit makes the search
  lower that word. **Guess**: bus 2 is the I arm and bus 3 the Q arm.
- `IQC` [4:0] and [10:5]: the TX I/Q correction applied while bit 12
  is 0: a 5-bit signed gain correction and a 6-bit signed phase
  correction (**Likely**; **Known** that entry 74 writes them and that
  the result word of section 7 packs the same two numbers). Bit 12:
  **Likely** "take the TX IQ correction from the gain memory entry in
  use" (`spec/tx_power.md` 8 stores an 11-bit IQ word in every
  entry); it is cleared for the calibration, so that the register
  fields act, and set again afterwards. Bit 11 is only ever set:
  **Guess** the enable of the correction as such.
  (`spec/init_baseband.md` 6.2 sets bits 11, 12, 27, 28 later and
  guesses "RX"; for bit 12 the use here says TX.)
- `TONE1` bits 19, 21 and [27:24], set by entry 78 and by nothing
  else: see the note of section 5.
- I2C 0x67/1/0 bit 6: the internal TX-to-RX loopback switch
  (**Likely**, `spec/rom_table.md` entry 10).

## 1. Small ROM-table entries

### 1.1 Entry 68, `rom_index_to_txbbgain` (replaced)

Observed at 0x400d6744..0x400d675d. `uint16_t (uint8_t i)`; the low 8
bits of `i` are used. No hardware access, no state.

| `i` | 1 | 2 | 3 | 4 | anything else |
|-----|---|---|---|---|---------------|
| result | 0x20 | 0xa0 | 0x120 | 0x30 | 0x100 |

The four values are a read-only table of uint16_t at 0x3f4008ec. This
is the inverse of entry 67 (`spec/tx_power.md` 8).

**Meaning (not normative).** The five baseband gain settings the
transmitter uses, by index. Their gain weights `w` are 4, 6, 8, 10 and
12 for index 0..4 (**Known** arithmetic), so **Likely** `w` is the
baseband gain in dB: 1 dB per unit of bits [13:6] and 6 dB for each of
bits 0..5, and the five settings are 2 dB apart. Sections 8 and 9 use
`w` exactly that way (4 attenuation units of 0.25 dB per unit of
`w`).

### 1.2 Entry 10, `rom_loopback_mode_en`

ROM 0x400030f8..0x4000312a, not replaced. `void (bool en)`; the low 8
bits are used.

1. Entry 42 with (0x67, 1, 0, 6, 6, `en`): I2C 0x67/1/0 bit 6 <- `en`
   (one I2C read and one I2C write; for `en` above 1 see
   `spec/init_defaults.md` 2.3; only 0 and 1 are used).
2. Entry 15 with `en` (`TRX[17:16]` <- 3 or 0).
3. Entry 16 with `en` (`TRX[15:14]` <- 3 or 0).

The I2C access is on host 1. The low-level accessors
(`spec/init_defaults.md` 2.1, 2.2) pause the channel sequencer for
hosts 0 and 1 unless the "initialised" byte (0x3ffb0044) is set; it is
set whenever these calibrations run, so no pause happens here.

**Meaning (not normative).** Closes the on-chip path from the
transmitter output back into the receiver and lets both sample clocks
run (**Likely**). With 0 it opens the path and gates **both** clocks
off, the receive clock included (**Known** from the steps).

### 1.3 Entry 74, `rom_txiq_set_reg`

ROM 0x40005154..0x400051b8, not replaced. `int8_t (int8_t v, bool sel)`;
the low 8 bits of each argument are used.

1. `lim` = 15 if `sel` is not 0, else 31.
2. `r` = `lim` if `s8(v) > lim`; `u8(-lim)` if `s8(v) < -lim`;
   otherwise `u8(v)`.
3. **Plain load** of 0x600050dc (`IQC`), then one store:
   - `sel` not 0: [4:0] replaced by `r AND 0x1f`;
   - `sel` = 0: [10:5] replaced by `r AND 0x3f`.
4. Return `r` (the 8-bit pattern; callers take the low 8 bits).

Two accesses.

### 1.4 Entry 80, `rom_abs_temp`

ROM 0x400054f0..0x400054f6: returns the absolute value of its int32_t
argument. No access.

## 2. Entry 70, `rom_txdc_cal_v70` (replaced): the DC search

Observed at 0x400d679c..0x400d694a. `void (uint16_t *out)`: writes
`out[0..3]`. Reads no state. The caller has put the parallel bus in
forced mode and powered the transmit chain.

1. Force (2, 2) <- 0x100. Force (3, 2) <- 0x100.
2. For `n` = 1, then `n` = 2:
   1. `a = 0x100`, `b = 0x100`, `step = 124`, `sa = 0`, `sb = 0`.
   2. Twelve passes, `it` = 0..11:
      1. Force (3, `n`) <- `b`. Then force (2, `n`) <- `a`. (Bus 3
         first.)
      2. Delay 2 us.
      3. Read `DCC`; write `(value AND 0xff000000) OR 0x113cf1`.
      4. Read `DCC`; write `(value AND 0xff000000) OR 0x113cf3`.
      5. Read `DCC` until bit 24 is 1 (at least one read, no limit, no
         delay between reads).
      6. Read `DCC` once more: `r1`. Read `DCC` once more: `r2`.
         (Two further reads after the one that saw bit 24 set.)
      7. If bit 31 of `r1` is 1: `a <- max(a - step, 0)`; otherwise
         `a <- min(a + step, 511)`.
      8. If bit 30 of `r2` is 1: `b <- max(b - step, 0)`; otherwise
         `b <- min(b + step, 511)`.
      9. `step <- 1` if `step` is 2, otherwise `(step >> 1) + 1`. The
         twelve passes therefore use 124, 63, 32, 17, 9, 5, 3, 2, 1, 1,
         1, 1.
      10. If `it >= 8`: `sa <- sa + a`, `sb <- sb + b` (the values
          just updated).
   3. `ma = (sa + 2) >> 2`, `mb = (sb + 2) >> 2`.
   4. Force (3, `n`) <- `mb`. Then force (2, `n`) <- `ma`.
   5. `out[2n - 2] <- ma`, `out[2n - 1] <- mb`.
3. Read `DCC`; write `(value AND 0xff000000) OR 0x113cf0`.

`out` is therefore in the order entry 55 takes: (2, 1), (3, 1), (2, 2),
(3, 2). While `n` = 1 is searched the two words of index 2 stay at
0x100; while `n` = 2 is searched the words of index 1 hold their
result.

464 accesses when no strobe is busy and bit 24 is set at the first
read: 10, then twice 12 x 18 + 10, then 2.

Nothing is tested for failure: a comparator that always answers the
same way gives 0 or 511.

**Meaning (not normative).**

- A sign-driven search for the code at which each comparator flips,
  for the four DC correction words of the transmitter: start in the
  middle of the 9-bit range and move by a shrinking step in the
  direction the comparator asks for (**Known** from the steps). The
  steps add up to 256 before the four steps of 1, so both ends of the
  range can be reached from the middle (**Known** arithmetic). Each
  step is a little more than half the previous one: **Likely** so that
  one wrong comparator decision can still be made good by the steps
  that follow.
- The last four values (each one step of 1 from the previous) are
  averaged with rounding. With a noise-free comparator they alternate
  around the flip point, so the mean is the flip point to half a code
  (**Known** arithmetic); with noise it is a small average
  (**Likely** the intent).
- What is nulled: the DC offset of the I and Q transmit paths, which
  would appear as carrier leakage at the antenna (**Likely**, from the
  ROM name and the neutral value 0x100). No test tone is on. **Guess**:
  word index 1 and word index 2 are two points of the chain, each with
  an I and a Q word; the second is trimmed with the first already in
  place.
- Unit of the words: codes of a 9-bit correction DAC, 0x100 = no
  correction (**Likely**).
- The 2 us delay lets the forced words settle before a comparison is
  started (**Likely**).

## 3. Entry 69, `rom_txdc_cal_init`: TX DC calibration (step B3)

ROM 0x40004e10..0x40004e91, not replaced.
`void (uint16_t *table, uint16_t pa, uint16_t bb, bool flag)`; `pa`
and `bb` are truncated to 16 bits, `flag` to 8. All calls go through
the table. The init sequence calls it with (`&S[12]`, `PA`, `BB`, 0)
(`spec/init_baseband.md` 1 step 3) and sets flags bit 19 itself
afterwards.

1. Entry 48 (parallel bus forced mode).
2. Entry 54 (transmit chain on) with (`pa`, `bb`).
3. If `flag` is not 0: `r` = entry 47 with (1, 1); force (1, 1) <-
   `u16(r OR 2)`. (Not on the init path.)
4. For `i` = 0..4:
   1. `g` = entry 68 with `i`: 0x100, 0x20, 0xa0, 0x120, 0x30.
   2. Force (1, 2) <- `g`.
   3. Entry 70 with `table + 4 * i` (in uint16_t units: row `i`,
      four words).
5. Entry 52 (receive chain words) with 0.
6. Entry 49 (parallel bus memory-driven mode).

It reads no variable of the library and writes only the 20 words of
`table`. Row `i` belongs to the baseband gain of index `i`
(entry 67 maps the gain back to the row).

On the init path: 2425 accesses with nothing busy and `BBCFG` bit 1
clear (5, 45, 5 x 469, 25, 5).

Not done by this routine, as observed: the TX sample clock (entry 15),
the detector and the tone are not touched, and the baseband gain
argument `bb` matters only until step 4.2 replaces it.

**Meaning (not normative).**

- The carrier-leak correction depends on the baseband gain setting, so
  the four words are found once for each of the five settings
  (**Likely**). `spec/tx_power.md` 8 later copies the row of the
  gain in use into every analogue gain memory entry.
- `pa` is the PA code the chain is powered with during the search
  (**Known**). `flag` adds bit 1 of bus word (1, 1), which is what
  the Bluetooth procedures do (sections 4 and 7): **Guess** it selects
  the Bluetooth transmit filter or path.
- Step 5 leaves the receive chain words forced and step 6 hands the
  bus back to the gain memory, the same ending as calibration mode off
  without the tone and clock steps (**Known**).

## 4. Bluetooth TX DC calibration

Observed at 0x400d0584..0x400d062c (file-local in the original). No
arguments, no result. A global companion at 0x400d1638..0x400d164a
loads the flags and calls it when bit 12 is clear; the Bluetooth TX
driver (`spec/init_baseband.md` 4.1) makes the same test and calls
it directly.

1. Entry 48.
2. Entry 54 with (`PA`, `BB`), loaded now.
3. `r` = entry 47 with (1, 1); force (1, 1) <- `u16(r OR 2)`.
4. For `i` = 0, 1, 2 with `g` = 0, 0x20, 0x30:
   1. Force (1, 2) <- `g`.
   2. Entry 70 with the address of a four-word buffer on the stack.
   3. Copy the four words to `S16[152 + 8i]`, `S16[154 + 8i]`,
      `S16[156 + 8i]`, `S16[158 + 8i]`.
5. Entry 52 with 0.
6. Entry 49.
7. Load the flags, OR 0x1000 (bit 12), store.

The three gains are a read-only table of uint16_t at 0x3f400850 (the
original takes the first as the constant 0 and the other two from the
table).

1493 accesses with nothing busy and `BBCFG` bit 1 clear.

**What differs from the Wi-Fi calibration (section 3):**

| | Wi-Fi (entry 69 as called by init) | Bluetooth |
|-|------------------------------------|-----------|
| Routine | ROM entry 69 | 0x400d0584, not in the ROM table |
| Baseband gains | 0x100, 0x20, 0xa0, 0x120, 0x30 through entry 68 | 0, 0x20, 0x30 from its own table |
| Bit 1 of bus word (1, 1) | not set (fourth argument 0) | set, step 3 |
| Result | `S16[12..50]`, 5 rows, written by entry 70 in place | `S16[152..174]`, 3 rows, through a stack buffer |
| Flags bit | 19, set by the caller | 12, set by the routine |

Entry 69 with a fourth argument of 1 would make the same accesses as
steps 1 to 3; the original does not use it for Bluetooth, because the
gain list differs.

**Meaning (not normative).** As section 3, for the three baseband gain
settings Bluetooth uses (gain weights 0, 6 and 12: **Likely** 0, 6 and
12 dB). The row is chosen later from the Bluetooth baseband gain
`S16[144]` (`spec/init_baseband.md` 4.4: 0 gives row 0, 0x30 row
2, anything else row 1) (**Known**).

## 5. Entry 78, `rom_txiq_get_mis_pwr` (replaced): one pair of measurements

Observed at 0x400d6ad0..0x400d6b9f.
`void (bool sel, uint8_t att, int16_t step, int16_t *p1, int16_t *p2, bool flag)`;
`sel`, `att` and `flag` are truncated to 8 bits, `step` is taken as
int16_t. Reads no state.

1. Read `TONE1`; write
   `(old AND 0xf0000000) OR (((step >> 2) OR 0x002c0000 OR (sel << 26) OR (u8(-att) << 10)) AND 0x0fffffff)`.
   (`step >> 2` is an arithmetic shift of the signed value.)
2. `TSTEP[1:0]` <- `step AND 3`.
3. Delay 10 us.
4. `*p1` <- entry 77 with `flag` (four detector conversions,
   `spec/cal_tx_power.md` 1.7).
5. `TONE1[27:24]` <- `((sel << 3) OR ((sel XOR 1) AND 1)) AND 15`: 1
   for `sel` = 0, 8 for `sel` = 1.
6. Delay 10 us.
7. `*p2` <- entry 77 with `flag`.

So the two measurements are made with `TONE1[27:24]` = 0 and then 1
(`sel` = 0), or 4 and then 8 (`sel` = 1). The tone is left on.

Oddities, as observed:

- Unlike entry 17 this routine does not look at `TONE1` bit 29: it
  always writes the step divided by 4 and the two low bits to
  `TSTEP`, and it never writes `TSTEP[3:2]`.
- The reads of `TONE1` and `TSTEP` go through
  `esp_dport_access_reg_read` (entry 17 makes plain loads of the
  same registers).

**Meaning (not normative).**

- Bit 18 of the constant is the tone enable, [17:10] the attenuation
  and the low bits the frequency step, as in entry 17
  (`spec/cal_tx_power.md` 0) (**Known**). Bits 19 and 21 and the four
  bits [27:24] are set by this routine only.
- **Guess**, from what section 6 computes with the two readings: bits
  19 and 21 make the generator send the same real tone on both arms
  instead of a rotating (I/Q) tone, and [27:24] then choose the test
  signal: 0 = both arms in phase, 1 = one arm inverted, 4 = one arm
  alone, 8 = the other arm alone. A modulator with gain error `e` and
  phase error `f` between its arms then gives detector powers in the
  ratio `(1 - sin f) : (1 + sin f)` for the first pair and
  `1 : (1 + e)^2` for the second, which is exactly what section 6
  turns into a phase and a gain correction. Which arm is which, and
  the sign conventions, are not known.
- The detector is the TX power detector; entry 77 returns four times
  1024 times signal over reference (**Known**).

## 6. The correction search

Observed at 0x400d6ba4..0x400d6d2a.
`void (uint8_t att, int16_t step, int8_t *out, bool flag)`; `att` and
`flag` are truncated to 8 bits. Writes `out[0]` and `out[1]`. It has
the call interface of ROM-table entry 79 (`rom_txiq_cover`) but is not
installed in the table; section 7 calls it directly, and the ROM's
entry 79 is called by nothing.

All of `g`, `p`, `sg`, `sp`, `e0`, `e1` are kept as 8-bit values
(every update is modulo 256).

1. `att2 = max(s8(att - 12), 0)`. `g = p = sg = sp = 0`.
2. For `it` = 0, 1, 2, ...:
   1. If `it < 4`: `g <- u8(`entry 74 with `(s8(g), 1))`, then
      `p <- u8(`entry 74 with `(s8(p), 0))`. (So the registers are
      written, and `g` and `p` take the clamped values. From `it` = 4
      on the registers are left as they are.)
   2. `(p1, p2)` = entry 78 with `sel` = 1, attenuation `att2`, `step`
      and `flag`.
      `d = min(p1, p2)`; if `d` is 0, `d = 1`.
      `e0 = u8((((p2 - p1) << 11) / d + 16) >> 5)`, truncating division
      of 32-bit signed values, `p1` and `p2` as int16_t. `out[0] <- e0`.
   3. `(p1, p2)` = entry 78 with `sel` = 0, attenuation `att`, `step`
      and `flag`.
      `d = s16(p1 + p2)`; if `d` is 0, `d = 1`.
      `e1 = u8((((p1 - p2) << 12) / d + 16) >> 5)`. `out[1] <- e1`.
   4. If `it < 3`: `p <- u8(p - e1)`, `g <- u8(g - e0)`; next pass.
   5. Otherwise (`it` = 3..6):
      1. `sp <- u8(sp + e1)`, `sg <- u8(sg + e0)`.
      2. If entry 80 of `s8(e0)` is below 2: if entry 80 of `s8(e1)`
         is below 2 as well, leave the loop (go to step 3) with `g`
         and `p` unchanged. (Entry 80 is called for `e1` only when
         the test on `e0` passed.)
      3. If `it` is 6: `g <- u8(g - ((s8(sg) + 2) >> 2))`,
         `p <- u8(p - ((s8(sp) + 2) >> 2))`, leave the loop.
      4. Otherwise next pass.
3. Entry 74 with `(s8(g), 1)`; entry 74 with `(s8(p), 0)`. Their results
   are not used.
4. `out[0] <- g`, `out[1] <- p` (not clamped; section 7 clamps).

The loop counter is also compared with 7 after it is incremented; it
cannot be 7 there, because pass 6 always leaves the loop in step
2.5 (the one branch of these routines that cannot be reached).

Oddities, as observed:

- `d` in step 2.2 can be negative: entry 77 returns a 16-bit sum
  that wraps (`spec/cal_tx_power.md` 1.7). The division is then by a
  negative number; nothing guards it.
- The sums `sg` and `sp` are 8-bit and wrap.
- Passes 3 to 6 measure the same register setting four times.

**Meaning (not normative).**

- Three rounds of "measure the residual error, subtract it", then up
  to four measurements of what is left, whose rounded mean is
  subtracted once more. If any of those four finds both residuals
  below 2 the search stops there and keeps the setting (**Known** from
  the steps). It is a direct estimate, not a minimum search.
- `e0` is `64 * (p2 - p1) / min(p1, p2)` rounded: on the reading of
  section 5 the relative power difference of the two arms in units of
  1/64, about 0.07 dB (**Known** arithmetic on a **Guess**). `e1` is
  `128 * (p1 - p2) / (p1 + p2)` rounded: 128 times the sine of the
  phase error, one unit about 0.45 degrees (same status). The
  correction registers would then be in the same units: gain -15..15
  (about +-1 dB), phase -31..31 (about +-14 degrees).
- The single-arm pair is measured with 12 units less attenuation: one
  arm alone has half the power, and 12 units of 0.25 dB are 3 dB
  (**Known** arithmetic; **Likely** the reason), which keeps the
  detector at the same level for both pairs.
- What it converges to: the pair (gain, phase) at which both power
  differences vanish, i.e. the image of a single-sideband signal is
  nulled (**Likely**).

## 7. One TX IQ calibration

Observed at 0x400d6d60..0x400d6f45.
`void (uint16_t bb, uint16_t *row, uint16_t *out, uint8_t tone, uint8_t att, uint8_t mode)`;
`bb` is truncated to 16 bits, `tone`, `att` and `mode` to 8.

1. `IQC` bit 11 <- 1.
2. `IQC` bit 12 <- 0.
3. TX calibration mode on (`spec/cal_tx_power.md` 1.1) with argument 1
   if `mode` is 1, else 0. (With 1 it passes `PA OR 0x100` to entry
   54, which then sets bit 1 of bus word (1, 1).)
4. Force (1, 2) <- `bb`.
5. By `mode`:
   - 1: `r` = entry 47 with (1, 1); force (1, 1) <- `u16(r OR 2)`
     (a second time); then entry 55 with `row` (four words read from
     `row[0..3]`).
   - 2: entry 10 with 1 (loopback on); then entry 70 with `row`: the
     DC search runs and **writes** `row[0..3]`. `row` is not read.
   - anything else: entry 55 with `row`.
6. Read `TONE1` (through `esp_dport_access_reg_read`); keep the value
   as `saved`.
7. Level adjustment, at most four passes; `att` is an 8-bit value
   throughout:
   1. Tone on: entry 17 with (1, `tone`, `att`, 0, 0, 0).
   2. Delay 2 us.
   3. `r = s16(`entry 77 with 0`) >> 2`.
   4. If `r > 1000`: `att <- u8(att + 4)`. Otherwise, if `r > 599`:
      end the passes with `att` unchanged. Otherwise
      `att <- u8(att - 4)`.
   5. After the fourth pass the loop ends with the `att` just changed
      (it is not measured again).
8. `a = max(min(s8(att), 120), 0)`.
9. `(g, p)` = the correction search of section 6, called directly
   with (`a`, `tone`, a two-byte buffer, 0).
10. Entry 73 (calibration mode off, `spec/cal_tx_power.md` 1.2).
11. `gw` = 0x3c0 if `s8(g) > 15`; 0x440 if `s8(g) < -15`; otherwise
    `(g AND 0x1f) << 6`.
    `pw` = 31 if `s8(p) > 31`; 33 if `s8(p) < -31`; otherwise
    `p AND 0x3f`.
    `*out <- gw OR pw` (one 16-bit store).
12. Write `TONE1 <- saved` (whole word, no read).
13. If `mode` is 2: entry 10 with 0 (loopback off).
14. `IQC` bit 12 <- 1.

The result word is `(gain correction, 5 bits) << 6 OR (phase correction, 6 bits)`,
both clamped to the range entry 74 accepts: the 11-bit IQ word of the
gain memory entries (`spec/tx_power.md` 8).

Oddities, as observed:

- Step 7 wraps: from an `att` below 4 a subtraction gives 252..255,
  which the next pass hands to entry 17 as it is, and step 8 turns
  into 0. Additions can take `att` from 120 up to 136; 128 and above
  are negative as `s8` and also end as 0 in step 8, not as 120.
- In mode 2 the DC search result goes wherever `row` points. The
  only caller with mode 2 (section 8) passes a stack buffer and
  discards it.
- Step 12 writes back a word read in step 6, after entry 73 has
  already cleared the tone enable. This restores bits 19, 21 and
  [27:24], which entry 78 changed and entry 19 does not clear, and
  the attenuation and step fields. If bit 18 was set in `saved` the
  tone would be on again; on the init path it is clear.
- In mode 1 bit 1 of bus word (1, 1) is set twice: inside entry 54
  (step 3) and again in step 5.
- A `mode` other than 0, 1, 2 behaves as 0. Only 0, 1 and 2 are
  used.

**Meaning (not normative).**

- Set the transmitter up at one baseband gain with its carrier-leak
  correction in place, bring the test tone to a level the detector
  reads well, find the I/Q correction, and pack it (**Known** from the
  steps).
- Step 7 wants the mean detector ratio between 600/1024 and
  1000/1024 of the reference; it moves the tone by 4 units = 1 dB per
  pass, at most 4 dB (**Known** arithmetic on the units of
  `spec/cal_tx_power.md`).
- Mode 1 is "Bluetooth": the extra bit of bus word (1, 1), as in the
  Bluetooth DC calibration. Mode 2 is "through the loopback path":
  the loopback switch is closed, the DC words are searched afresh
  because the operating point differs (**Likely**), and the IQ
  correction found is kept apart from the normal one (section 8).
- 0x3c0 and 0x440 are +15 and -15 in the 5-bit field; 31 and 33 are
  +31 and -31 in the 6-bit field (**Known** arithmetic).

## 8. TX IQ calibration (step B7)

Observed at 0x400d2870..0x400d294b. No arguments, no result.

1. Load the flags. If bit 14 is set, return: nothing else happens.
2. `base = max(s8(S[116]) + 43, 0)`.
3. For `j` = 0, 1 with (`bb`, DC row `k`) = (0x20, 1), (0x30, 4):
   1. `x = s16(4 * (w(bb) - w(BB)) + base)`, `BB` loaded now (`w(bb)`
      is 6 and 12).
   2. `att_j = min(max(x, 0), 120)`.
   3. Section 7 with (`bb`, `&S16[12 + 8k]`, `&S16[52 + 2j]`, 128,
      `att_j`, 0).
4. Section 7 with (0x30, a four-word buffer on the stack,
   `&S16[76]`, 128, `max(att_1 - 40, 0)`, 2).
5. Load the flags, OR 0x4000 (bit 14), store.

The DC table rows 1 and 4 are read, not written. The stack buffer of
step 4 is not initialised by this routine; section 7 writes it (DC
search) before anything could read it, and nothing reads it.

4695 accesses in the emulator with seed 0 and the stock detector model
(the number depends on the readings).

**Meaning (not normative).**

- Two corrections for normal transmission: word 0 measured at
  baseband gain 0x20 (index 1), word 1 at 0x30 (index 4).
  `spec/tx_power.md` 8 uses word 0 for gain indexes 0..3 and word 1
  for index 4 (**Known**). **Guess**: the 12 dB setting switches a
  stage whose mismatch differs.
- `S16[76]`: the correction for the transmitter used as a signal
  source through the loopback path, at gain 0x30 and with the tone 40
  units (10 dB) stronger (**Known** from the steps). No specified
  procedure reads it (`spec/cal_data.md` 1.1); **Guess**: meant for
  the RX IQ calibration, which uses that path.
- `S[116]` is the TX attenuation of anchor row 3 (a copy of the
  channel 11 row), level 2, from the TX power calibration
  (`spec/cal_tx_power.md` 5); adding 43 gives
  back the tone attenuation at which the detector read that level's
  target power (43 is the `base` of `spec/cal_tx_power.md` 2)
  (**Known** arithmetic). The term `4 * (w(bb) - w(BB))` attenuates
  the tone by as much as the baseband gain of this calibration exceeds
  the gain the power calibration ran at, so the output power stays the
  same (**Likely**; 4 units per dB).
- Tone step 128: 5 MHz from the carrier on the reading of
  `spec/cal_tx_power.md` 0.
- This is why B7 comes after B6 although DC comes before: it needs the
  attenuation table (**Likely**).

## 9. Bluetooth TX IQ calibration

Observed at 0x400d0650..0x400d06f5 (file-local in the original). No
arguments, no result. A global companion at 0x400d1654..0x400d1666
loads the flags and calls it when bit 11 is clear; the Bluetooth TX
driver makes the same test and calls it directly.

1. `base = s8(S[116]) + 43` (no lower limit here).
2. For `i` = 0, 1, 2 with `g` = 0, 0x20, 0x30 (the table of section 4):
   1. `x = s16(4 * (w(g) - w(BB)) + base)`, `BB` loaded now.
   2. `att = min(max(x, 0), 120)`.
   3. Section 7 with (`g`, `&S16[152 + 8i]`, `&S16[146 + 2i]`, 32,
      `att`, 1).
3. Load the flags, OR 0x800 (bit 11), store.

4275 accesses in the emulator with seed 0 and the stock detector
model.

**What differs from the Wi-Fi calibration (section 8):**

| | Wi-Fi | Bluetooth |
|-|-------|-----------|
| Driver | 0x400d2870 | 0x400d0650 |
| Flag test | inside the driver (bit 14) | in the caller or the companion (bit 11) |
| Calibrations | (0x20, row 1), (0x30, row 4), then (0x30, loopback) | (0, row 0), (0x20, row 1), (0x30, row 2) of the Bluetooth DC table |
| `mode` of section 7 | 0, 0, 2 | 1, 1, 1 |
| Tone step | 128 | 32 |
| `base` | limited to 0 from below | not limited (the limit on `x` follows anyway) |
| Loopback calibration | yes, into `S16[76]` | none |
| Results | `S16[52]`, `S16[54]`, `S16[76]` | `S16[146]`, `S16[148]`, `S16[150]` |

The two forms of `base` differ only for `S[116]` below -43, which the
power calibration cannot produce (it limits its results to -24).

Both use the same `S[116]` and the same current pair `PA`, `BB`
(the Wi-Fi ones). Calibration mode on forces the Wi-Fi DC row of the
current baseband gain first; step 5 of section 7 then forces the
Bluetooth row.

**Meaning (not normative).** One correction per Bluetooth baseband
gain row, with the Bluetooth path selected (**Likely**). Tone step 32
is 1.25 MHz on the reading of `spec/cal_tx_power.md` 0: inside the
narrower Bluetooth filter (**Likely** the reason).

## 10. Hook-level contracts

Each hook replaces one routine of the original and can be replaced on
its own. All state is in the original's variables at the addresses
given; a hybrid build exchanges them through the map of
`spec/hybrid_link.md` (d). None of the four uses a variable that is
private to these routines: everything they read or write is in `S` or
is the current pair.

Common: the ROM table is installed; the RF half has run; the
"initialised" byte (0x3ffb0044) is 1 (it decides what the I2C access
of entry 10 does, section 1.2); `TONE1` bit 29 is as init set it
(entry 17 reads it).

### 10.1 `cedar_hook_tx_dc_cal` (section 3)

- Called only while flags bit 19 is clear; the caller sets the bit.
- The body is entry 69 with (`&S[12]`, `PA`, `BB`, 0).
- Reads: `PA` (0x3ffb0008), `BB` (0x3ffb000a); nothing else.
- Writes: `S16[12..50]` (the TX DC table, 20 words, each 0..511).
- Hardware on return: parallel bus memory-driven; forced words as
  entry 52 with 0 leaves them, the four DC words holding row 4;
  `DCC[23:0]` = 0x113cf0. Sample clocks, tone, detector and `IQC`
  untouched.

### 10.2 `cedar_hook_tx_iq_cal` (section 8)

- Called always; must do nothing when flags bit 14 is set, and sets
  the bit otherwise.
- Reads: flags; `S[116]` (TX attenuation, anchor row 3, level 2);
  `PA`, `BB`; TX DC table rows 1 and 4 and the row of the current
  baseband gain (calibration mode on, three times).
- Writes: `S16[52]`, `S16[54]` (TX IQ words), `S16[76]`; flags bit
  14. It does not write the TX DC table.
- Calls `set_xpd_sar(1)` three times (entry 71 inside calibration
  mode on; `spec/cal_tx_power.md` 10).
- Hardware on return: calibration mode off; `IQC` bits 11 and 12
  set, `IQC[4:0]` and `[10:5]` holding the correction of the loopback
  calibration; `TONE1` as it was on entry, `TSTEP[1:0]` = 0; I2C
  0x67/1/0 bit 6 = 0; `TRX[17:16]` and `TRX[15:14]` = 0 (both sample
  clocks gated off by entry 10); the four DC words holding the
  loopback search result; `DCC[23:0]` = 0x113cf0; detector left on.

### 10.3 `cedar_hook_bt_tx_dc_cal` (section 4)

- Called only while flags bit 12 is clear; sets the bit itself.
- Reads: flags (for the update), `PA`, `BB`.
- Writes: `S16[152..174]` (12 words); flags bit 12.
- Hardware on return: as 10.1, the four DC words holding Bluetooth
  row 2.

### 10.4 `cedar_hook_bt_tx_iq_cal` (section 9)

- Called only while flags bit 11 is clear; sets the bit itself.
- Reads: flags (for the update); `S[116]`; `PA`, `BB`; the TX DC
  table row of the current baseband gain; `S16[152..174]`.
- Writes: `S16[146]`, `S16[148]`, `S16[150]`; flags bit 11.
- Calls `set_xpd_sar(1)` three times.
- Hardware on return: calibration mode off; `IQC` bits 11 and 12 set,
  the correction fields holding the third result; `TONE1` as on
  entry, `TSTEP[1:0]` = 0; `TRX[17:16]` = 0 (`TRX[15:14]` not
  touched); detector left on.

### 10.5 What couples them, and to the rest

- B3 before everything that uses calibration mode on (B4, B6, B7,
  B10): they force a row of the TX DC table.
- B6 before B7 and before the Bluetooth IQ calibration: `S[116]` and
  the current pair, which B6 may change.
- Bluetooth DC before Bluetooth IQ: `S16[152..174]`.
- Nothing here reads a result of the IQ calibrations; they are
  consumed by the gain memory writers (`spec/tx_power.md` 8,
  `spec/init_baseband.md` 4.4).
- No call of the retune, no I2C besides entry 10, no diagnostic print
  unless entry 48 finds forced mode not taken.

## 11. State

All in `spec/state.md` or `spec/cal_data.md` already; the access made
here:

| Address | Type | Meaning | Global or local | Access |
|---------|------|---------|-----------------|--------|
| 0x3ffb0058 (`S[0]`) | uint32_t | calibration-done flags | global | bit 14 tested and set (8); bits 12, 11 set (4, 9); bit 19 by the caller of 3 |
| 0x3ffb0064 (`S[12]`) | uint16_t[5][4] | TX DC table | global (part of `S`) | written (3); read (7, calibration mode on) |
| 0x3ffb008c (`S[52]`) | uint16_t[2] | TX IQ words | global | written (8) |
| 0x3ffb00a4 (`S[76]`) | uint16_t | IQ word of the loopback calibration ("one further IQ-format word" of `spec/cal_data.md`) | global | written (8) |
| 0x3ffb00cc (`S[116]`) | int8_t | TX attenuation, anchor row 3, level 2 | global | read (8, 9) |
| 0x3ffb00ea (`S[146]`) | uint16_t[3] | Bluetooth TX IQ words | global | written (9) |
| 0x3ffb00f0 (`S[152]`) | uint16_t[3][4] | Bluetooth TX DC table | global | written (4); read (9) |
| 0x3ffb0008 | uint16_t | current PA code | global | read |
| 0x3ffb000a | uint16_t | current baseband gain | global | read |
| 0x3ffb0034 | pointer | `g_phyFuns` | global | read |
| 0x3ffb0044 | uint8_t | initialised | global | read by the I2C accessors under entry 10 |

Initial values: all zero except the current pair (set by init before
B3). The routines have no static variables of their own.

Read-only data, file-local in the original, contents given in the
steps: the four gains of entry 68 (8 bytes at 0x3f4008ec) and the three
Bluetooth gains (6 bytes at 0x3f400850).

Routines that are file-local in the original (lower-case type letter
in `symbols.txt`): 0x400d0584 (section 4) and 0x400d0650 (section 9).
Their global companions 0x400d1638 and 0x400d1654 are what a hybrid
shim calls (`spec/hybrid_link.md` (d)). Everything else named here is
global: 0x400d6744, 0x400d679c, 0x400d6958, 0x400d69b8, 0x400d6ad0,
0x400d6ba4, 0x400d6d60, 0x400d2870.

## 12. How this was checked

A model was written in Python from the steps of this file (scratch,
not in the repository), on top of the model of
`spec/cal_tx_power.md` 9 for the procedures specified elsewhere. The
original was run in the emulator, the four routines were bracketed
(state before, every access with its call chain, state after) and the
model was replayed over each bracket: a read takes its value from the
trace and must have the same address and kind (through
`esp_dport_access_reg_read` or plain); writes, I2C accesses and
delays must be identical; at the end the model's image of
0x3ffb0000..0x3ffb02ff must equal the original's, byte for byte.

The stock model answers the comparator and the detector with
seed-derived constants: every DC search then walks one fixed path and
every IQ search stops at pass 3 with both residuals 0. So further
models were put on top (scratch): comparator "rand" (bits 31 and 30
random at every read), "radio" (each bit is the sign of forced word
minus a hidden value per word and gain, hidden values also outside
0..511) and "noisy" (radio with 10 % wrong answers); "busy" (bit 24
of `DCC` reads 0 for up to five reads after a start, `PD[26:24]`
non-zero likewise); detector "rand" (every result random), "radio"
(the reading follows the tone attenuation, `TONE1[27:24]` and the two
`IQC` fields as in the notes of sections 5 and 6, with a hidden gain
and phase error) and fixed tables that make the 16-bit sums of entry
77 wrap.

Whole initialisation, `register_chipv7_phy` with ESP-IDF's default
init data, all four routines compared in each run:

| Mode | Model | Seeds | Accesses compared | Result |
|------|-------|-------|------------------:|--------|
| full | forced, fold, burst; stock | 0..3 | 50364 | identical |
| full | comparator radio, detector radio, busy | 0..3, 39..60 | 396206 | identical |
| full | comparator rand, detector rand, busy | 4..9 | 109801 | identical |
| full | comparator noisy, detector radio, busy | 10..15 | 81186 | identical |
| full | forced, fold, **i2c**; comparator radio, detector rand, busy | 16..19 | 73106 | identical |
| full | forced, fold, i2c; stock | 20..22 | 37530 | identical |
| full | "zero" defaults; comparator rand, detector rand | 23..26 | 68502 | identical |
| full | the detector models of `spec/cal_tx_power.md` (rand, radio) | 27..34 | 127367 | identical |
| partial, stored data of a full run | comparator radio, detector radio, busy | 35..38 | 58089 | identical |
| full | forced, fold, i2c, **volatile**; radio, busy | 61..64 | 65298 | identical |

Direct calls on a machine that had completed a full init, with random
state (`S[116]` over the byte range, current pair with random and
out-of-table baseband gains and PA codes with bit 8, random DC tables,
flags, `TONE1` bit 29, `IQC`), random arguments and the models above
chosen per case: 2510 cases, 5.97 million accesses, results and output
buffers compared too. All identical. Called this way: entry 69 (fourth
argument 0 and not 0), entry 70, entry 68 (indexes inside and outside 1..4), entry 10,
entry 74 (all clamps, both fields), entry 78 (`sel` 0, 1 and other
values, negative steps, `flag` set), the search of section 6 (`att`
and `step` over their ranges), section 7 (modes 0, 1, 2 and 3, `att`
at the wrap points), the drivers of sections 4, 8 and 9, the two
companions with their flag set and clear, calibration mode on with
argument 0 and 1. 300 of the cases ran with the i2c model.

Branch coverage was measured on the original: both outcomes of every
conditional branch, conditional move, `min` and `max` inside the
address ranges of this file and of ROM entries 69, 10, 74 and 80. One
is not reached, and cannot be: the comparison of the pass counter with
7 at 0x400d6cfe (section 6).

Registers read before they are written: none in these routines.
`--stale-log` on a full init reports one such read in the whole run,
in ROM entry 89 (unit 13), and a run of 150 of the direct calls above
with the log on reports none; the
init trace is the same with `--stale real`, `zero` and `junk`
(seeds 0 and 3).

Repeatable with the stock tools (the ranges of this file show with
`--origin`):

    analysis/emu/trace_orig.py --model forced,fold,i2c --origin \
        --stale-log register_chipv7_phy @init @cal full
    analysis/emu/trace_orig.py --model forced,fold,i2c --stale junk \
        register_chipv7_phy @init @cal full
    analysis/emu/compare.py --hybrid --seeds 3 init_full

The emulator has no radio: nothing above says that the procedures
converge on a board, only that the steps are those of the original.
With the "radio" models the results look as expected: each DC word
ends at the hidden value or one code above it (0 or 511 when the
hidden value is outside the range), and the IQ words reproduce the
hidden gain and phase error, clamped to -15..15 and -31..31.

**The implementation written from this file** (`src/cedar_cal_txdc.c`,
`src/cedar_cal_txiq.c`) was compared with the original by
`analysis/emu/compare.py`, seeds 1 to 8, as host code and as Xtensa
code (`--xt`), with the stock model and with the calibration models
of `analysis/emu/machine.py` (`--model-add cal`: comparator with
hidden flip points, detector that follows tone and correction, bus
read-back, closed-loop estimator):

- `all` (38 cases; `init_badsum` runs all four routines and
  everything before them with no code of the original on our side,
  the ROM's entry 69 calling our entry 70): identical;
- `--hybrid all` (17 cases, to the end of init) with all four ours,
  each alone ours and all calibrations ours, and with `--table ours`:
  identical;
- direct calls of entries 68, 70, 78, the search of section 6,
  section 7 (modes 0, 1, 2, 3 and 255, `att` at the wrap points) and
  the drivers of sections 3, 4, 8 and 9 with random arguments and
  state, original against ours as Xtensa code (a scratch driver, not
  in the repository): 960 calls, 1.96 million accesses, identical.

Nine single-line changes made to a copy of the implementation (a
rounding constant, a clamp, which read a comparator bit is taken
from, the early-exit threshold and the like) were tried against
`init_badsum`: the stock model noticed one, the calibration models
eight. The ninth moved the upper edge of the level window of section
7 step 7.4 by 40; no seed put a reading there.

A note on the emulator: without the `i2c` model its stand-in for
entry 42 cuts the data to the field, which the ROM does not
(`spec/init_defaults.md` 2.3). It matters only for entry 10 with an
argument above 1, which nothing does.

## 13. Open points

To be checked on hardware (one board with the original alone, then
with one hook replaced at a time):

- DC words close to the original's between boots: each of
  `S16[12..50]` and `S16[152..174]` within one or two codes, and
  how much they move from boot to boot with the original alone.
- IQ words: the two sub-fields of `S16[52]`, `S16[54]`, `S16[76]`,
  `S16[146..150]` within one or two units of the original's
  (`spec/cal_synth_rc.md` 5 compares them as two signed sub-fields).
- Timing. The DC search starts a comparison 2 us after forcing the
  words and waits for bit 24 without a time-out; entry 78 waits 10 us
  after changing the tone; section 7 waits 2 us. Whether code running
  from flash with the same delays sees the same settled values.
- Whether the comparator needs the TX sample clock: entry 69 does not
  call entry 15, so during B3 the clock gate is whatever the earlier
  steps left.
- After B7 both sample clocks are gated off (entry 10 with 0). Which
  later step relies on that, or undoes it, was not followed here.
- `set_xpd_sar` is reference-counted in ESP-IDF; each calibration
  mode on calls it with 1 and nothing here calls it with 0 (as in
  `spec/cal_tx_power.md` 10).
- Whether entry 77's 16-bit wrap and the negative divisor of section 6
  occur with real readings.

Not resolved by analysis:

- The meaning of `DCC[23:2]` = 0x113cf0, of `TONE1` bits 19 and 21
  and of the four values of `TONE1[27:24]`; which arm is I.
- What bit 1 of bus word (1, 1) switches.
- Who reads `S16[76]`.
- Why word index 1 and word index 2 of the DC words are searched one
  after the other, and what the two stages are.
- The units of the two correction fields (the figures in section 6
  rest on a guess about the test signals).

## 14. Corrections to other specifications

Found while this unit was specified. **Applied** to the files named;
the list is kept as the record of what changed.

- `spec/init_overview.md`, unit 7: "the IQ step is handed rows 1 and
  4 and may rewrite them" is wrong. Rows 1 and 4 are only read; the
  one DC search the IQ step runs (loopback calibration) writes a stack
  buffer. The IQ search is not a minimisation of image power but three
  estimate-and-correct rounds and an averaged fourth (section 6).
  Entry 42 (with 38 and 40) belongs to the list of entries used
  (entry 10); entry 47 is used only with a PA code that has bit 8 set
  and by the Bluetooth forms.
- `spec/hybrid_link.md` (d): the TX IQ hook writes `S[52..55]` and
  also `S[76..77]`; the Bluetooth one `S[146..151]`. Both are
  **Known** now. They did not change in the emulator because its
  detector gives equal readings for every pair, which makes all
  corrections 0.
- `spec/cal_tx_power.md` 1.1: "Both callers pass 0" holds for that
  file's callers. Section 7 here is a third caller and passes 1 for
  Bluetooth.
- `spec/cal_data.md` 1.1: offset 76 is the IQ word of the loopback
  calibration (**Known** writer, no reader); offsets 146 and 152 are
  **Known** as to who writes them.
- `spec/rom_table.md`, meanings: entry 69 is the whole Wi-Fi DC
  calibration, not a preparation; entry 70 is one search of four words
  at the gain already forced; entry 74 clamps and writes one of two
  fields of 0x3ff450dc and returns the clamped value; entry 78
  measures the tone power in two generator configurations (not for
  two trial corrections); entry 79 is not called by anything in the
  library, which has a routine of the same interface that it calls
  directly; entry 68's values are **Known** (table at 0x3f4008ec).
- `spec/init_baseband.md` 6.2, meaning of 0x3ff450dc bit 12: the use
  here (cleared around the TX IQ search, while entry 74 writes the
  correction fields) points to the TX correction, not RX.
