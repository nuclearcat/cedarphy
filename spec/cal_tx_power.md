# TX capacitor tuning, supply and temperature reference, TX power calibration

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF; ROM addresses are
those of the revision 0 ROM ELF. Units 8 and 9 of
`spec/init_overview.md`: steps B4, B5 and B6 of the baseband half
(`spec/init_baseband.md` 1), the bodies behind the hooks
`cedar_hook_tx_cap_tune` (flags bit 18), `cedar_hook_supply_temp_ref`
(bit 22) and `cedar_hook_tx_power_cal` (bit 20).

Status: all three procedures and every helper they call are specified
and were replayed against emulator traces of the original (section 9).
Section 6 settles the open point of `spec/tx_power.md` 9.

Specified elsewhere and only called here: the parallel bus primitives
and sample clock gate (ROM-table entries 43, 46, 47, 48, 49, 52, 54,
55 and 15: `spec/init_defaults.md` 3 and 4.1), the internal I2C
accessors (entries 40, 41, 42: `spec/init_defaults.md` 2), the detector
switch-on (entry 71: `spec/init_baseband.md` 7.7 with
`spec/tx_tracking.md` 4 and 5), reading the eight detector results
(entry 75: `spec/tx_tracking.md` 9.2), the logarithm (entry 93:
`spec/tx_tracking.md` 9.3), the baseband gain index (entry 67:
`spec/tx_power.md` 8), the TX capacitor registers (entry 91:
`spec/channel_change.md` 7.3), the synthesiser retune
(`spec/channel_change.md` 4), the target power backoff (entry 99:
`spec/tx_power.md` 1) and the analogue gain selection
(`spec/tx_power.md` 9).

## Contents

0. Conventions, registers, notation
1. Shared helpers: calibration mode, test tone, detector
2. Attenuation search per level (entry 97)
3. TX capacitor tuning (unit 8, step B4)
4. Supply and temperature reference (unit 9, step B5)
5. TX power calibration (unit 9, step B6)
6. The uninitialised reference of the analogue gain selection
7. Hook-level contracts
8. State
9. How this was checked
10. Open points
11. Corrections to other specifications

## 0. Conventions, registers, notation

As in `spec/init_defaults.md` 1:

- "Read" of a peripheral register means through
  `esp_dport_access_reg_read(address)`. **Plain load** means the
  original reads the address directly; only the ROM functions of
  sections 1.3 and 1.4 do that here, and they use the 0x6000xxxx view
  of the register (the same register as 0x3ff4xxxx).
- Writes are plain 32-bit stores. `R[h:l] <- v` and "bit n <- b" are
  one read followed by one write that replaces the field and keeps the
  rest; every such line is its own read-modify-write.
- Delays are `ets_delay_us`.
- "Entry n" is a call through the ROM function table (`g_phyFuns`).
  Where a step says "directly" the original calls the routine by
  address and not through the table; for trace equivalence the two are
  the same.
- I2C fields are written block/host/register `[msb:lsb]`. "I2C field
  `<-` v" is entry 42 (read the register, replace the field, write);
  "read I2C field" is entry 41.
- `int8(v)`, `int16(v)`: the low 8 or 16 bits of `v` taken as a signed
  number. `u8(v)`, `u16(v)`: the low bits as an unsigned number.
  `a / b` with "truncating": integer division rounding toward zero.
  `>>` on a signed value is an arithmetic shift (rounds toward minus
  infinity).
- `S` is the saved calibration block at 0x3ffb0058, `S[i]` its byte
  `i`, `S16[i]` the 16-bit little-endian value at offset `i`. `BP` is the
  board parameter block at 0x3ffb01a8 (both in `spec/state.md`).
  "Flags" is the 32-bit word `S[0..3]`.
- "Diagnostic print" is a call of `phy_printf`; the wording is free.

Registers (labels of existing specs reused; new labels are
provisional):

| Label | Address | Fields used here |
|-------|---------|------------------|
| `PF`, `TRX` | 0x3ff46094, 0x3ff460a0 | through the parallel bus entries and entry 15 only |
| `TSTEP` | 0x3ff450a8 (used as 0x600050a8) | [1:0], [3:2] |
| `TONE1` | 0x3ff460b8 (used as 0x600060b8) | [9:0] or [27:0] step, [17:10] attenuation, bit 18 enable, bit 29 (read), [31:28] kept |
| `TONE2` | 0x3ff460bc (used as 0x600060bc) | the same fields for the second tone |
| | 0x3ff460c0 | bit 7 |
| `BKO` | 0x3ff460f8 | four bytes, byte `j` at bits `[8j+7:8j]` |
| `PD` | 0x3ff4e050 | bit 1, [26:24] (bit 0, [7:6] through entry 71) |
| `PD2` | 0x3ff4e05c | bits 21, 23 |
| `SD0..SD7` | 0x3ff4e080 + 4i | [11:0], through entry 75 |
| `SENS_SAR_MEAS_WAIT2_REG` | 0x3ff4880c | [19:18], through `set_xpd_sar` |
| `SENS_SAR_START_FORCE_REG` | 0x3ff4882c | bit 4, [7:5] |
| `SENS_SAR_ATTEN2_REG` | 0x3ff48838 | [31:30] |
| `SENS_SAR_READ_CTRL2_REG` | 0x3ff48890 | bit 27 |

Internal I2C, block 0x6b, host 2:

| Register | Field | Use |
|---------:|-------|-----|
| 1 | [3:0] | TX capacitor code 0 |
| 2 | [3:0] | TX capacitor code 1 |
| 2 | [6:4] | TX capacitor code 2 |
| 9 | bit 7 | supply measurement path |

**Meaning (not normative).**

- `TONE1`, `TONE2`: the two baseband test-tone generators (**Likely**).
  Bit 18 switches a tone on (**Known** from entries 17 and 19: start
  sets it from its first argument, stop clears it). [17:10] is the
  tone's attenuation as a negative 8-bit number (the functions store
  minus the attenuation); one unit is 0.25 dB (**Likely**: the
  attenuation search of section 2 moves it by exactly the power error
  it measures in 0.25 dB). The step is the tone frequency in units of
  160 MHz / 4096 when bit 29 is set and 160 MHz / 1024 when it is
  clear (**Likely**, from ROM entry 18, which converts MHz with a
  factor of 128/5 or 32/5 before calling entry 17). With bit 29 set
  the two low bits of the step go to `TSTEP`. Init sets bit 29
  (`spec/init_defaults.md` 6.3), so the step 128 used throughout this
  file is a tone 5 MHz from the carrier (**Known** arithmetic on that
  reading).
- `PD` bit 1: **Likely** "start one detector conversion", edge
  sensitive (always written 0 then 1). `PD[26:24]`: state of the
  conversion state machine, 0 = idle (**Likely**,
  `spec/tx_tracking.md`).
- `PD2` bit 23: **Likely** routes the supply-voltage divider instead
  of the power detector into the conversion, together with I2C
  0x6b/2/9 bit 7 on the analogue side; both are set only around the
  supply measurement (section 4.2). `PD2` bit 21: **Guess** a
  power-down or test bit; it is only ever cleared.
- `SENS_SAR_START_FORCE_REG` bit 4 is `SENS_SAR2_EN_TEST` and [7:5]
  `SENS_SAR2_PWDET_CCT`; `SENS_SAR_READ_CTRL2_REG` bit 27 is
  `SENS_SAR2_PWDET_FORCE` (**Known** names, `soc/sens_reg.h`).
  **Likely** `SAR2_EN_TEST` selects ADC2's internal test input, which
  is where the supply divider arrives.
- `BKO`: receives the backoff found for each anchor channel
  (section 5.2). Nothing in the library reads it. **Guess**: a
  front-end register without hardware function that the vendor uses
  to make the result visible to test software or to another library.
- Block 0x6b: the RF transmitter (`spec/glossary.md`). The three
  capacitor codes tune its output network (**Likely**).

