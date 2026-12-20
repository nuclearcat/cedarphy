# Background TX power tracking

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF. Conventions as in
`spec/channel_change.md`: "read" of a peripheral register means
through `esp_dport_access_reg_read`, writes are plain 32-bit stores,
`R[h:l] <- v` is one read-modify-write, delays are `ets_delay_us`.
Powers and gains are in 0.25 dB unless stated.

Status: the exported `tx_pwctrl_background` and everything it reaches
are specified. Sections 1 to 8 are library code, section 9 the ROM-table
entries on this path. Checked against the emulator (see "How this was
checked").

Specified elsewhere and only referred to here: target power per level
(`spec/tx_power.md` 1), apply the gain table with analogue gain
selection and gain memory (`spec/tx_power.md` 7, 8, 9), hardware
frequency switching off and on (`spec/channel_change.md` 6), the
tuning-capacitor correction (`spec/synthesiser.md` 4).

## Overview

**Meaning (not normative).** All **Likely** unless marked.

- The chip has a detector at the PA output, read by the second SAR
  ADC. The hardware samples it during a transmitted frame and remembers
  the frame's rate code. This procedure, called by the MAC every few
  TX completions (the open MAC sources: every fourth, with arguments
  1, 0; **Known** from `main/hardware.c` there), reads
  that sample, converts it to a power in 1/16 dBm, compares it with the
  target power of the frame's rate class, and moves one global
  correction (saved block offset 184, 0.25 dB) by a small step. The
  gain table is then rewritten from it (`spec/tx_power.md` 7), so
  all gain slots move together.
- There is no loop and no wait in the measurement: one call handles at
  most one sample. Averaging is done over calls, by a leaky
  accumulator (section 9.4), after a "fast start" of four calls that
  react to single samples.
- The same call then lets the synthesiser's tuning capacitor follow
  temperature by one step (section 8). That part does not depend on
  the power part.

## Registers

| Label | Address | Fields used here |
|-------|---------|------------------|
| `PD` | 0x3ff4e050 | bit 0, [26:24], bit 31 (all read only here) |
| `PM` | 0x3ff4e060 | bit 0 (written); [31:24] (read) |
| `SD0..SD7` | 0x3ff4e080 + 4i, i = 0..7 | [11:0], read |
| `DG1` | 0x3ff46008 | [15:8], read for the diagnostic print only |
| `SENS_SAR_MEAS_WAIT2_REG` | 0x3ff4880c | [19:18] |
| `SENS_SAR_START_FORCE_REG` | 0x3ff4882c | [3:2], [7:5] |
| `SENS_SAR_ATTEN2_REG` | 0x3ff48838 | [1:0], [31:30] |
| `SENS_SAR_SLAVE_ADDR3_REG` | 0x3ff48844 | [29:22], read |
| `SENS_SAR_TSENS_CTRL_REG` | 0x3ff4884c | bit 24, bit 26 |
| `SENS_SAR_READ_CTRL2_REG` | 0x3ff48890 | bit 27, bit 28 |
| `SENS_SAR_MEAS_START2_REG` | 0x3ff48894 | [30:19], bit 31 |
| `APB_CTRL_APB_SARADC_CTRL_REG` | 0x3ff66010 | bit 2 |
| `BBSEL`, `FSW`, `FST`, `AGC_E`, `MRD`, `MWR`, `CHD0` | as in `spec/channel_change.md` and `spec/synthesiser.md` | |

The `SENS_` and `APB_CTRL_` names are those of the public ESP-IDF
register headers for the same addresses. `PD`, `PM`, `SD` are
provisional labels.

**Meaning (not normative).**

- `PD` bit 0: **Likely** "detector continuously enabled". The
  library's own switch for it (observed at 0x400d8e04..0x400d8e59, not
  on this path) sets the bit to turn the mode on; to turn it off it
  clears the bit and waits for `PD[26:24]` to read 0.
- `PD[26:24]`: **Likely** state of the detector's measurement
  state machine, 0 = idle, result stable.
- `PD` bit 31: **Guess** "a triggered single measurement has not
  completed yet"; it is tested only while the library has armed one.