## 1. Shared helpers

### 1.1 TX calibration mode on

Observed at 0x400d6958..0x400d69b2. One argument `m`, of which the low
8 bits are used. The callers in this file pass 0. Two callers
outside it pass 1, which is the case in which entry 54 reads and
rewrites bus word (1, 1) (`spec/init_defaults.md` 3.9): the
Bluetooth TX power calibration (`spec/cal_bt_tx.md` 2.2) and the TX
IQ calibration in its Bluetooth mode (`spec/cal_tx_dc_iq.md` 7
step 3; modes 0 and 2 pass 0).

1. Entry 48 (parallel bus forced mode), no arguments.
2. Entry 54 (transmit chain on) with
   (`current PA code OR (m << 8)`, current baseband gain): the two
   uint16_t at 0x3ffb0008 and 0x3ffb000a.
3. `g` = entry 67 (baseband gain index) of the current baseband gain,
   loaded again.
4. Entry 55 (force the four DC words) with the four words of TX DC
   table row `g`: `S16[12 + 8g]`, `S16[14 + 8g]`, `S16[16 + 8g]`,
   `S16[18 + 8g]`.
5. Entry 15 (TX sample clock) with 1.
6. Entry 71 (detector on), no arguments.

**Meaning (not normative).** Puts the transmitter under software
control for a calibration: analogue blocks driven by forced words
instead of the gain memory, the transmit chain powered with the
current analogue gain and the carrier-leak corrections that belong to
it, the DAC clock running, the power detector and its ADC on
(**Likely**). `m` in bit 8 of the PA word would make entry 54 set
bit 1 of bus word (1, 1) (`spec/init_defaults.md` 3.9); it is 0 here
(**Known**). The same routine is used by units 7 and 10.

### 1.2 Entry 73, `rom_txcal_work_mode` (replaced): calibration mode off

Observed at 0x400d69b8..0x400d69e5. No arguments.

1. Entry 19 with 1 (section 1.4).
2. Entry 15 with 0.
3. Entry 52 (receive chain words) with 0.
4. Entry 49 (parallel bus memory-driven mode).

**Meaning (not normative).** Tone off, DAC clock off, receive chain
words forced once, bus back to the gain memory (**Likely**). The
detector stays as entry 71 left it.

### 1.3 Entry 17, `rom_start_tx_tone_step`

ROM 0x400035d0..0x400036ad, not replaced. Arguments
`(en1, step1, att1, en2, step2, att2)`: `en` low 8 bits, `step` as
int16_t, `att` low 8 bits. All accesses are **plain loads** and
stores at 0x600060b8 (`TONE1`), 0x600060bc (`TONE2`) and 0x600050a8
(`TSTEP`).

Let `n1 = u8(-att1)`, `n2 = u8(-att2)`.

1. Load `TONE1`. If bit 29 is 1:
   1. load `TSTEP`, store with `[1:0]` replaced by `step1 AND 3`;
   2. load `TSTEP`, store with `[3:2]` replaced by `step2 AND 3`;
   3. `s1 = (step1 >> 2) AND 0x0fffffff`, `s2 = (step2 >> 2) AND 0x0fffffff`
      (arithmetic shifts of the int16_t values).

   Otherwise `s1 = step1 AND 0x0fffffff`, `s2 = step2 AND 0x0fffffff`
   (the sign-extended values), and `TSTEP` is not touched.
2. Load `TONE1` (a second load in both cases); store
   `(old AND 0xf0000000) OR s1 OR (en1 << 18) OR (n1 << 10)`.
3. Load `TONE2`; store
   `(old AND 0xf0000000) OR s2 OR (en2 << 18) OR (n2 << 10)`.

Five accesses with bit 29 clear, nine with it set. The fields are
OR-ed without masks; with the arguments used in this file
(`en` 0 or 1, steps 0..255) they do not overlap.

Every call in this file is `(1, tone, att, 0, 0, 0)` with `tone` = 128
at all call sites of the init path: it is written "tone on at `att`"
below.

### 1.4 Entry 19, `rom_stop_tx_tone`

ROM 0x40003f98 onward, not replaced. One argument. With 1: plain load
of 0x600060b8, store with bit 18 cleared. (With 2 the same on
0x600060bc, with 3 on 0x600060c4, with anything else nothing. Only 1
is used.) Written "tone off" below.

### 1.5 Entry 76, `rom_get_fm_sar_dout` (replaced): one detector conversion

Observed at 0x400d6a00..0x400d6a9c.
`int16_t (int16_t *sig, int16_t *ref)`.

1. `PD` bit 1 <- 0.
2. `PD` bit 1 <- 1.
3. Delay 10 us.
4. Read `PD` until `[26:24]` is 0 (at least one read, no limit, no
   delay between reads).
5. `d[0..7]` = entry 75 (eight reads, `SD0` to `SD7`;
   `d[i] = (NOT value) AND 0xfff`).
6. `r = d[6] + d[7]`.
   `*sig = d[2] + d[3] - r` if `d[2] + d[3] >= r`, else 0.
   `*ref = d[4] + d[5] - r` if `d[4] + d[5] >= r`, else 0.
7. Return `(d[3] + d[4] + d[5] + d[6]) >> 2`.

`d[0]` and `d[1]` are not used. The return value is used by nothing
on these paths (entry 77 would use it with a non-zero argument).

### 1.6 Entry 94, `rom_get_power_db`: detector power

ROM 0x40005fc8..0x40006002, not replaced. `int16_t (uint16_t off)`.

1. `(sig, ref)` = entry 76.
2. Return `int16(off + L(sig) - L(ref))`, where `L(x)` is entry 93
   with `(x, 3)` (`spec/tx_tracking.md` 9.3), called first for `sig`
   and then for `ref`.

Written `P()` below when `off` is the detector offset `O` (uint16_t
at 0x3ffb0252) loaded at that moment.

### 1.7 Entry 77, `rom_txtone_linear_pwr`: linear tone power

ROM 0x40005290..0x400052d0, not replaced. `int16_t (bool flag)`, low
8 bits used; this file calls it with 0 only.

`acc = 0`. Four times: `(sig, ref)` = entry 76, `mean` its return
value; if `ref` is 0, `ref` <- 1; add to `acc` the value
`(sig << 10) / ref` (truncating) when `flag` is 0, or `mean` when it
is not; `acc <- int16(acc)` after each addition. Return `acc`.

The sum is kept in 16 bits: four ratios of 8192 or more (signal more
than eight times the reference) wrap to a negative result. As
observed; section 3.2 compares the wrapped value.

### 1.8 Entry 95, `rom_meas_tone_pwr_db` (replaced): tone power

Observed at 0x400d7f58..0x400d7fac. `int16_t (int8_t att)`; the low 8
bits of `att` are used.

1. Tone on at `u8(att)` (entry 17 with (1, 128, `u8(att)`, 0, 0, 0)).
   No delay follows.
2. `sum = 0`. Four times: `sum <- int16(sum + P())`. `O` is loaded
   again for each of the four.
3. Tone off.
4. Return `int16((sum + 4) / 8)`, truncating.

**Meaning (not normative).**

- One conversion delivers eight ADC results. **Likely** `d[6], d[7]`
  are the ADC baseline, `d[4], d[5]` a reference level and
  `d[2], d[3]` the detector output (`spec/tx_tracking.md` 9.1 reads
  the same eight words in the background loop, there with three
  signal samples). `sig` and `ref` are both "twice (mean minus
  baseline)".
- `P()` is 48 units per factor of two of `sig / ref` plus the offset
  `O`. For a detector whose output is proportional to power that is
  16 units per dB, so `P()` reads in 1/16 dBm once `O` (0x120 = 288 =
  18 dB, or 0x138 = 312 = 19.5 dB with the board's power-detector
  option) is right for the board (**Likely**; the same unit as
  `spec/tx_tracking.md` 2.2).