- `PM` bit 0: **Likely** trigger for a single measurement on the next
  transmitted frame, edge sensitive (it is always written 0 then 1).
  `PM[30:24]`: the hardware rate code of the frame the sample was
  taken from, `rate * 4 + sub` as in `spec/tx_power.md` 6
  (**Likely**). `PM` bit 31 is read with it and ignored for the rate.
- `SD0..SD7`: eight 12-bit conversion results of one measurement,
  stored inverted (**Likely**).
- `DG1` [15:8] is the digital gain of slot 5 (**Known** from
  `spec/tx_power.md` 7).
- The `SENS` fields, by their public names (**Known** names,
  **Likely** purpose here): `FORCE_XPD_SAR` powers the SAR ADC;
  `SAR2_PWDET_FORCE` and `SAR2_DIG_FORCE` choose who controls
  ADC2 (the power-detector controller, not the digital ADC
  controller); `SAR2_EN_PAD_FORCE` with `SAR2_EN_PAD` = 0 disconnects
  every pad from ADC2; `SAR2_BIT_WIDTH` = 3 selects 12 bits;
  `SAR2_PWDET_CCT` = 4 is a detector sampling-capacitor setting;
  `SAR_ATTEN2` fields 0 and 15 set to 0 dB attenuation;
  `SARADC_SAR2_MUX` = 0 gives ADC2 to the power-detector
  controller; `TSENS_DUMP_OUT`, `TSENS_POWER_UP`, `TSENS_OUT`
  belong to the temperature sensor.

## State

All of these are global symbols in the original (none is file-local).
"Saved block" is the saved calibration block at 0x3ffb0058
(`spec/state.md`).

Already listed in `spec/state.md` and used here with the same
meaning: tracking disabled flag (0x3ffb0049, read), skip-power-detect-once
flag (0x3ffb0257, read and cleared), supply-voltage offset (0x3ffb025e,
read), long range flag (0x3ffb0040, read), target power per rate class
`TP[0..16]` (0x3ffb0280, read), current analogue gain pair
(0x3ffb0008, read), gain forced flag (0x3ffb0255, read), slot gains
`GT` (0x3ffb0278, read), software retune in progress (0x3ffb02a5,
read), hold Wi-Fi channel (0x3ffb02a6, read), keep hardware switching
off (0x3ffb0043, read); saved block offsets 81 (current channel, read),
182 (read), 184 (read and written), and through `spec/tx_power.md` 1,
7, 8 the fields those procedures read.

New here:

| Address | Type | Size | Meaning | Access |
|---------|------|-----:|---------|--------|
| 0x3ffb0030 | uint8_t (bool) | 1 | Wi-Fi synthesiser tracking enabled; initial value 1 | read |
| 0x3ffb0252 | uint16_t | 2 | detector offset `O`, set at init | read |
| 0x3ffb0256 | uint8_t | 1 | single measurement armed (compared with 1 exactly) | read, written |
| 0x3ffb0258 | int8_t | 1 | last applied correction step | read, written |
| 0x3ffb025a | int16_t | 2 | error at the last applied correction | read, written |
| 0x3ffb025c | int16_t | 2 | error of the latest measurement, 1/16 dB | written, read |
| 0x3ffb025f | uint8_t | 1 | pass counter, saturates at 20 | read, written |
| 0x3ffb0260 | int16_t | 2 | measured power `P` of the latest measurement, 1/16 dBm; 0 when no measurement was possible | written, read |
| 0x3ffb02a1 | uint8_t | 1 | reference temperature code, set at init | read |
| saved block + 180 (0x3ffb010c) | int16_t | 2 | tracking: error accumulator | read, written |
| saved block + 185 (0x3ffb0111) | int8_t | 1 | tracking: second running total of the steps | read, written |

Initial values are 0 except where stated. The "limit changed" flag
(0x3ffb0048) is not read anywhere on this path.

**Meaning (not normative).**

- Offset 184 is the total correction the loop has applied since
  calibration, 0.25 dB (**Known** from the steps). Offset 185 receives
  the same steps; **Guess**: a copy that another part of the library
  resets or consumes separately (re-calibration bookkeeping). Offset
  180 is the loop filter state, in the saved block so that it survives
  modem sleep (**Likely**).
- Offset 182 is only read by this path; it is written by the user
  backoff procedure (observed at 0x400d2390..0x400d239e) (**Known**).
- The pass counter counts measurements taken, up to 20; only "fewer
  than 4" matters here (**Known** from the steps). **Likely** it is
  reset when calibration data are reloaded or the PHY is restarted,
  which this path does not do.
- The detector offset is **Likely** the calibrated constant that turns
  the ADC ratio into absolute power, in 1/16 dB.

## 1. `tx_pwctrl_background(a, b)`

Observed at 0x40082d4c..0x40082e3c. Exported; declared by callers as
`void (int, int)`. Only the low 8 bits of each argument are used:
`correct = a & 0xff`, `print = b & 0xff`, each tested for zero or
non-zero. No return value.

1. Enter the critical section (`phy_enter_critical`), keeping its
   return value.
2. If the tracking disabled flag is non-zero, or else if the
   skip-power-detect-once flag is non-zero: go to step 6. (The second
   flag is not read when the first is set.)
3. Gate. Read `PD`.
   - If bit 31 of that value is 0 and "single measurement armed"
     equals 1: continue with the idle check.
   - Otherwise read `PD` again. If bit 0 is 1: continue with the idle
     check. If bit 0 is 0: the gate fails.

   Idle check: read `PD` once more; if `[26:24]` is not 0 the gate
   fails.
4. If the gate failed: measured power `P <- 0`. Go to step 6.
5. Otherwise:
   1. Compute the target power per level (`spec/tx_power.md` 1) with
      the supply-voltage offset. The result is not used by anything
      that follows, and the computation touches no hardware and writes
      no state; it may be left out.
   2. Measure and correct (section 2) with `correct` and `print`.
   3. If the pass counter is 19 or less, add 1 to it.
6. Re-arm:
   - if "single measurement armed" equals 1: read `PD`; if bit 31 is
     0, "single measurement armed" <- 0;
   - otherwise: read `PD`; if bit 0 is 0, arm one measurement
     (section 3).
7. If the skip-power-detect-once flag is non-zero, write 0 to it.
8. Synthesiser capacitor tracking (section 8).
9. Leave the critical section with the value kept in step 1.

So a call reads `PD` once when a flag of step 2 is set, and three or
four times otherwise (two or three in step 3, one in step 6), not
counting what sections 2 and 3 do.

**Meaning (not normative).**

- Step 2: with a power ceiling below the lowest level
  (`spec/tx_power.md` 5) the loop is off; after a channel change one
  call is skipped, because the sample in the hardware belongs to the
  old channel (**Likely**). In both cases the measured power variable
  keeps its old value, and steps 6 to 8 still run, so the detector is
  still re-armed and the synthesiser still tracked (**Known** from the
  steps).
- Step 3: a sample is usable either when this library armed a single
  measurement and the hardware reports it finished, or when the
  detector runs continuously; and in both cases only while the
  detector state machine is idle (**Likely**).
- Step 6: in single-measurement mode the calls alternate: one call
  finds nothing usable, sets `P` to 0 and arms; the next finds the
  finished sample, uses it and clears the armed flag; the following
  one arms again. With the MAC calling every fourth TX completion that
  is one measurement per eight frames (**Known** arithmetic from the
  steps, given the reading of bit 31).
- The first argument enables applying corrections; with 0 the loop
  still measures, filters and updates everything except the correction
  itself. The second argument switches diagnostic printing; it also
  adds one register read (section 2.5) (**Known**).

## 2. Measure and correct

Observed at 0x40082978..0x40082d04. Inputs: `correct`, `print` (zero or
non-zero). The original also receives the target power array of step
5.1, the address of the per-rate level table and the address of the
error accumulator; the first two are never used.

### 2.1 Reading

1. Read `PM`. `b = PM[31:24]`, `code = b & 0x7f`,
   `rate = code >> 2` (0..31), `sub = b & 3`.
2. `raw` = ROM-table entry 103 (section 9.1) with the detector offset
   `O`. int16_t. This reads `SD0..SD7`.

### 2.2 Rate class and measured power