- Entry 95 returns the mean of four readings divided by two: 1/8 dBm
  (**Known** arithmetic on that reading). Section 2 uses the mean of
  two readings divided by four: 0.25 dBm, the unit of the target
  table.
- Entry 77 returns four times 1024 times the linear ratio: a power
  figure without logarithm, used where only "more or less" matters
  (**Known** arithmetic).
- The 10 us delay and the wait for idle are the conversion time
  (**Likely**). Entry 95 starts converting with no settling time after
  switching the tone on; section 2 waits 2 us (**Known** from the
  steps; whether the hardware needs it is open).

## 2. Entry 97, `rom_rfcal_pwrctrl` (replaced): attenuation search per level

Observed at 0x400d7fc0..0x400d81e1. The callers of this file call it
directly, not through the table.

`void (uint8_t tone, uint8_t *T, uint8_t n, uint8_t base, int8_t *out, uint16_t off, int8_t start, bool print)`

`tone`, `n`, `base` are truncated to 8 bits, `off` to 16; of `start`
and `print` the low byte is used. `T[0..n-1]` are target powers
(uint8_t, 0.25 dBm), `out[0..n-1]` receives one int8_t per target.
`n` is 1 or 6 at every call. (With `n` = 0 or above 128 the original
makes no measurement and runs steps 3 and 4 on bytes outside the
arrays; no caller does that and an implementation may do anything
memory-safe.)

1. `delta = 0` (int16_t).
2. For `k = n - 1` down to 0:
   1. `target = T[k]`. If `k < n - 1`:
      `delta <- int16(delta + T[k+1] - T[k])`.
   2. `prev = 2`, `it = 0`.
   3. Measurement pass:
      1. `att = int8(start) - int8(-delta)`, limited to 0..100.
         (`int8(-delta)` is the low byte of the negated value taken as
         signed: for `delta` in -127..127 this is `start + delta`.)
      2. Entry 17 with (1, `tone`, `att`, 0, 0, 0).
      3. Delay 2 us.
      4. `r1` = entry 94 with `off`; `r2` = entry 94 with `off`.
         `m = (int16(r1 + r2) + 4) >> 3`; if `m < 0`, `m = 0`.
      5. `err = m - target`, limited to -24..24.
      6. If `print` is not 0: diagnostic print (`it`, `m`, `T[k]`,
         `err`, `delta`, `att`).
      7. The pass loop ends here, keeping `att`, if any of these holds
         (tested in this order; all of them leave the same result):
         - `err == 0` and `it > 0`;
         - `err == -1` and `prev == 1`;
         - `prev == 0`;
         - `att == 0` and `err < 0`;
         - `att == 100` and `err > 0`.
      8. `delta <- int16(delta + err)` if `-2 <= err <= 2`, otherwise
         `delta <- int16(delta + err - (err >> 2))`.
      9. `it <- it + 1`. If `it == 10` the loop ends, keeping the
         `att` of this pass (`delta` has already been changed).
      10. `prev <- err`; next pass from step 3.1.
   4. `out[k] <- max(int8(att - base), -24)`.
3. If `out[n-1] - out[0] > 50` (both as int8_t):
   `out[0] <- int8(out[n-1] - 50)`.
4. Tone off (entry 19 with 1).

`delta` is not reset between levels: the search for level `k` starts
at the attenuation the previous level ended with, moved by the
difference of the two targets.

**Meaning (not normative).**

- For each target, from the lowest power (highest index) to the
  highest, the tone attenuation is adjusted until the detector reads
  the target: `m` is the measured power in 0.25 dBm (mean of two
  readings, rounded), `err` how much too strong the tone is, and the
  attenuation is raised by `err` (**Known** arithmetic, on the units
  of section 1). Errors above 2 units are applied at 3/4 (rounded
  toward more attenuation), **Likely** to damp overshoot when the PA
  is not linear. A single correction is limited to 6 dB.
- The exits: on target after at least one correction; hunting between
  +1 and -1 (previous error +1, now -1: the lower of the two powers is
  kept); the previous pass was already on target (this happens only
  when the very first pass was: such a level is measured once more
  and then accepted); attenuation at a limit and the error asks for more; ten
  passes (**Known** from the steps).
- `out` is the attenuation relative to `base`. Every caller passes
  43: **Guess** 43 units (10.75 dB) is the tone attenuation at which
  the tone's power equals that of a modulated frame at digital gain 0,
  so that `-out[k]` is directly the digital gain for level `k`
  (`spec/tx_power.md` 3 negates these values to get slot gains).
- Limits: attenuation 0..100 (25 dB); result not below -24 (no more
  than 6 dB of digital gain above nominal); the spread between the
  highest and the lowest level not above 50 (12.5 dB), by raising
  `out[0]` (**Known** arithmetic). **Guess**: the last one guards
  against a top level the PA cannot reach, where the search runs to
  attenuation 0.
- `start` is where the search begins for the lowest level; callers
  keep it in the variable `ATT0` (0x3ffb002e) so that each search
  starts near where the last one ended.

## 3. TX capacitor tuning (unit 8, step B4)

### 3.1 Driver

Observed at 0x400d7dd4..0x400d7f4f. No arguments, no result.

1. Load the flags. If bit 18 (0x40000) is set: return. Nothing else
   is done.
2. TX calibration mode on (section 1.1) with 0.
3. I2C 0x6b/2/1 `[3:0] <- 15`; I2C 0x6b/2/2 `[3:0] <- 7`;
   I2C 0x6b/2/2 `[6:4] <- 3` (three entry 42 calls, so register 2 is
   read and written twice).
4. `att = 80` (uint8_t). For `i` = 0, 1, 2 with channel 1, 6, 11:
   1. Synthesiser retune (`spec/channel_change.md` 4) with (channel,
      crystal select `BP[1]`, frequency offset 0).
   2. Only for `i = 0`, the attenuation window, at most four rounds:
      1. tone on at `att`; delay 2 us;
      2. `v = u16(P() >> 2)`; `e = int16(v - 40)`;
      3. if `-3 <= e <= 3`: the window is met, go to step 4.2.5;
      4. `att <- u8(att + e)` if `e >= 1`, else
         `att <- u8(att + (3 * e) / 4)` (truncating); then
         `att <- int8(att)` limited to 0..120. After the fourth round
         go on with this `att` without measuring it;
      5. `ATT0` (uint8_t at 0x3ffb002e) <- `u8(att - 8)`.

      The tone is left on.
   3. Entry 92 (section 3.2) with (128, `att`, 0, address of
      `S[64 + 3i]`).
5. `S[75] <- S[72]`, `S[73] <- S[70]`, `S[74] <- S[71]` (loads first,
   then the three stores).
6. Entry 73 (calibration mode off, section 1.2).
7. Load the flags, OR 0x40000, store.

The channel numbers 6 and 11 come from a constant table of the
original (three bytes 1, 6, 11 at 0x3f4008e8, file-local).

### 3.2 Entry 92, `rom_rfcal_txcap` (replaced): search on one channel

Observed at 0x400d7bb8..0x400d7da7.
`void (uint8_t tone, uint8_t att, bool print, uint8_t *out)`; the first
three truncated to 8 bits. `out[0..2]` receives the three codes.

Fields, in this order:

| `s` | I2C field | `top` |
|----:|-----------|------:|
| 0 | 0x6b/2/1 [3:0] | 15 |
| 1 | 0x6b/2/2 [3:0] | 15 |
| 2 | 0x6b/2/2 [6:4] | 7 |