| Condition, first match | `P` | class `i` |
|------------------------|-----|-----------|
| `rate < 8` | `raw - 8` | 16 |
| `rate` 8..23, long range flag non-zero, `rate` is 9 or 10 | `raw + 2` if `sub == 3` else `raw` | 16 |
| `rate` 8..15 | `raw + 2` if `sub == 3` else `raw` | `m[rate - 8]`, `m = {5, 3, 1, 0, 6, 4, 2, 0}` |
| `rate` 16..23 | `raw + 2` if `sub == 3` else `raw` | `rate - 8` if `sub == 3` else `rate - 16` |
| `rate` 24..31 | `raw` | 0 |

`P` is truncated to 16 bits and stored as the measured power.

3. `tp = TP[i]` as int8_t. `err = P - 4 * tp`, truncated to int16_t
   (`P` taken as its unsigned 16-bit pattern, so this is plain 16-bit
   wrap-around). Store `err` as the error of the latest measurement.

### 2.3 Choosing the step

Let `n` be the pass counter, `cp` saved block offset 184 as int8_t,
`po` the measured power as int16_t. `>>` is an arithmetic shift
(rounds toward minus infinity). The outcome is a step `c` (int8_t).

A. Candidate.

- `tp <= 31`:
  - `n >= 4`: `c` = filter (ROM-table entry 104, section 9.4) with
    input 0, the error accumulator, shift 4, step 1. Go to B.
  - `n < 4`: `c = 0`. Go to C. The accumulator is not touched.
- `tp >= 32`: `e` = `err` clamped to -32..32.
  - `n >= 4`: `c` = filter with input `e`, the error accumulator,
    shift 4, step 1. Go to B.
  - `n < 4` (fast start, accumulator not touched):
    - `e >= 1`: `c = -((e + (e >> 2)) >> 2)`, that is 0 for e = 1..3
      and -1..-10 above. Go to C.
    - `-16 <= e <= 0`: `c = 0`. Go to C.
    - `e < -16`: `c = -((e - (e >> 2)) >> 2)`, that is 3..6. If
      `cp > 19` go to D, else go to F.

B. After the filter. If `c <= 0` go to C. Otherwise (`c` is 1):

- if `cp > 19`: go to D;
- else if `err < -12`: go to F;
- else if the last applied correction step is not 1: go to F;
- else if `err > (error at the last applied correction) + 1`: go to
  F;
- else `c = 0`, go to F.

C. High-power check. If `c == 0` and `po > 304`: go to E. Otherwise go
to F.

D. Ceiling. If `po > 304`: go to E. Otherwise `c = 0`, go to F.

E. Temperature step. `code` = temperature reading (section 6);
`t = -step(reference temperature code, code)` with `step` of section
7. If `t < 0` and `t < cp`: `c = -1`; otherwise `c = 0`. Go to F.
(Whatever candidate led here is discarded.)

F. `apply` is true when `c != 0` and `correct` is non-zero.

### 2.4 Diagnostic print