1. Entry 17 with (1, `tone`, `att`, 0, 0, 0).
2. For `s` = 0, 1, 2:
   1. `first` = read I2C field `s` (entry 41). `out[s] <- first`.
      `best = 0` (a signed 32-bit value), `down = 0`, `dir = 0`.
   2. A sweep: `code = first`. If `code <= top` (unsigned), repeat:
      1. I2C field `s <- code` (entry 42);
      2. `p` = entry 77 with 0 (section 1.7), an int16_t widened to
         32 bits;
      3. if `print` is not 0: diagnostic print (`code`, `p`);
      4. if `best >= p`: the sweep ends (`best` is kept);
      5. `out[s] <- code`;
      6. if `dir == 0`: if `code < first`, `down <- 1`; then
         `code <- u8(code - 1)`. If `dir == 1`: `code <- u8(code + 1)`;
      7. `best <- p`;
      8. if `code > top` (unsigned; this also catches the step below
         0): the sweep ends.
   3. If `down == 1`: the field is finished. Otherwise
      `dir <- dir + 1`; if `dir == 2` the field is finished; otherwise
      `first <- u8(first + 1)` and another sweep (step 2.2) follows
      with `best` as it is.
   4. If `print` is not 0: diagnostic print (`s`, `out[s]`).
   5. I2C field `s <- out[s]` (entry 42).
3. Tone off (entry 19 with 1).

So each field is swept downward from the code it holds, as long as
every step reads strictly more power than the best so far, and then,
unless a code below the starting one was an improvement, upward from
the code above the starting one against the same best value. A first
reading of 0 or less ends the downward sweep at once.

**Meaning (not normative).**

- The three codes switch capacitors of the PA driver and PA output
  network. For three channels across the band a test tone is
  transmitted and each code in turn is moved to the setting that
  gives the most detected power, a simple hill climb on a response
  that is expected to have a single peak (**Likely**). The first
  field starts from 15, the others from 7 and 3 on channel 1, and on
  channels 6 and 11 from what the previous channel ended with
  (**Known** from the steps).
- Channels 1, 6, 11 give the codes for the channel groups 1..3, 4..7
  and 8..11 of `spec/channel_change.md` 7.3; the fourth group
  (12..14) gets a copy of the third (**Known**).
- The window of step 4.2: before the first search the tone level is
  set so that the detector reads 40 +- 3 quarter dBm, that is 10 dBm
  within 0.75 dB, **Likely** the middle of the detector's range, where
  a change of the output network is seen best. Starting attenuation 80
  is 20 dB. Too little power is corrected at 3/4 of the error.
- `ATT0 <- att - 8`: the attenuation for 10 dBm less 2 dB becomes the
  starting point of the power calibration, whose first target is the
  lowest level (13 dBm with the default table, 3 dB above 10 dBm): the
  start is 1 dB on the cautious side (**Known** arithmetic,
  **Likely** intent).
- Entry 77's result can wrap (section 1.7); a wrapped, negative
  reading then looks like "no improvement" (**Known** from the steps).

## 4. Supply and temperature reference (unit 9, step B5)

### 4.1 The routine

Observed at 0x400d8ce0..0x400d8d63. One argument, which is not used
(init passes 0). No result.

1. Load the flags. If bit 22 (0x400000) is set: return. Nothing else
   is done.
2. `v` = entry 102 (section 4.2), a 16-bit value.
3. `c = 0`. If `v <= 3378` (unsigned):
   `c = u8((int8(2 * (L(v) - L(3379))) + 2) >> 2)`, with `L(x)` =
   entry 93 with `(x, 3)`, called first for `v` and then for 3379
   (`L(3379)` is 418).
4. `t` = `temprature_sens_read()` (an imported function, no
   arguments; its whole 32-bit result is used).
5. `S[90 + k] <- BP[14 + k]` for `k` = 0..5, in ascending order.
6. The 32-bit word at `S[192]` <- `(v << 16) OR (c << 8) OR t`.
7. Load the flags, OR 0x400000, store.

With `t` in 0..255 the word of step 6 is: `S[192]` = temperature
code, `S[193]` = `c`, `S16[194]` = `v`.

### 4.2 Entry 102, `rom_phy_get_vdd33` (replaced): supply measurement

Observed at 0x400d8b50..0x400d8cbf. No arguments; returns uint16_t.

1. `SENS_SAR_START_FORCE_REG` `[7:5] <- 4`
2. 0x3ff460c0 bit 7 <- 1
3. Call `set_xpd_sar(1)` (`spec/tx_tracking.md` 5).
4. `SENS_SAR_READ_CTRL2_REG` bit 27 <- 1
5. I2C 0x6b/2/9 bit 7 <- 1 (entry 42 with (0x6b, 2, 9, 7, 7, 1))
6. `SENS_SAR_START_FORCE_REG` bit 4 <- 1
7. `SENS_SAR_ATTEN2_REG` `[31:30] <- 0`
8. `PD2` bit 23 <- 1
9. `PD2` bit 21 <- 0
10. Read `PD` until `[26:24]` is 0 (at least one read, no limit).
11. `PD` bit 1 <- 0
12. `PD` bit 1 <- 1
13. Delay 10 us.
14. Read `PD` until `[26:24]` is 0 (at least one read, no limit).
15. `d[0..7]` = entry 75. `sum` = the sum of all eight (it fits 16
    bits).
16. I2C 0x6b/2/9 bit 7 <- 0
17. `SENS_SAR_START_FORCE_REG` bit 4 <- 0
18. `PD2` bit 23 <- 0
19. Return `(sum + 4) >> 3`.

`set_xpd_sar(0)` is not called, and steps 1, 2, 4, 7 and 9 are not
undone.

**Meaning (not normative).**

- Entry 102 measures the 3.3 V supply with the detector's ADC: the
  ADC is handed to the power-detector controller as in
  `spec/tx_tracking.md` 4, its input is switched to an internal
  divider of the supply (I2C 0x6b/2/9 bit 7, `SENS_SAR2_EN_TEST` and
  `PD2` bit 23, **Likely**), one conversion of eight samples is made
  and the rounded mean of the eight 12-bit results returned
  (**Known** arithmetic). Unlike a detector conversion all eight
  samples count.
- 3379 is **Likely** the ADC code of the nominal supply. **Guess** at
  the scale: if full scale 4096 corresponds to 4.0 V, 3379 is 3.30 V.
- `c`: `L` gives 48 units per factor of two, so `L(v) - L(3379)` is
  the supply ratio in 1/8 dB when taken as a voltage ratio
  (6.02 dB per factor of two), and `c` is half of it, rounded: the
  supply deficit in 0.25 dB, zero or negative (**Known** arithmetic).
  Example: `v` = 2900 gives -6, that is -1.5 dB.
- What happens to `c`: it is stored in `S[193]` and nowhere else. The
  "supply-voltage offset" of `spec/tx_power.md` 1 (int8_t at
  0x3ffb025e) is a different variable; no instruction of the library
  stores to it and it is 0 after every emulated init. So in this
  library version the measured correction is recorded but not applied
  (**Known** for the absence of a store among the references to the
  variable and for the emulator runs; **Guess** that an earlier
  version copied `c` there).
- The temperature code is the "reference temperature" of the chip at
  calibration time (**Likely**). The background loop compares against
  a different variable (0x3ffb02a1, `spec/tx_tracking.md`), which is
  set elsewhere in init; `S[192]` has no reader in the library other
  than the block copies of `spec/cal_data.md`.
- Step 5 of 4.1 is what makes the target table part of the
  calibration data: `spec/tx_power.md` and the power calibration of
  section 5 use `S[90..95]`, not the init data (**Known**).

## 5. TX power calibration (unit 9, step B6)

`ATT0` is the uint8_t at 0x3ffb002e (initial value 60, set by
section 3.1 when the capacitor tuning runs). `O` is the detector
offset, uint16_t at 0x3ffb0252, loaded where it is used. "Current
pair" is the PA code (uint16_t at 0x3ffb0008) and the baseband gain
(uint16_t at 0x3ffb000a).

### 5.1 Driver

Observed at 0x400d86f4..0x400d8797. One argument `opt`, low 8 bits
used; init passes 1.

1. Load the flags. If bit 20 (0x100000) is set: current PA code <-
   `S16[188]`, current baseband gain <- `S16[190]`; return. (This is
   `spec/init_baseband.md` 3.)
2. TX calibration mode on (section 1.1) with 0.
3. One channel (section 5.2) with (6, `opt`), then (1, `opt`), then
   (11, `opt`).
4. `S16[10] <- S16[8]`.
5. `S[114 + k] <- S[108 + k]` for `k` = 0..5, ascending.
6. Entry 73 (calibration mode off).
7. Load the flags, OR 0x100000; `S16[190]` <- current baseband gain;
   `S16[188]` <- current PA code; store the flags; `S[81] <- 14`.

### 5.2 One channel

Observed at 0x400d854c..0x400d86ce. `void (uint8_t channel, uint8_t opt)`.

Anchor index `j`: 0 for channel 1, 1 for channel 6, 2 for channel 11,
3 for every other channel. (The original takes it from an 11-byte
table for channels 1..11, at 0x3f4008dc, file-local: 0, 3, 3, 3, 3,
1, 3, 3, 3, 3, 2; and uses 3 for anything else.)

1. Synthesiser retune (`spec/channel_change.md` 4) with (`channel` as
   int8_t, crystal select `BP[1]`, frequency offset 0).
2. Entry 91 (TX capacitor registers) with (address of `S[64]`,
   `channel`).
3. If `channel == 6`: analogue gain choice (section 5.3).
4. Backoff `b` (an integer, 0 or more):
   - if `opt != 1`: `b = 0`;
   - otherwise `(b1, f)` = backoff search (section 5.4). If `b1 == 0`
     and `f == 1`: `b = 0`. Otherwise `(b2, f)` = backoff search
     again; if `b2 == 0` and (this second) `f == 1`: `b = 0`;
     otherwise `b = (int16(b1 + b2) + 1) / 2`, truncating.
5. `T'[0..5]` = entry 99 with (the six bytes `S[90..95]`, `b`):
   `T'[k] = u8(S[90 + k] - min(b, 24))`.
6. `S16[4 + 2j] <- b` (not limited to 24).
7. `BKO`: byte `j` <- `u8(b)` (one read, one write).
8. `ATT0 <- u8(ATT0 + b)`.
9. Attenuation search (section 2) with (128, `T'`, 6, 43, address of
   `S[96 + 6j]`, `O`, `int8(ATT0)`, 0). It fills `S[96 + 6j + k]`,
   `k` = 0..5.
10. `ATT0 <- u8(S[96 + 6j + 5] + 43)`.

When `opt != 1` the original reaches step 5 by two different code
paths for channel 6 and for the others; both do exactly the above.

### 5.3 Analogue gain choice

Observed at 0x400d8430..0x400d850a. No arguments. Runs once, on
channel 6, before the backoff search.

1. Entry 46 with (5, 1, current PA code); entry 46 with (1, 2,
   current baseband gain).
2. `g` = entry 67 of the current baseband gain; entry 55 with TX DC
   table row `g` (as section 1.1 step 4).
3. Attenuation search (section 2) with (128, the one byte `S[95]`, 1,
   43, a local byte, `O`, `int8(ATT0)`, 0). `r` = the result byte.
4. If `12 <= int8(r) <= 28` (the original tests `u8(r - 12) <= 16`):
   `ATT0 <- u8(r + 49)`; return. The pair is kept.
5. Otherwise: `x = int16(20 - int8(r))`. Analogue gain selection
   (`spec/tx_power.md` 9) in Wi-Fi mode with `x` and the current pair
   itself (not a copy): it stores the new PA code and baseband gain
   0x120 into the current pair and returns `x'`. If the current PA
   code is not in the table, the reference gain is 0 on this path
   (section 6; `spec/tx_power.md` 9.1, path A).
6. Entry 46 with (5, 1, new PA code); entry 46 with (1, 2, new
   baseband gain).
7. `ATT0 <- u8(69 - x')`.

The DC words forced in step 2 are not changed after step 5.

### 5.4 Backoff search

Observed at 0x400d81f8..0x400d8408. Inputs: the address of the target
table (always `S[90]`; only its first byte is used, and it is loaded
twice), the address of a flag byte. Returns int16_t `b` and the flag
`f`.

"Tone power at `a`" is section 1.8 called directly with `a`.

1. `t0 = S[90]`; `thr = 2 * t0`.
2. If `t0 > 76`: `T1 = 50`, `mode = 1`. Otherwise `T1 = u8(t0 - 26)`,
   `mode = 0`.
3. Attenuation search (section 2) with (128, the one byte `T1`, 1, 43,
   a local byte, `O`, `int8(ATT0)`, 0). `r` = the result byte.
4. `ah = u8(r + 43)`; `x = u8(r + 17)`; `ATT0 <- ah`. `last = 0`,
   `it = 0`.
5. Round:
   1. `x <- max(int8(x), 0)`. If `int8(ah) > 123`: `ah <- 123`.
   2. `p1` = tone power at `x`; then `p2` = tone power at `ah`.
   3. `diff = int16(p1 - p2)`; `below` = (`p1 < thr`); `first` =
      (`it == 0`); `stop` = false.
   4. Decision:
      - if `below` and `first` and `diff > 44` and `mode == 0`: go to
        "raise";
      - otherwise, if `mode == 0`: go to "check";
      - otherwise (`mode == 1`): `mode <- 0`; if `diff > 43` go to
        "raise", else go to "go on".

      "raise": if `diff > 44` or `below`: `mode <- 1`,
      `stop <- not below`, go to "go on". Otherwise go to "check".

      "check": if `diff > 44`: the search ends (step 6). If
      `last >= diff` and `diff > 43`: the search ends. Otherwise
      `mode <- 0` and go to "go on".

      "go on": if `p2 <= 80`, or `stop`, or `int8(ah) == 123`, or
      `x == 0`: the search ends.
   5. Move:
      - `mode == 1`: `d = p1 - thr`. If `diff > 48` and `first`:
        `c = u8(d / 2 - 1)` (truncating division) and
        `lim = 2 * int8(c)`; otherwise `c = 252` and `lim = -8`. If
        `lim < d`: `c = u8((d - 1) / 2)` (truncating). Then
        `x <- u8(x + c)`, `ah <- u8(x + 26)` (the new `x`),
        `last <- 0`.
      - `mode == 0`: `ah <- u8(x + 28)`, `x <- u8(x + 2)`,
        `last <- diff`.
   6. `it <- it + 1`. If `it == 10` the search ends; otherwise next
      round from step 5.1.
6. `f` = 1 if `diff > 48`, else 0 (the `diff` of the last round);
   store it in the flag byte. `t = 2 * S[90]` (loaded again). Return 0
   if `p1 >= t`, otherwise `int16((t - p1 + 1) >> 1)`.

With the attenuation search limited to 100, `ah` never exceeds 120
here, so the limit 123 of step 5.1 and the test `int8(ah) == 123` of
"go on" never act; they are kept because they are in the original.

**Meaning (not normative).**

- The calibration runs on channels 6, 1 and 11 and fills anchors 1, 0
  and 2 of the backoff (`S16[4..9]`) and attenuation (`S[96..113]`)
  tables; anchor 3 (channel 14) is a copy of anchor 2. Channel 6 is
  first because the analogue gain is chosen there, in the middle of
  the band (**Known** from the steps, **Likely** reason).
- Section 5.3 chooses the PA code. It finds the tone attenuation that
  gives the lowest level's target with the pair in use. If that is 55
  to 71 (digital attenuation 12 to 28 units relative to the nominal
  43) the pair stays. Otherwise the PA code whose gain brings that
  attenuation to about 20 units is selected: the same "20 units of
  attenuation at the lowest level" that `spec/tx_power.md` 7 keeps at
  run time (**Known** arithmetic, **Likely** intent). `ATT0` is then
  set a little above the expected attenuation (`r + 49` is the found
  one plus 6). After a change of the PA code the expected attenuation
  is `43 + r + x'`; `69 - x'` of step 7 differs from "that plus 6" by
  `20 - r - 2x'`, which is about `-x'`: too high when the PA gain was
  lowered, too low when it was raised. **Guess**: a sign slip in the
  original; it costs search passes, not accuracy.