If `print` is non-zero: read `DG1` once (this is a register access
and must be made), then call `phy_printf` with one line carrying, in
this order: `tp`; `po`; `err`; `c`; the error accumulator; `cp`
(before this call's step); saved block offset 182; the current PA code
and baseband gain (hexadecimal); `code`, except that it is 0 when the
long-range row of 2.2 matched; `rate`; the current channel; and
`-(int8_t)DG1[15:8]`. The wording of the line is free.

### 2.5 Applying

If `apply`:

1. error at the last applied correction <- `err`
2. saved block offset 184 <- `cp + c` (8-bit wrap-around)
3. last applied correction step <- `c`
4. saved block offset 185 <- its value `+ c` (8-bit wrap-around)
5. Apply the gain table (`spec/tx_power.md` 7), with off-table
   reference 0 (`spec/tx_power.md` 9.1, path C).
6. If `print` is non-zero: a second `phy_printf` line with the new
   offset 184, the current PA code and baseband gain, and offset 182.
   No register access.

There is no clamp on offset 184 other than what 2.3 implies: positive
steps are not taken once it exceeds 19, and nothing bounds it from
below.

**Meaning (not normative).**

- 2.1: the rate code is latched by the hardware with the sample, so
  software knows which target the sample must be compared with
  (**Likely**).
- 2.2, classes: the same mapping as the slot selection of
  `spec/tx_power.md` 6. Rates 0..7 are 802.11b, class 16. Rates
  8..15 are the 802.11g rates, mapped by `m` to the class of the MCS
  with the same modulation. Rates 16..23 are HT MCS0..7, class 0..7
  for 20 MHz and 8..15 when `sub` is 3 (40 MHz). With long range on,
  rate codes 9 and 10 are the long-range rates and use the 802.11b
  target (**Likely**, see `spec/glossary.md` 3.4).
- 2.2, rates 24..31 (short guard interval): compared with class 0,
  whatever the MCS. **Guess**: an oversight; the sample is then judged
  against the highest target, reads as "too low" for the higher MCS,
  and pushes the correction up until the ceilings of 2.3 stop it.
- `raw - 8` for 802.11b and `raw + 2` for 40 MHz: -0.5 dB and
  +0.125 dB (**Known** arithmetic). **Guess**: the detector's response
  depends slightly on the waveform (crest factor, bandwidth) and these
  constants even that out.
- Units: entry 103 works in 48 units per factor of two. For a detector
  whose output is proportional to power that is 16 units per dB, and
  `4 * tp` converts the 0.25 dBm target to the same unit, which is
  why `P` is read as 1/16 dBm (**Likely**).
- `tp <= 31`: targets below 8 dBm are not tracked; the filter is fed
  0 so that the accumulator decays (**Known** from the steps;
  **Likely** because the detector is not accurate at low power).
- The clamp to -32..32 is 2 dB either way per sample (**Known** arithmetic).
- Fast start: during the first four measurements a single sample
  moves the correction at once, by about 5/16 of the error when the
  output is too high and 3/16 when it is too low, and too-low errors
  under 1 dB are ignored. Being more eager downward is the safe
  direction (**Likely**).
- B: a step up (more power) needs more evidence than a step down. It
  is taken freely while the output is more than 0.75 dB low
  (`err < -12`); otherwise, if the previous applied step was also a
  step up, only when the error is now higher than it was at that step
  by more than one unit. **Guess**: this stops the loop from pumping
  the gain when steps up do not raise the reading, for instance with
  the PA in compression.
- `cp > 19`: the loop may not add more than about 5 dB on its own
  (**Known** arithmetic, 20 units).
- `po > 304`: above 19 dBm measured (**Known** arithmetic). In that
  region, when the filter asks for nothing or for more power than the
  ceiling allows, the temperature sensor decides: section 7 gives the
  correction expected from the temperature change since init, and the
  loop steps down while its total is above that expectation
  (**Guess** on the intent; the arithmetic is as in E).
- 2.5: steps 1 and 3 remember the circumstances of this step for the
  rule in B (**Known**).

## 3. Arm one measurement

Observed at 0x4008219c..0x400821dd.

1. Set up the SAR ADC for the detector (section 4).
2. `PM` bit 0 <- 0.
3. `PM` bit 0 <- 1.
4. "Single measurement armed" <- 1.

**Meaning (not normative).** A 0-to-1 edge on `PM` bit 0 requests one
detector measurement during a coming transmission (**Likely**). The
ADC set-up is repeated every time because other users of ADC2 (the
application's ADC driver) may have changed it in between (**Likely**).

## 4. SAR ADC set-up for the detector

Observed at 0x40082fd0..0x400830a1. Each line is its own
read-modify-write, in this order:

1. Call `set_xpd_sar(1)` (section 5).
2. `SENS_SAR_READ_CTRL2_REG` bit 27 <- 1
3. `APB_CTRL_APB_SARADC_CTRL_REG` bit 2 <- 0
4. `SENS_SAR_READ_CTRL2_REG` bit 28 <- 0
5. `SENS_SAR_MEAS_START2_REG` bit 31 <- 1
6. `SENS_SAR_MEAS_START2_REG` `[30:19] <- 0`
7. `SENS_SAR_START_FORCE_REG` `[3:2] <- 3`
8. `SENS_SAR_ATTEN2_REG` `[31:30] <- 0`
9. `SENS_SAR_ATTEN2_REG` `[1:0] <- 0`
10. `SENS_SAR_START_FORCE_REG` `[7:5] <- 4`

**Meaning (not normative).** See the register notes above: ADC2 is
powered, handed to the power-detector controller, disconnected from
the pads, set to 12 bits and 0 dB attenuation (**Likely**). The same
routine is the tail of the library's "detector on" routine installed
as ROM-table entry 71 (**Known**, observed at 0x400830d0..0x40083141).

## 5. `set_xpd_sar(en)`

A function the firmware may supply. ESP-IDF's `esp_phy` component
does (`phy_override.c`): it remembers the last value, ignores a
repeated call with the same value, and otherwise takes or releases a
reference on the SAR ADC power, which on the first reference sets
`SENS_SAR_MEAS_WAIT2_REG[19:18]` to 3 and on the last release to 0.

The library carries a weak default, observed at 0x40080698..0x400806bf,
used when the firmware supplies none:

1. `SENS_SAR_MEAS_WAIT2_REG[19:18] <- 3` if `en` (low 8 bits) is
   non-zero, else `0`. One read (through
   `esp_dport_access_reg_read`) and one write.

The emulator runs the weak default, so every arming shows this
read-write pair in its traces. A build linked into ESP-IDF calls the
component's function instead and must not write the register itself.

**Meaning (not normative).** `FORCE_XPD_SAR` = 3 forces the SAR ADC
powered; 0 leaves it to the ADC state machine (**Known** from the
ESP-IDF HAL). The override exists because the application's ADC driver
shares the same power control (**Known** from the source comments).

## 6. Temperature reading

Observed at 0x40083aec..0x40083b5c. Output: 8-bit code.

1. `SENS_SAR_TSENS_CTRL_REG` bit 26 <- 1
2. Delay 1 us.
3. `v` = read `SENS_SAR_SLAVE_ADDR3_REG`.
4. `SENS_SAR_TSENS_CTRL_REG` bit 26 <- 0
5. `SENS_SAR_TSENS_CTRL_REG` bit 24 <- 0
6. `SENS_SAR_TSENS_CTRL_REG` bit 24 <- 1
7. Return `v[29:22]`.

**Meaning (not normative).** Bit 26 is `TSENS_DUMP_OUT`: it latches the
sensor's running conversion into `TSENS_OUT` (bits 29:22 of the other
register). Bit 24 is `TSENS_POWER_UP`; pulsing it low and high
restarts the sensor so that a fresh conversion is ready for the next
reading (**Known** names, **Likely** behaviour). The code rises with
temperature (**Likely**).

## 7. Temperature step

Observed at 0x40083940..0x4008396a. Inputs: two 8-bit codes `a`
(reference) and `b` (now), both unsigned. Output int16_t:

`step(a, b) = clamp((a - b) / 7, -24, 24)`

with the division truncating toward zero.

**Meaning (not normative).** One unit of 0.25 dB per 7 sensor codes,
limited to 6 dB either way (**Known** arithmetic). **Likely** an open-loop
estimate of how much the PA gain has changed with temperature since
the reference was taken. Section 2.3 E uses its negative: `t` is
below zero when the code now is lower than the reference by 7 or
more, which is a colder chip if the code rises with temperature. The
sign convention is not established.

## 8. Synthesiser capacitor tracking

Observed at 0x40083880..0x4008390c.

1. Enter the critical section, keeping its return value. (It is
   already held by section 1; the calls nest.)
2. If "Wi-Fi synthesiser tracking enabled" is 0: go to step 10.
3. Read `BBSEL`; if bit 29 is 1: go to step 10.
4. If "software retune in progress" is non-zero: go to step 10.
5. Channel code from the current channel `ch` (int8_t): `c = 84` if
   `ch > 13`, else `c = (5 * ch + 7) mod 256`.
6. Hardware frequency switching off (`spec/channel_change.md` 6).
7. Tuning-capacitor correction (`spec/synthesiser.md` 4) for `c` with
   "Wi-Fi channel" true. It returns a step and, when the step is not
   0, the new capacitor code `lo`.
8. If the step is not 0 and `lo` is not 0: internal I2C write
   (ROM-table entry 40) to block 0x62, host 1, register 1, data `lo`.
   (A new code of exactly 0 is stored in the frequency memory and the
   channel data by step 7 but not written to the block. As observed.)
9. If "hold Wi-Fi channel" is 0: hardware frequency switching on
   (`spec/channel_change.md` 6).
10. Leave the critical section.

**Meaning (not normative).** All **Likely**.

- Between channel changes the VCO drifts with temperature. Each call
  looks at the synthesiser's window comparator once and, if the tuning
  voltage has left its window, moves the capacitor code by one, both
  in the stored record and, through the direct I2C write, in the
  running VCO.
- Steps 3 and 4: not while Bluetooth owns channel selection and not
  while a software retune is stepping the sequencer.
- `5 * ch + 7` is `12 + 5 * (ch - 1)`, the channel code of
  `spec/channel_change.md` 4 (**Known** arithmetic).
- Step 6 and 9 keep the hardware sequencer off the shared I2C masters
  and the frequency memory port during the correction.
- The zero test in step 8 comes from how the original passes the code
  back (a byte initialised to 0 and tested for non-zero); **Guess** it
  is meant as "was a code produced", not as a property of code 0.

## 9. ROM-table entries on this path

Called through the table (`spec/rom_table.md`). Entries 11, 13, 67, 90
and 99 are used inside the procedures of `spec/tx_power.md` and are
described there; entries 40 and 41 are the internal I2C accessors.
Entries 93, 103 and 104 are served by the ROM itself and are specified
here from the ROM code (ROM revision 0 ELF; addresses are ROM
addresses). Entry 75 is replaced by the library.

The one indirect call that the analysis scripts could not resolve is in
section 2 (at 0x40082a8d): it goes through table offset 416, entry 104
(`rom_get_pwctrl_correct`, ROM 0x400065d4). The library does not
replace that entry, so the target is always the ROM function.

### 9.1 Entry 103, `rom_get_sar_dout`: detector power

ROM 0x40006564..0x400065d0. Input: offset (uint16_t). Output int16_t.

1. `d[0..7]` = entry 75 (section 9.2), called through the table.
2. `r = 3 * (d[6] + d[7])`
3. `sig = max(2 * (d[1] + d[2] + d[3]) - r, 0)`
4. `ref = max(3 * (d[4] + d[5]) - r, 0)`
5. Return `offset + L(sig) - L(ref)` truncated to int16_t, where
   `L(x)` is entry 93 (section 9.3) called through the table with
   `(x, 3)`.

`d[0]` is not used. With 12-bit inputs none of the intermediate values
leaves the int16_t range.

### 9.2 Entry 75, `rom_read_sar_dout` (replaced): raw results

Library replacement observed at 0x400821e8..0x40082210. Output: eight
uint16_t.

For i = 0..7 in ascending order: read `SD`i (0x3ff4e080 + 4i);
`d[i] = (~value) & 0xfff`.

### 9.3 Entry 93, `rom_linear_to_db`: logarithm

ROM 0x40005f64..0x40005fc4. Inputs: `x` (int32_t), `s` (uint8_t). Output
int16_t.

Table `K[0..15]` = 0, 4, 8, 12, 16, 19, 22, 25, 28, 31, 34, 36, 39,
41, 44, 46.

1. `v = x << (3 - s)` if `s < 3`, else `v = x >> (s - 3)`
   (arithmetic).
2. `n = p - 3`, where `p` is the position of the highest 1 bit of `v`
   as a 32-bit pattern (bit 0 = position 0); for `v = 0` take `p = -1`.
3. If `n < 1` (that is, `0 <= v <= 15`): return `K[v & 15]`.
4. Otherwise return `48 * n + K[(v >> (n - 1)) & 15]`, truncated to
   int16_t.

On this path `s` is always 3 and `x` is 0..24570, so `v = x`.

### 9.4 Entry 104, `rom_get_pwctrl_correct`: loop filter

ROM 0x400065d4..0x40006625. Inputs: `e` (int16_t), pointer to the
accumulator `acc` (int16_t), `shift` (uint8_t), `step` (uint8_t).
Output int8_t; updates `acc`.

1. `a = e + acc - (acc >> shift)`, truncated to int16_t (arithmetic
   shift of the signed accumulator).
2. `thr = step << (shift + 2)`.
3. If `a >= thr`: `acc <- a - thr`; return `-step`.
4. Else if `a <= -thr`: `acc <- a + thr`; return `step`.
5. Else `acc <- a`; return 0.

Stores are truncated to 16 bits; the return value is the low 8 bits
taken as int8_t. On this path `shift = 4`, `step = 1`, so `thr = 64`
and the result is -1, 0 or +1.

**Meaning (not normative).**

- 9.1: one detector measurement is eight conversions. **Likely**
  `d[6], d[7]` are the ADC baseline, `d[4], d[5]` a reference level
  and `d[1..3]` the detector output; the first conversion is
  discarded as unsettled. `sig` and `ref` are both "six times (mean
  minus baseline mean)", so their ratio is the detector output
  relative to the reference, and the result is that ratio in
  logarithmic units plus a calibrated offset (**Known** arithmetic,
  **Likely** roles).