- Section 5.4 measures compression. Two tone levels 26 units (6.5 dB)
  apart are compared; an ideal PA shows `diff` = 52 (in 1/8 dB).
  `diff <= 44` means the upper level is compressed by 1 dB or more,
  `diff > 48` (flag `f`) by less than 0.5 dB. The lower level starts
  where the detector reads 6.5 dB below the top target (or 12.5 dBm
  when the top target is above 19 dBm), so the upper level is at the
  top target if the PA is linear. Then, per round: while the upper
  level is below the target and not compressed, the attenuation is
  lowered by the shortfall ("raise"); while it is compressed, both
  levels are backed off by 0.5 dB ("go on" in mode 0) until the
  compression is under 1 dB. The result is how far the upper level's
  power then is below the top target, in 0.25 dB, rounded up: the
  backoff (**Likely**; arithmetic **Known**).
- `p2 <= 80`: the lower level has fallen to 10 dBm; the search gives
  up (**Known** arithmetic).
- Section 5.2 runs the search twice and averages, unless a run says
  "no backoff and less than 0.5 dB compression". The six targets are
  lowered by the backoff, at most 6 dB (entry 99), while the stored
  anchor keeps the full value; `spec/tx_power.md` 1 applies the same
  cap at run time (**Known**).
- `S[81] <- 14` at the end of 5.1: the "current channel" is set to
  14 although the radio is tuned to channel 11. **Guess**: a marker
  that no channel has been set up yet; the channel change at the end
  of init (step B16) overwrites it.
- `opt`: 1 enables the backoff search. Init always passes 1
  (**Known**); other values exist **Likely** for factory test.

## 6. The uninitialised reference of the analogue gain selection

This settles the open point of `spec/tx_power.md` 9, step 1.

The selection routine (observed at 0x4008249c..0x400825a1) takes four
arguments: the address of `x` (int16_t, in and out), the address of
the PA code (uint16_t, in and out), the address of the baseband gain
(uint16_t, out) and the mode. Its `ref` lives in the register that
would carry a fifth argument and is assigned only when a table code
equals the PA code. When none does, `ref` is the low 16 bits of what
that register holds on entry: the caller's register a14 at the call.
No caller sets it on purpose. What it holds, per call path:

| Path | Caller of the selection | Value of `ref` for a PA code not in the table |
|------|-------------------------|-----------------------------------------------|
| A | analogue gain choice, section 5.3 step 5 (0x400d8430) | **0**. The attenuation search called in step 3 keeps the constant 0 in that register and returns with it; nothing between the return and the call changes it. |
| B | apply the gain table (`spec/tx_power.md` 7, 0x400825c0), reached from the per-channel digital gain (`spec/tx_power.md` 3, 0x40082680) | **the floor level `M`** (uint8_t at 0x3ffb0045, 0..5) as loaded by step 3 of the same per-channel call (`spec/tx_power.md` 2). See the conditions below. |
| C | apply the gain table, reached from the tracking loop (`spec/tx_tracking.md` 2.5, 0x40082978) | not determined by the library: whatever an earlier, unrelated call chain left. With the committed register model: a left-over of an internal I2C access, of the firmware's critical section functions or of `phy_printf`, or a stack address, differing from call to call. (The scratch patch this section was first written with assumed that imported functions leave nothing and showed 118, the end value of the address loop of the gain memory writer.) |
| D | apply the gain table, reached from the exported routine at 0x400d17f0..0x400d1939 (a transmit test function no specification covers) | not determined |

Path B in detail. The routine of `spec/tx_power.md` 7 neither sets the
register nor calls anything before the selection, so the value is the
one last written to the same physical register by an earlier callee of
the per-channel routine. That is the routine of `spec/tx_power.md` 2,
which holds `M` there while it runs. Of what follows it (steps 4 to 7
of `spec/tx_power.md` 3), neither the limits (4.1) nor the slot
selection (6) writes the register. Two things can still change it:

- "long range" set: the slot selection then calls
  `esp_dport_access_reg_read` twice (`spec/tx_power.md` 6 step 2), a
  function of the firmware whose use of its registers is not ours to
  know. **Likely** it leaves the register alone.
- an interrupt taken while the per-channel routine's own code runs
  between its steps 3 and 8: the register is outside that routine's
  register window at that time, so an interrupt handler's calls may
  overwrite it. The channel set runs this part inside its critical
  section (`spec/channel_change.md` 1); `phy_set_most_tpw` and the
  user backoff routine (0x400d2384) do not take one.

A PA code outside the table is produced only by
`spec/tx_power.md` 5 step 3, which sets `M` to 5 in the same step. So
on path B the reference is 5 in every case that can arise from the
entry points, and the routine behaves as if the current code were
0x6f. The calibration results cannot put the current code outside the
table: section 5.3 leaves a table code, and `spec/tx_power.md` 5 step
4 turns the codes that 5.3 can produce (0x7f, 0x6f, 0x5f, 0x7a, 0x5a,
0x69, 0x75) into 0x7f, 0x6f or 0x5f.

Path C is not reached with such a code in normal operation: the step
that produces the code also sets "tracking disabled", and the tracking
loop then applies nothing.

The emulator of `analysis/emu` used to give every called routine
zeros in the registers it had not been handed, so it showed `ref` = 0
on paths B, C and D. That was a property of the emulator, not of the
original. It now models the register file as on the chip
(`analysis/emu/xtensa.py`, "Register windows"; `--stale zero` gives
the old behaviour), and the rule per path is normative in
`spec/tx_power.md` 9.1. Path B gives `M`: for example `phy_set_most_tpw(40)` after a calibration whose
lowest target was above 40 leaves PA code 0x5e, the selection runs
with `ref` = 5, and the two digital gain registers read 0xf2f8fe05 and
0xf2ececee where the stock emulator, with `ref` = 0, gives 0xedf3f900
and 0xede7e7e9.

To reproduce the original: use 0 on path A and `M` on path B. To
replace it deliberately: any rule is as defensible as the original's
(the true gain of a code such as 0x5e relative to 0x5f is about -8
units by the table of `spec/tx_power.md` 5); the choice changes the
digital gains by the difference of the two reference values and can
change which table code is written to the analogue gain memory.

For completeness, the two Bluetooth callers (not part of this file):
the Bluetooth TX power calibration (0x400d87e0..0x400d89d5) calls the
selection with the constant 8 in the register, a left-over of a
comparison just before; the Bluetooth gain table routine
(0x40080780, `spec/init_baseband.md` 4.2) does not set it, and in
emulation with the register file modelled its eight calls saw, in
order, an unrelated value and then values the selection itself had
left (its own table index). Both passed table codes in every run.

**Meaning (not normative).** The routine was **Likely** written with a
local variable that the compiler kept in a free register and that the
author assumed would always be assigned (the current code is "always"
a table code). **Known**: that it is not initialised, and where each
value comes from. Path A returning exactly 0 is the value the authors
would have wanted for the default code 0x5f (**Guess**).

## 7. Hook-level contracts

Each hook replaces one routine of the original and can be replaced on
its own, the other calibrations still running in the original. All
state is in the original's variables at the addresses given; a hybrid
build exchanges them through the map of `spec/hybrid_link.md` (d).

Common to the three: the ROM table is installed, the RF half has run
(flags bit 4 set, so the retune takes the path of
`spec/channel_change.md` 4 that uses the frequency memory), "initialised"
and "keep hardware switching off" are 1, and step B3 (TX DC table) has
run. "Retune state" below means everything
`spec/channel_change.md` 4 and 5 and `spec/synthesiser.md` 2, 4 and 5
read and write; of the variables in 0x3ffb0000..0x3ffb02ff the retune
changed only the channel data image (0x3ffb02ac, 20 bytes) and,
transiently, "software retune in progress" (0x3ffb02a5) in the runs
made.