- 9.2: the hardware delivers the results inverted (**Likely**). The
  replacement differs from the ROM original, which is not used.
- 9.3: `K[i]` is 48 * log2(1 + i/16) rounded, so for `v >= 16` the
  result is 48 * log2(v / 8) to within a unit: 48 units per factor of
  two (**Known** arithmetic). `s` is the number of
  fraction bits of `x` in a convention where 3 is neutral. Below 16
  the function is not a logarithm (`K[v]` directly, 0 for 0); such
  small values mean no signal.
- 9.4: a leaky integrator with time constant `2^shift` = 16 samples.
  A constant error `e` settles at `16 * e`, so a step is produced
  when the error stays at 4 units (0.25 dB) or more, and taking `thr`
  back out of the accumulator after a step gives hysteresis. The
  returned step has the opposite sign of the error: output too high,
  step down (**Known** arithmetic).

## How this was checked

The original was run in the emulator (`analysis/emu`, register model
with seed-derived values) and compared, access by access and for the
final contents of 0x3ffb0000..0x3ffb02cf, with a model written from
the steps above and from `spec/tx_power.md` 7, 8, 9: 12 runs from the
library's initial state and 900 runs from seed-derived state with the
flags, the counter, `TP`, the detector offset, the accumulator and the
`PD` and `PM` fields steered to reach every branch. All agreed.
Examples that can be repeated with the stock tool:

    python3 analysis/emu/trace_orig.py --seed 0 tx_pwctrl_background 1 0
        gate fails at the idle check; BBSEL bit 29 set
    python3 analysis/emu/trace_orig.py --seed 4 tx_pwctrl_background 1 0
        gate fails; arms a measurement (sections 3, 4, 5)
    python3 analysis/emu/trace_orig.py --seed 1 tx_pwctrl_background 1 0
        capacitor tracking takes a step (section 8)
    python3 analysis/emu/trace_orig.py --seed 6 tx_pwctrl_background 1 0
        measures; no step
    python3 analysis/emu/trace_orig.py --seed 6 --random-state \
        --poke 0x3ffb0049:00 --poke 0x3ffb0257:00 --poke 0x3ffb025f:00 \
        --poke 0x3ffb0008:5f00 --poke 0x3ffb0255:00 \
        --poke 0x3ffb0280:4e4e4e4e4e4e4e4e4e4e4e4e4e4e4e4e4e \
        tx_pwctrl_background 1 1
        measures, prints, applies a step

Not reached in the emulator:

- the repeat of the wait in "hardware frequency switching off" (the
  model's `FST` is never busy);
- `set_xpd_sar` as supplied by ESP-IDF (the weak default runs);
- the arguments passed to `phy_printf` (the stub ignores them; the
  list in 2.4 is from reading the code only);
- entry 93 with `s` other than 3 or negative `x`, and entry 104 with
  other parameters than (4, 1): not used on this path;
- a current PA code that is not in the table of `spec/tx_power.md` 9:
  on this path the original's reference is not determined
  (`spec/tx_power.md` 9.1, path C; 0 is specified). The case
  `tracking_miss` of `analysis/emu/compare.py` reaches it and
  shows where the original's value came from in each run.

## Open points

- The exact hardware meaning of `PD` bit 31 and `PD[26:24]`, and how
  long after arming a sample becomes available: needs a board.
- Who resets the pass counter and offsets 180, 184, 185 (init and
  calibration paths, not yet specified).
- Whether rates 24..31 really reach this code with their own rate
  code, which decides if the "class 0" row of 2.2 matters in practice.
- Sign convention and physical basis of the temperature step.

## Corrections from the init work

- Section 4 specifies only the tail of replaced ROM-table entry 71
  (the SAR ADC set-up). Its first five read-modify-writes are in
  `spec/init_baseband.md` 7.7, which is the complete procedure.