### 7.1 `cedar_hook_tx_cap_tune` (section 3.1)

- Called always; must do nothing when flags bit 18 is set.
- Reads: flags; current pair (0x3ffb0008, 0x3ffb000a); TX DC table row
  of the current baseband gain (`S16[12 + 8g ..]`); crystal select
  `BP[1]`; detector offset `O` (0x3ffb0252); retune state.
- Writes: `S[64..75]`; `ATT0` (0x3ffb002e); flags bit 18; retune
  state.
- Hardware on return: tuned to channel 11; the three I2C capacitor
  fields hold the channel 11 result (`S[70..72]`); tone off;
  calibration mode off (section 1.2); detector left on.

### 7.2 `cedar_hook_supply_temp_ref` (section 4.1)

- Called always; must do nothing when flags bit 22 is set. Its
  argument is not used.
- Reads: flags; `BP[14..19]` (target table of the init data).
- Writes: `S[90..95]`; `S[192..195]`; flags bit 22.
- Calls `set_xpd_sar(1)` and `temprature_sens_read()`.
- Hardware on return: the register changes of section 4.2 that are
  not undone.

### 7.3 `cedar_hook_tx_power_cal` (section 5.1)

- Called only while flags bit 20 is clear, with argument 1. (The
  original's routine also has the "bit set" form, step 1 of 5.1; our
  init does that part itself, `spec/init_baseband.md` 3.)
- Reads: flags; current pair; TX DC table row of the current baseband
  gain; `S[64..75]` (through entry 91); `S[90..95]`; `BP[1]`; `O`;
  `ATT0`; retune state.
- Writes: `S16[4]`, `S16[6]`, `S16[8]`, `S16[10]`; `S[96..119]`;
  `S16[188]`, `S16[190]`; `S[81]` (14); flags bit 20; the current pair
  (in section 5.3); `ATT0`; retune state.
- Hardware on return: tuned to channel 11 with the capacitor
  registers of channel group 8..11; `BKO` bytes 1, 0 and 2 written
  (byte 3 is not); calibration mode off; detector left on.

### 7.4 What couples the three, and to the rest

- B5 before B6: the power calibration uses `S[90..95]` written by the
  reference step.
- B4 before B6: `S[64..75]` and `ATT0`.
- `ATT0` is the one variable these routines share that is not in the
  map of `spec/hybrid_link.md` (d). It is used by sections 3.1, 5.2,
  5.3 and 5.4 and by nothing else in the library (four references in
  the reference ELF). If only one of B4 and B6 is replaced, `ATT0`
  must go across: our capacitor tuning stores its result to
  0x3ffb002e for the original's power calibration, or our power
  calibration takes its start from 0x3ffb002e after the original's
  capacitor tuning. It is a global symbol of the original with
  initial value 60. With both replaced it can be private state with
  that initial value.
- The helpers of sections 1 and 2 keep no state. Entries 73, 76, 92,
  95, 97 and 102 stay the original's in the table, and the
  original's other calibrations (units 7 and 10 of
  `spec/init_overview.md`) use the calibration mode routines and the
  detector entries too; a replacement that implements them itself
  changes nothing for those callers.
- `S[192..195]` and `BKO` have no reader in the library.

## 8. State

All are global symbols in the original (`symbols.txt`: upper-case type
letters). The only file-local objects involved are constant tables in
read-only data, whose contents are given in the steps: the channel
list of section 3.1 (3 bytes at 0x3f4008e8), the anchor table of
section 5.2 (11 bytes at 0x3f4008dc), and the PA table of
`spec/tx_power.md` 9 (17 codes at 0x3f4008a0, 17 gains at 0x3f4008b4).

Already listed in `spec/state.md` or `spec/cal_data.md`, with the
access made here:

| Address | Type | Meaning | Access |
|---------|------|---------|--------|
| 0x3ffb0058 (`S[0]`) | uint32_t | calibration-done flags | bits 18, 20, 22 read and set |
| 0x3ffb005c (`S[4]`) | int16_t[4] | target power backoff anchors | written, section 5 |
| 0x3ffb0064 (`S[12]`) | uint16_t[5][4] | TX DC table | read |
| 0x3ffb0098 (`S[64]`) | uint8_t[12] | TX capacitor values | written, section 3; read, section 5 |
| 0x3ffb00a9 (`S[81]`) | int8_t | current channel | written 14, section 5.1 |
| 0x3ffb00b2 (`S[90]`) | uint8_t[6] | calibrated target power per level | written, section 4; read, section 5 |
| 0x3ffb00b8 (`S[96]`) | int8_t[4][6] | TX attenuation, anchor x level | written, section 5 |
| 0x3ffb0114 (`S[188]`) | uint16_t[2] | calibrated analogue gain pair | written (read when bit 20 is set) |
| 0x3ffb0008 | uint16_t[2] | current analogue gain pair | read; written, sections 5.1 and 5.3 |
| 0x3ffb0252 | uint16_t | detector offset `O` | read |
| 0x3ffb01a9 (`BP[1]`) | uint8_t | crystal select | read |
| 0x3ffb01b6 (`BP[14]`) | uint8_t[6] | target power table of the init data | read, section 4 |
| 0x3ffb0034 | pointer | `g_phyFuns` | read |

New here, or described more exactly than before:

| Address | Type | Size | Meaning | Initial | Access |
|---------|------|-----:|---------|--------:|--------|
| 0x3ffb002e | uint8_t (used as int8_t for the search start) | 1 | `ATT0`: tone attenuation at which the next attenuation search starts | 60 | read and written, sections 3.1, 5.2, 5.3, 5.4 |
| 0x3ffb0118 (`S[192]`) | uint8_t | 1 | temperature code at calibration (low byte of the word written in 4.1) | 0 | written |
| 0x3ffb0119 (`S[193]`) | int8_t | 1 | supply correction `c`, 0.25 dB, 0 or negative | 0 | written |
| 0x3ffb011a (`S[194]`) | uint16_t | 2 | supply reading `v` (mean ADC code) | 0 | written |

`spec/cal_data.md` lists `S[192]` as one uint32_t "supply-voltage
reading"; the layout above is the content of that word.

## 9. How this was checked

A model was written in Python from the steps of this file and of the
specifications it refers to (parallel bus, sample clock, detector on,
entries 67, 75, 91, 93, 99, the selection of `spec/tx_power.md` 9; the
retune was not modelled: its accesses were skipped by call origin).
The original was run in the emulator (`analysis/emu`), the three
routines were bracketed (state before, every access with its call
chain, state after), and the model was replayed over each bracket:
reads take their value from the trace and must have the same address
and the same kind (through `esp_dport_access_reg_read` or plain);
writes, I2C accesses, delays and diagnostic prints must be identical;
at the end the model's image of 0x3ffb0000..0x3ffb02ff must equal the
original's except for the channel data image and 0x3ffb02a5, which the
retune writes.

Because the stock register model answers every detector read with the
same seed-derived number, four detector models were used on top of it
(scratch code, not in the repository): "seed" (stock), "rand" (every
result register read is random), "radio" (the reading follows the tone
attenuation in `TONE1` and the three I2C capacitor fields, with a
seed-chosen top power, compression point, noise and supply level), and
tables built per test for the direct calls. "busy" makes `PD[26:24]`
read non-zero for up to three reads after a conversion is started.

Whole initialisation, `register_chipv7_phy` with ESP-IDF's default
init data (all three routines compared in each run):

| Mode | Model | Seeds | Accesses compared | Result |
|------|-------|-------|------------------:|--------|
| full, zeroed structure | forced, fold, burst; seed detector | 0..9 | 113108 | identical |
| full | the same; rand, busy | 0..9 | 79201 | identical |
| full | radio, busy | 0..29 | 263180 | identical |
| full, target table capped at 17 dBm and at 8 dBm | radio | 30..49, 70..79 | 231262 | identical |
| full, capped at 19 dBm | radio, busy | 50..69 | 191739 | identical |
| full | "zero" defaults | 20..24 | 55745 | identical |
| full | forced, fold, **i2c**; seed and radio detector | 10..14, 80..84 | 118666 | identical |
| partial, stored data of the first row | radio; and i2c with seed detector | 0..9, 0..4 | 144039 | identical |
| none, stored data | seed | 0..2 | 0 | routines return at once; state as specified |

Direct calls of the single routines on a machine that had completed a
full init, with random state (target tables, `ATT0`, PA codes in and
out of the table, baseband gains, detector offset, flags, `TONE1` bit
29), random arguments (`opt` 0, 1, 2; channels 1..14; `print` set;
`n` 1..6; `base`, `start`, `tone` over their byte ranges) and random
detector tables: 1500 cases on six seeds and 80 with the i2c model,
comparing also return values and output buffers. All identical.
Covered this way, among others: sections 1.5 to 1.8 and 2 alone, the
backoff search with every target range, section 5.2 for channels
other than 1, 6, 11 and for `opt != 1`, section 5.3 with a PA code
outside the table (reference 0), entry 17 with bit 29 clear, entry 77
with a non-zero argument, the diagnostic prints of sections 2 and 3.2
(as calls; their arguments are not compared).

Branch coverage was measured on the original (both outcomes of every
conditional branch and conditional move inside the address ranges of
this file, the four ROM functions and the selection routine). Not
reached, each with the reason:

- section 3.1 step 4.2.4, `(3 * e) / 4` for `e` = 0: cannot occur, 0
  is inside the window;
- a dead comparison in entry 92 at 0x400d7d68 (a counter that is 1
  there is compared with 3);
- section 2 with `n` = 0 or above 128: no caller;
- section 5.4: `ah > 123` and `ah == 123` (steps 5.1 and "go on"):
  cannot occur, see the remark at the end of 5.4;
- entry 19 with an argument other than 1: no caller in this file;
- in the selection routine: the abandoned branch noted in
  `spec/tx_power.md` 9, and "no entry below `x`" in Wi-Fi mode (needs
  `x` below -159; section 5.3 passes -37 or more).

The "last >= diff" exit of section 5.4 ("check") needed a
constructed detector table (two levels 88 reading units apart); it was
then reached and compared.

Section 6 was established with a patch of the interpreter (scratch)
that keeps the register values a callee leaves behind and hands them
to the next callee at the same depth, and records the address of the
last write to each register: `phy_set_most_tpw` with ten values,
three channel sets after each, forty tracking calls. It is now
repeatable with the committed tools, which list every such read with
the routine that left the value:

    analysis/emu/compare.py --seeds 40 --stale-log most_tpw_low
    analysis/emu/compare.py --seeds 40 --stale-log set_channel_low
    analysis/emu/compare.py --seeds 40 --stale-log set_channel_miss
    analysis/emu/compare.py --seeds 40 --stale-log tracking_miss

Repeatable with the stock tools (whole init; the ranges of this file
show with `--origin`):

    analysis/emu/trace_orig.py --model forced,fold,i2c --origin \
        --cal-out full.bin register_chipv7_phy @init @cal full
    analysis/emu/trace_orig.py --model forced,fold,i2c --origin \
        --cal-in full.bin register_chipv7_phy @init @cal partial
    analysis/emu/compare.py --hybrid --seeds 10 init_full

The emulator has no radio: nothing above says that the procedures
converge on a real board, only that the steps are those of the
original. With the "radio" detector model the results look as
expected (capacitor codes at or next to the model's optimum,
attenuation tables rising by the differences of the targets, a
backoff when the model compresses below the top target).

## 10. Open points

To be checked on hardware (one board with the original alone, the
same board with one hook replaced at a time):

- Results close to the original's between boots: `S[64..75]` equal or
  one code apart; `S[96..119]` and `S16[4..10]` within one or two
  units; the same PA code in `S16[188]`; `S16[194]` within a few
  codes; `S[192]` within a few codes. Bit-equality is not expected.
- Timing: the original converts immediately after switching the tone
  on in entry 95 and after 2 us in section 2; the waits on
  `PD[26:24]` have no time-out. Whether our code, running from flash
  with the same delays, sees the same settled readings.
- `set_xpd_sar`: ESP-IDF's function counts references
  (`spec/tx_tracking.md` 5). Entry 102 and entry 71 call it with 1
  and never with 0 on these paths; a replacement must make the same
  calls, not write the register itself.
- `temprature_sens_read` is taken to return a value in 0..255
  (**Likely**, it comes from `librtc.a`); the original ORs the whole
  result into the word of 4.1 step 6. Emulated with 0, 77, 128, 255.
- Section 6, path B: done on one board (`ROADMAP.md`, TX power
  ceiling sweep): the original's 0x3ff46004 and 0x3ff46008 are as
  computed with `ref` = 5. `esp_dport_access_reg_read` as built by
  ESP-IDF v6.1.1 does not write the register (it writes a2, a8 and a9
  of its window), so "long range" does not disturb it; not measured
  on the chip with "long range" on.
- Meaning of `BKO` (0x3ff460f8), of `PD2` bits 21 and 23, of I2C
  0x6b/2/9 bit 7, and the scale of the supply reading (3379 = 3.3 V
  is a guess).
- Whether entry 77's 16-bit wrap (section 1.7) happens with real
  readings during the capacitor search.

Not resolved by analysis:

- Why `base` is 43 and what links the tone's amplitude to the level
  of a modulated frame (section 2).
- The purpose of `S[81] <- 14`.
- Who, if anyone outside the library, reads `S[192..195]`.

## 11. Corrections to other specifications

All of the following have been applied to the files named; the list
is kept as the record of what changed and why.

- `spec/tx_power.md` 9 step 1 ("if none matches, use 0"): 0 is what
  the emulator produces, not what the original does on the chip; see
  section 6. On the per-channel path the value is the floor level
  `M`, which is 5 whenever the case arises. The current
  implementation and `compare.py` agree with each other on 0 only
  because the emulator zeroes the registers of a called routine.
- `spec/tx_power.md` (inputs, and the note on the supply-voltage
  offset) and `spec/state.md`: the supply-voltage offset at
  0x3ffb025e is not "measured once at init". Nothing in the library
  writes it; it stays 0. The measured correction goes to `S[193]`
  only (section 4).
- `spec/cal_data.md` 1.1 and `spec/state.md`: `S[192]` is three
  fields, not one supply reading: temperature code, correction,
  16-bit supply reading (section 8).
- `spec/init_overview.md`, units 8 and 9: ROM-table entry 11 is not
  called by these routines, and entry 47 only when bit 8 of the PA
  code is set (through entry 54). Entry 41 is used by unit 8 only,
  entry 40 (through entry 91) by unit 9 only. Entries 95 and 97 are
  called directly by unit 9, not through the table.
- `spec/hybrid_link.md` (d): the TX power calibration also writes the
  front-end register 0x3ff460f8, and 0x3ffb002e has to enter the map
  as soon as one of the two hooks that use it is replaced without the
  other (section 7.4).
- `spec/rom_table.md`, entry 77: "summed over four conversions" is
  right; the sum is 16-bit and can wrap (section 1.7). Entry 76
  returns, besides the two levels, the mean of four of the eight
  samples.
- `spec/tx_tracking.md`: nothing found wrong. Its sections 9.2 and
  9.3 (entries 75 and 93) were used as they are; the conversion that
  the calibrations use is entry 76 (section 1.5 here), which differs
  from entry 103 there: two signal samples instead of three, and it
  starts the conversion itself.
