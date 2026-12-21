# RX DC calibration, baseband estimator, RX IQ calibration

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Conventions as in `spec/cal_tx_power.md` 0 and `spec/cal_tx_dc_iq.md` 0.

This file specifies units 12 and 13 of `spec/init_overview.md` in
full: what the RX gain driver of step B12 (`spec/init_baseband.md` 6.2,
steps 5 and 6) calls when flags bit 8 or bit 17 is clear. It is M4
work: none of it runs when init starts from valid stored data.

- the baseband estimator primitives: replaced ROM-table entries 81, 82,
  83 and 84, and a "quietest of several estimates" helper;
- the RX DC calibration: one calibration step, the sweep over RF gain
  settings, baseband stages and channels, the ordering of the
  per-channel results, and the driver in its Bluetooth and Wi-Fi forms
  (the routine behind `cedar_hook_rx_dc_cal`);
- the RX IQ calibration, which the Wi-Fi form of the driver calls under
  flags bit 10, with the ROM functions that carry its algorithm
  (entries 8, 85, 86, 87, 88, 89), read in `esp32_rev0_rom.elf`.

Everything below was replayed against emulator traces of the original
(section 7). Statements about what a register or a number means are in
the "Meaning (not normative)" notes only.

## Contents

0. Conventions, registers, notation
1. Map of the procedures
2. Baseband estimator
3. RX DC calibration
4. RX IQ calibration
5. Hook-level contracts
6. State
7. How this was checked
8. Branches not reached
9. Open points
10. Corrections to other specifications

## 0. Conventions, registers, notation

- "Read" of a peripheral register is through
  `esp_dport_access_reg_read(address)`. **Plain load** means the
  original reads the address directly; here only ROM code does that
  (entries 17, 19, 47, 74, 85, 86, 88), on the 0x6000xxxx view of the
  register, which is the same register as 0x3ff4xxxx. Stores are plain
  32-bit stores in both.
- `R[h:l] <- v` and "bit n <- b" are **one** read followed by one
  write that replaces the field and keeps the rest. Every such line is
  its own read-modify-write, also when two lines name the same
  register.
- Delays are `ets_delay_us`.
- "Entry n" is a call through the ROM function table (`g_phyFuns`).
  "Directly" means the original calls the routine by address; for the
  trace the two are the same.
- "Force (b, w) <- v" is entry 46 with (bus `b`, word `w`, value `v`),
  `spec/init_defaults.md` 3.4: five accesses when the strobe is not
  busy. "Read back (b, w)" is entry 47 (`spec/init_defaults.md` 3.5):
  one plain load, result 9 bits.
- I2C fields are block/host/register `[msb:lsb]`; "I2C field <- v" is
  entry 42, "read I2C field" entry 41, "I2C write" entry 40, "I2C
  read" entry 38.
- `s8(v)`, `s16(v)`, `s32(v)`: the low 8, 16 or 32 bits of `v` taken
  as a signed number; `u8`, `u16` the low bits as an unsigned
  number. `>>` on a signed value is an arithmetic shift. "Truncating"
  division rounds toward zero. `abs` is entry 80 (absolute value of
  an int32_t), `clamp(v, hi, lo)` is entry 11 (`hi` if `hi < v`,
  else the larger of `v` and `lo`); neither makes an access, and an
  implementation need not call them. `bits(v)` is the number of bits
  set in `v`.
- `S` is the saved calibration block at 0x3ffb0058, `S[i]` its byte
  `i`, `S16[i]` the 16-bit little-endian value at offset `i`.
  "Flags" is the 32-bit word `S[0..3]`. `BP` is the board parameter
  block at 0x3ffb01a8.
- `RFDC[0..33]` are the RF DC words (uint32_t at 0x3ffb0120 + 4i),
  `BBDC[0..3]` the baseband DC words (0x3ffb0218 + 4i), both of
  `spec/state.md`. `CHDC[0..13]` is another name for
  `RFDC[20..33]` (0x3ffb0170 + 4i): `CHDC[c - 1]` belongs to
  channel `c`.
- A **DC pair** is two int16_t `(c2, c3)`: the value for the word of
  bus 2 and the value for the word of bus 3. `pack(c2, c3)` is the
  32-bit word `(c2 << 16) OR c3` (both are 0..511 wherever a pair
  is packed). The high half of a DC word is therefore the bus 2 value
  and the low half the bus 3 value.
- `K[0..4]` = 0, 1, 5, 13, 29 (uint16_t, `spec/init_baseband.md` 6.1).
- "Diagnostic print" is a call of `phy_printf` (in ROM code:
  `ets_printf`); the wording is free. No print happens on the init
  path, where every print argument is 0.
- "Retune to channel c" is the routine of section 3.1.

Registers (labels of existing specs reused; `ESTM`, `EST`, `ESTI`,
`ESTQ`, `ESTP` and `IQA`, `IQB`, `IQX`, `IQD` are new and provisional):

| Label | Address | Fields used here |
|-------|---------|------------------|
| `ESTM` | 0x3ff46060 | [27:26] |
| `EST` | 0x3ff4607c | bit 0, bit 1, [16:2] length, [20:19], bit 31 done (read only) |
| `ESTI` | 0x3ff460dc | whole word, signed |
| `ESTQ` | 0x3ff460e0 | whole word, signed |
| `ESTP` | 0x3ff460e4 | whole word, signed |
| `IQA`, `IQB`, `IQX`, `IQD` | 0x3ff46080, 0x3ff46084, 0x3ff46088, 0x3ff4608c | whole words, signed; read by entry 85 only, as 0x60006080 and so on |
| `IQC` | 0x3ff450dc (ROM code uses 0x600050dc) | [4:0], [10:5] (entry 74); bit 12; [20:16], [26:21] (entry 86); bit 27; bit 28 |
| `TRX` | 0x3ff460a0 | bit 14, bit 15; [15:14] and [17:16] through entries 16 and 15 |
| `PF` | 0x3ff46094 | through the parallel bus entries only |
| `TONE1`, `TONE2`, `TSTEP` | `spec/cal_tx_power.md` 0 | through entries 17 and 19 only |

`IQC` is the correction register of `spec/cal_tx_dc_iq.md`; `IQX` is
the third of the four correlation words.

Internal I2C:

| Block/host | Register | Field | Use |
|------------|---------:|-------|-----|
| 0x67/1 | 15 | [2:0] | saved, cleared and restored by the Bluetooth form of the driver |
| 0x67/1 | 0 | bit 6 | loopback switch, through entry 10 |
| 0x64/0 | 4 | whole; bit 7 | RX capacitor byte (Bluetooth form); bit 7 set during RX IQ |
| 0x64/0 | 7 | whole | RX capacitor byte (Bluetooth form) |

**Meaning (not normative).**

- The estimator is a block of the digital front end that accumulates
  the receiver's I and Q samples over a programmed number of samples
  (**Likely**): `ESTI` and `ESTQ` are the sums of I and of Q (with
  six fractional bits, which entry 83 drops), `ESTP` the sum of the
  sample power in units eight times coarser (**Likely**, from the
  arithmetic of entry 83, which removes the squared means from eight
  times the mean of `ESTP`). `EST` bit 0 enables the block, bit 1
  starts one accumulation, bit 31 reports that it is complete
  (**Likely**, from the sequence; the wait has no time-out).
  `EST[20:19]` and `ESTM[27:26]`: **Guess** selects of the point
  in the receive chain where the samples are taken and of the
  estimator's mode; they are always written 2 and 1.
- `IQA` .. `IQD`: four further accumulators of the same block, filled
  by the same run. From the way entry 85 combines them, `IQA` and
  `IQD` behave as the sums of I squared and Q squared and `IQB`,
  `IQX` as two forms of the I-Q cross-correlation (**Guess**).
- `IQC`: [4:0] and [10:5] are the TX I/Q correction
  (`spec/cal_tx_dc_iq.md`). [20:16] and [26:21] are the RX I/Q
  correction in the same format: a 5-bit signed gain term and a 6-bit
  signed phase term (**Known** that entry 86 writes them and that the
  result word packs the same two numbers). Bit 28: **Likely** "take
  the RX IQ correction from the gain memory entry in use" (each RX
  entry carries an 11-bit IQ word, `spec/rx_gain.md`); it is cleared
  while the calibration works through the register fields and set
  afterwards. Bit 27: **Likely** the enable of the RX IQ correction as
  such; the IQ calibration sets it and the DC calibration clears it
  for its measurements (step B12 sets it again at its end,
  `spec/init_baseband.md` 6.2 step 8). Bit 12 is the TX counterpart
  of bit 28 (`spec/cal_tx_dc_iq.md` 0).
- `TRX` bits 14 and 15 are the two bits of the RX sample clock gate
  that entry 16 writes together (`spec/init_defaults.md` 4.1). The
  driver sets them one at a time and later clears bit 15 alone
  (**Known** from the steps); **Guess** one is the ADC clock and the
  other the clock of the digital receive chain.
- I2C 0x67/1/15 [2:0]: **Guess** a receive filter or blocker setting of
  the baseband block that would disturb a Bluetooth-path DC
  measurement; it is zeroed for the measurement and put back.
- A DC word value is a 9-bit DAC code, 256 being mid-scale, "no
  correction" (**Likely**, `spec/state.md` "RX DC tables"). Bus 2
  carries the correction of the arm that `ESTI` measures and bus 3
  that of the arm `ESTQ` measures (**Known**: every step below
  corrects the bus 2 value from the first estimator result and the
  bus 3 value from the second). So the high half of a DC word is the
  I correction and the low half the Q correction, if `ESTI` is I
  (**Likely**). Word 1 of buses 2 and 3 is the RF-stage correction and
  word 2 the baseband-stage correction (**Known** from which table
  each is stored in).

## 1. Map of the procedures

| Section | Procedure | Observed at | Signature | Linkage |
|---------|-----------|-------------|-----------|---------|
| 2.1 | entry 81, `rom_iq_est_enable` (replaced) | 0x400d6f80..0x400d7016 | `void (bool unused, uint16_t n)` | global |
| 2.2 | entry 82, `rom_iq_est_disable` (replaced) | 0x400d7028..0x400d705b | `void (void)` | global |
| 2.3 | entry 83, `rom_dc_iq_est` (replaced) | 0x400d7078..0x400d70ed | `void (bool unused, uint16_t n, int32_t out[3])` | global |
| 2.4 | quietest estimate | 0x400d7418..0x400d747b | `void (uint16_t n, bool unused, int32_t out[3])` | global |
| 2.5 | entry 84, `rom_pbus_rx_dco_cal` (replaced) | 0x400d7120..0x400d7412 | `void (uint16_t n, int16_t c[4], uint16_t delay_us, bool print, bool print2)` | global |
| 3.1 | retune | 0x400db1d8..0x400db1fa | `void (int8_t channel)` | global |
| 3.2 | one calibration step | 0x400d7498..0x400d78d7 | `void (bool unused, uint8_t mode, uint16_t n, int16_t c[2], int32_t est[3], uint8_t *flag)` | global |
| 3.3 | sweep | 0x400d0d20..0x400d10e1 | `void (bool bt, uint8_t m0, uint8_t m1, const uint8_t *rf, uint32_t *rfdc, uint32_t *bbdc, uint32_t *chdc, uint8_t n_rf, uint8_t unused, uint8_t unused)` | global |
| 3.4 | ordering of per-channel results | 0x400d0c34..0x400d0ce5 | `void (uint32_t chdc[14], const uint8_t flag[14])` | global |
| 3.5 | driver | 0x400d1330..0x400d155f | `void (bool bt, uint32_t *unused, const uint8_t *rf, uint8_t unused, uint32_t *unused, uint8_t n_rf)` | global |
| 4.1 | entry 8, `rom_set_loopback_gain` | ROM 0x40003060..0x400030b4 | `void (uint16_t pa, uint16_t w01, uint16_t bb)` | ROM |
| 4.2 | entry 86, `rom_rxiq_set_reg` | ROM 0x40005a00..0x40005a63 | `int8_t (int8_t v, bool sel)` | ROM |
| 4.3 | entry 85, `rom_rxiq_get_mis` | ROM 0x400058e4..0x400059f5 | `void (uint8_t shift, int8_t out[2], bool print)` | ROM |
| 4.4 | entry 87, `rom_rxiq_cover_mg_mp` | ROM 0x40005a68..0x40005b46 | `void (uint8_t shift, int8_t *g, int8_t *p, bool print)` | ROM |
| 4.5 | entry 88, `rom_rfcal_rxiq` | ROM 0x40005b4c..0x40005bb4 | `void (uint8_t shift, int16_t tone, uint8_t att, int8_t out[2], bool print)` | ROM |
| 4.6 | entry 89, `rom_get_rfcal_rxiq_data` | ROM 0x40005bbc..0x40005cd8 | `uint16_t (int16_t tone, uint8_t att, bool print)` | ROM |
| 4.7 | RX IQ calibration | 0x400d08ec..0x400d0c2e | `void (bool bt, int16_t tone, uint16_t out[4], bool print)` | global |

Arguments marked "unused" are overwritten or ignored before any use on
every path. Narrow arguments are truncated to their width on entry
(`bool` and `uint8_t` to 8 bits, `uint16_t` to 16).

Used and specified elsewhere: entries 15, 16, 43, 46, 47, 48, 49, 50, 52
(`spec/init_defaults.md` 3 and 4.1); entries 17 and 19
(`spec/cal_tx_power.md` 1.3, 1.4); entries 10 and 74
(`spec/cal_tx_dc_iq.md` 1.2, 1.3); entry 93
(`spec/tx_tracking.md` 9.3); the Bluetooth RX capacitor byte
(`spec/cal_synth_rc.md` 3.5, 0x400d98d4); the retune proper
(`spec/channel_change.md` 4, 0x400daf0c).

Call tree (who calls whom, in order of first use):

- driver 3.5, Bluetooth form: sweep 3.3 with modes 0..0;
- driver 3.5, Wi-Fi form: RX IQ 4.7 (flags bit 10), then sweep 3.3 with
  modes 0..2;
- sweep 3.3: retune 3.1, step 3.2 per item, ordering 3.4 at the end
  (Wi-Fi only);
- step 3.2: quietest estimate 2.4, which calls entry 83, which calls
  entries 81, 93 and 82;
- RX IQ 4.7: entries 10, 74, 8, 84 (which calls entry 83), 17, 81, 82,
  19, 89;
- entry 89: entry 88 up to four times; entry 88: entries 17, 87, 19;
  entry 87: entries 86, 81, 85, 82.

## 2. Baseband estimator

### 2.1 Entry 81, `rom_iq_est_enable` (replaced): run the estimator

Observed at 0x400d6f80..0x400d7016. `void (bool en, uint16_t n)`. `en`
is not used; `n` is truncated to 16 bits.

1. `ESTM[27:26] <- 1`.
2. `EST[20:19] <- 2`.
3. `EST[16:2] <- n AND 0x7fff`.
4. `EST` bit 0 <- 1.
5. Delay 1 us.
6. `EST` bit 1 <- 1.
7. Read `EST` until bit 31 is 1 (at least one read, no limit, no delay
   between reads).

Eleven accesses and one delay when the first poll finds the bit set.
The results stay in `ESTI`, `ESTQ`, `ESTP` and `IQA` .. `IQD` for the
caller to read; the estimator is left enabled.

### 2.2 Entry 82, `rom_iq_est_disable` (replaced)

Observed at 0x400d7028..0x400d705b. No arguments.

1. `EST` bit 1 <- 0.
2. Delay 1 us.
3. `EST` bit 0 <- 0.

### 2.3 Entry 83, `rom_dc_iq_est` (replaced): one estimate

Observed at 0x400d7078..0x400d70ed.
`void (bool en, uint16_t n, int32_t out[3])`.

1. `d = n + 1` (1..65536).
2. Entry 81 with (`en`, `n`).
3. `out[0] = (s32(read ESTI) >> 6) / d`, truncating.
4. `out[1] = (s32(read ESTQ) >> 6) / d`, truncating.
5. `t = s32(read ESTP) / d`, truncating.
   `x = s32(8 * t - (out[0] * out[0] + out[1] * out[1]))`; the
   products, the sum and the difference are 32-bit and wrap. If
   `x < 0`, `x = 0`.
6. `out[2] = (L + 8) >> 4`, where `L` is entry 93 with `(x, 0)`
   (`spec/tx_tracking.md` 9.3; with a second argument of 0 that
   function works on `x << 3` as a 32-bit pattern, so the top three
   bits of an `x` of 2^28 or more are lost; as observed).
7. Entry 82.

The three reads are in the order `ESTI`, `ESTQ`, `ESTP`, one each.
Eighteen accesses and two delays in all when the done bit is set at
once. `out[2]` is 0..87.

Written `E(n)` below: the triple `(i, q, p)`.

### 2.4 Quietest estimate

Observed at 0x400d7418..0x400d747b.
`void (uint16_t n, bool unused, int32_t out[3])`. Called directly,
only by the step of section 3.2.

`best = 100`. For `k` = 0, 1, .. 9:

1. `(i, q, p) = E(n)` (entry 83 with first argument 1).
2. If `k` is 0 or `p < best`: `out <- (i, q, p)`; if `p <= 35`,
   return; `best <- p`.
3. If `k >= 2` and `best <= 47`, return.

After the tenth estimate it returns in any case. `out` holds the
estimate with the lowest `p` (the first of equal ones).

So: one estimate if it reads 35 or less; otherwise at least three, and
it stops as soon as the lowest reading so far is 47 or less, or a new
lowest reading is 35 or less, or after ten.

Written `Q(n)` below.

### 2.5 Entry 84, `rom_pbus_rx_dco_cal` (replaced): DC search in two stages

Observed at 0x400d7120..0x400d7412.
`void (uint16_t n, int16_t c[4], uint16_t delay_us, bool print, bool print2)`.
Its only caller on the init path is the RX IQ calibration (section 4.7
step 5.3), with (4000, the four words, 10, 0, 0). A second call site
is in the ADC-noise routine at 0x400d494c (`spec/narrowband.md`), not
on the init path.

`c[0], c[1]` are the DC pair of word 1 (input and output),
`c[2], c[3]` the DC pair of word 2 (output only).

Table `G[0..5]` = 0x50, 0x47, 0x3f, 0x38, 0x32, 0x2c (bytes, read-only
data at 0x3f400904).

1. `w` = read back (1, 2). `nb = bits(w AND 0x3f)`,
   `f = (w >> 6) AND 0xff` (0..7 for a 9-bit word).
2. Force (2, 2) <- 0x100. Force (3, 2) <- 0x100.
3. `thr` = 15 if `nb >= 3`, else 5. `thr2` = 5 if `nb >= 4`, else 2.
   `sh1 = nb + 8`. `sh2` = 6 if `nb < 3`, else `nb + 4`.
4. For stage `s` = 0, then 1:
   1. Stage 0: `x = s16(c[0] << 1)`, `y = s16(c[1] << 1)`,
      `rounds = 12` (the values `c[0], c[1]` had on entry).
      Stage 1: `x = y = 0x200`, `rounds = 4`.
   2. Repeat, counting rounds from 1:
      1. `v = (x + 1) >> 1`; `c[2s] <- v` (16-bit store); force
         (2, `s + 1`) <- `u16(v)`.
      2. `v = (y + 1) >> 1`; `c[2s + 1] <- v`; force
         (3, `s + 1`) <- `u16(v)`.
      3. Delay `delay_us`.
      4. `(i, q, p) = E(n)`.
      5. If `print2`: two diagnostic prints.
      6. If `abs(i) <= thr` and `abs(q) <= thr`: the stage ends.
      7. Stage 0: if `abs(i) > thr`:
         `x <- s16(x - (s32(G[f] * i * 6) >> sh1))`; if `abs(q) > thr`:
         `y <- s16(y - (s32(G[f] * q * 6) >> sh1))`.
         Stage 1: if `abs(i) > thr`:
         `x <- s16(x - (s32(i * 280) >> sh2))`; if `abs(q) > thr`:
         `y <- s16(y - (s32(q * 280) >> sh2))`.
      8. `x <- max(min(x, 0x3fe), 0)`, the same for `y`.
      9. If this was round number `rounds`, the stage ends.
   3. If `print`: one diagnostic print. If `print2`: one more.
   4. `thr <- thr2` (for stage 1).
5. If `print`: one diagnostic print.

Oddities, as observed:

- `x` and `y` are kept in half steps; the forced value is the
  rounded half. A value updated in the last round of a stage is not
  forced and not stored: `c[]` and the bus keep the value that was
  measured last.
- `G` has six entries; `f` of 6 or 7 reads the two bytes behind it
  (both 0 in the reference ELF, so the stage 0 correction is then 0).
  The fine steps in use are 0..5; an implementation should give 0 for
  6 and 7.
- The estimate's power figure `p` is not used.

**Meaning (not normative).**

- 2.1 to 2.3: one estimate returns the mean of I, the mean of Q and
  the power of what remains after removing the means, in dB. The dB is
  **Known** arithmetic: entry 93 gives 48 units per factor of two, so
  `(L + 8) >> 4` is 3 units per factor of two of a power, rounded.
  The reference level of that dB scale is not known (**Guess** ADC
  units squared). Mean I and Q are in ADC units (**Likely**). `n + 1`
  is the number of samples (**Likely**: it is what the sums are
  divided by).
- 2.4: the receiver input is not shielded during the calibration, so
  a packet on air inflates the estimate. Repeating and keeping the
  quietest reading rejects such bursts (**Likely**). 35 is "quiet,
  take it at once", 47 "acceptable after at least three tries"
  (**Known** from the steps; in the dB of 2.3).
- 2.5: stage 0 sets the RF-stage correction with the baseband
  correction neutral, stage 1 then sets the baseband-stage correction
  (**Likely**). `nb` is the number of baseband gain stages switched
  on and `f` the fine gain step, both taken from the baseband gain
  word that is on the bus (**Likely**, `spec/rx_gain.md`: stage code
  and fine step). `G[f]` falls by about 1 dB per step (80, 71, 63,
  56, 50, 44), i.e. it is the inverse of the fine gain, and the shift
  grows by one per stage, i.e. by 6 dB: both normalise the measured
  offset to DAC steps (**Likely**). Tolerances 5 and 15 (stage 0), 2
  and 5 (stage 1) are in ADC units (**Guess**).

## 3. RX DC calibration

### 3.1 Retune

Observed at 0x400db1d8..0x400db1fa. `void (int8_t channel)`.

1. The retune of `spec/channel_change.md` 4 (0x400daf0c) with
   (`s8(channel)`, crystal select `BP[1]` loaded at that moment,
   frequency offset 0).
2. `S[81] <- channel` (current channel).

Nothing else: no bandwidth, gain or power work.

### 3.2 One calibration step

Observed at 0x400d7498..0x400d78d7.
`void (bool unused, uint8_t mode, uint16_t n, int16_t c[2], int32_t est[3], uint8_t *flag)`.
Called directly by the sweep, always with `n` = 0x800.

`c` is a DC pair, input (starting point) and output. `*flag` receives
0, 1 or 2. `mode` 1 works on word 2 (the baseband correction); every
other value of `mode` works on word 1 (the RF correction).

Set-up:

1. `rounds` = 8 if `mode` is 1, else 16.
2. `a = c[0]`, `b = c[1]` (int16_t). `e0 = (0, 0, 0)`.
3. `w` = read back (1, 2), then `g` = read back (0, 1): two plain
   loads in this order.
4. `nb = bits(w AND 0x3f)`.
5. `thr` = `nb - 1` if `mode` is 1 and `nb >= 3`; else 1.
6. `wd` = 2 if `mode` is 1, else 1.
7. `good = 0`; `*flag <- 0`.

Then repeat, counting rounds from 1:

1. `c[0] <- a`, `c[1] <- b`. Force (2, `wd`) <- `u16(a)`. Force
   (3, `wd`) <- `u16(b)`.
2. Measurement.
   - `mode` 1: delay 10 us; `(i, q, p) = Q(n)`, also stored to
     `est[0..2]`. `mul = 2`; `sh = nb - 1` if `nb >= 2`, else 0.
   - otherwise: force (1, 2) <- 0; delay 10 us; `e0 = Q(n)`; force
     (1, 2) <- 32; delay 10 us; `e1 = Q(n)`. Then
     `i = e1.i - e0.i`, `q = e1.q - e0.q`, stored to `est[0]` and
     `est[1]` (`est[2]` is not written);
     `p = max(e1.p, e0.p)`. `mul = 1`, `sh = 0`.
3. Step sizes.
   - `da = s16(s32(mul * i) >> sh)` if `abs(i) >= thr`, else 0.
     If `da` is 0: `da = s16(e0.i >> sh)` if `abs(e0.i) > 49`,
     else the sign of `i` (1, 0 or -1).
   - `db` the same from `q` and `e0.q`.

   (In `mode` 1, `e0` is still (0, 0, 0), so the replacement is
   always the sign.)
4. If `mode` is not 1:
   1. If `p > 44`: `da = db = 0`. Otherwise, if `abs(i) <= 9` and
      `abs(q) <= 9`: `good <- u8(good + 1)`.
   2. If `g > 0x186`: `da <- clamp(da, 5, -5)`,
      `db <- clamp(db, 5, -5)`.
5. If `abs(i) <= thr` and `abs(q) <= thr` and `p <= 45`:
   `*flag <- 1` and go to the finish.
6. If `abs(i) > thr`: `a <- s16(a - da)`. If `abs(q) > thr`:
   `b <- s16(b - db)`.
7. `a <- max(min(a, 0x1ff), 0)`, the same for `b`.
8. If this was round number `rounds`: if `good` is not 0,
   `*flag <- 2`; go to the finish.

Finish:

1. `c[0] <- max(min(c[0], 0x1ff), 0)`, the same for `c[1]` (the
   stored values, as signed 16-bit numbers).
2. Force (2, `wd`) <- `c[0]`. Force (3, `wd`) <- `c[1]`.

Results: `c` is the pair that was **measured last**, limited to
0..511; the update of step 6 in the last round is discarded. `*flag`
is 1 when a round found both residuals within `thr` at a power of 45
or less; 2 when no round did but at least one round (of a mode other
than 1) read both differences within 9 at a power of 44 or less; 0
otherwise.

Oddities, as observed:

- With `mode` not 1 the function leaves bus word (1, 2) at 32, the
  value of its last measurement, not at what the caller had forced.
- In `mode` 1 a power above 45 only prevents the exit of step 5; the
  correction is still stepped. In the other modes a power above 44
  freezes the correction for that round.
- The two thresholds differ by one (44 for stepping, 45 for
  accepting).
- `nb` matters in `mode` 1 only.
- The `e0` form of the replacement in step 3 (`abs(e0.i) > 49`)
  never reaches a store. In `mode` 1 `e0` is (0, 0, 0). In the other
  modes `thr` is 1, `mul` 1 and `sh` 0, so `da` is 0 only when `i`
  is 0, and step 6 uses `da` only when `abs(i) > 1`; the same for
  `db`. The constant 49 can therefore not be told from 50 by any
  trace (checked: an implementation with 50, or with `>=`, gives
  the same accesses in every run of section 7, direct calls
  included).
- Bits 9 and above of a starting value outside 0..511 reach entry 46
  in the first round (it masks its fields,
  `spec/init_defaults.md` 3.4: the bits spill into the word-number
  field). Starting values are 0x100 or halves of stored DC words; only
  a stored word that is out of range can cause it.

### 3.3 Sweep

Observed at 0x400d0d20..0x400d10e1. Arguments: `bt`, first mode
`m0`, end mode `m1`, the RF gain list `rf` (bytes), three table
addresses (the driver passes those of `RFDC`, `BBDC` and `CHDC`, and
the steps below name the tables so), `n_rf`, and two bytes that are
not used. The driver calls it with modes 0..0 (Bluetooth:
`m0` 0, `m1` 1) and 0..2 (Wi-Fi: `m0` 0, `m1` 3).

Local state: a DC pair `c`; a flag array `F[0..13]` of bytes, **not
initialised**; an estimate buffer that nothing reads.

1. Entry 16 with 1 (RX sample clock on). Entry 15 with 1 (TX sample
   clock on).
2. Retune to channel 14.
3. For `m = m0, m0 + 1, ..` while `m < m1` (nothing if `m0 >= m1`):
   1. Mode set-up:

      | `m` | Forces, in order | `items` | `chans` | Starting pair `c` |
      |-----|------------------|---------|---------|-------------------|
      | 0 | (2, 2) <- 0x100; (3, 2) <- 0x100 | `n_rf` | 1 | (0x100, 0x100) |
      | 1 | (2, 1) <- `RFDC[10] >> 16`; (3, 1) <- `RFDC[10] AND 0xffff` | 4 | 1 | (0x100, 0x100) |
      | 2 | (2, 2) <- `BBDC[1] >> 16`; (3, 2) <- `BBDC[1] AND 0x1ff` | 1 | 14 | (`s16(RFDC[10] >> 16)`, `s16(RFDC[10])`) |

      (The low half goes out with 16 bits in mode 1 and with 9 bits
      in mode 2; the high halves with 16 bits. As observed.)
   2. `ri` = 0 if `bt`, else 9. `bi = 0`, `ci = 0`.
   3. For `ch` = 1 .. `chans`:
      1. If `m` is 2: retune to channel `ch`.
      2. If `bt`: `v` = Bluetooth RX capacitor byte of register 4
         (`spec/cal_synth_rc.md` 3.5: one I2C read of 0x64/0/4); I2C
         write 0x64/0/4 <- `v`. Then the same for register 7: one
         I2C read of 0x64/0/7, I2C write 0x64/0/7 <- the byte.
      3. For `j` = 0 .. `items - 1` (nothing if `items` is 0):
         - `m` = 0: force (0, 1) <- 0x184; entry 50 with
           `rf[j] << 8`; step (3.2) with mode 0, 0x800, `c`, flag
           `F[ci]`; `RFDC[ri] <- pack(c)`; `ri <- ri + 1`.
         - `m` = 1: force (0, 1) <- 0x184; entry 50 with
           `(rf[1] << 8) OR (K[j] << 3)`; step with mode 1, 0x800,
           `c`, flag `F[ci]`; `BBDC[bi] <- pack(c)`;
           `bi <- bi + 1`.
         - `m` = 2: force (0, 1) <- 0x184; entry 50 with
           `rf[n_rf - 1] << 8`; force (2, 2) <- `BBDC[1] >> 16`; force
           (3, 2) <- `BBDC[1] AND 0x1ff`; step with mode 2, 0x800, `c`,
           flag `F[ci]`; `CHDC[ci] <- pack(c)`; `ci <- ci + 1`.
4. If `bt` is 0: ordering (3.4) of `CHDC` with `F`. Otherwise:
   retune to channel 14.
5. Entry 16 with 0. Entry 15 with 0.

What carries over:

- `c` is set once per mode and then only changed by the steps: every
  step starts from the result of the step before it (the next RF
  gain setting, the next baseband stage, the next channel).
- `ci` advances only in mode 2. In modes 0 and 1 every step writes
  its flag to `F[0]`, and nothing reads it: mode 2 overwrites
  `F[0..13]` before the ordering runs.
- The tables are read when used: mode 1 reads the `RFDC[10]` that mode
  0 has just stored (index 10 is the second Wi-Fi entry, the one of
  `rf[1]`), mode 2 the `BBDC[1]` that mode 1 has just stored.

With the lists and counts of init (`spec/init_baseband.md` 6.1, 6.2):

| Run | Mode | Steps | Stored |
|-----|-----:|------:|--------|
| Bluetooth, `n_rf` 9 | 0 | 9 | `RFDC[0..8]`, for the nine Bluetooth RF gain settings |
| Wi-Fi, `n_rf` 9 | 0 | 9 | `RFDC[9..17]`, for Wi-Fi RF gain settings 0x00 .. 0x50 |
| | 1 | 4 | `BBDC[0..3]`, at RF gain 0x04 with baseband codes `K[0..3] << 3` |
| | 2 | 14 | `CHDC[0..13]`, at RF gain `rf[n_rf - 1]` (0x50) on channels 1..14 |

Oddities, as observed:

- The code also has a branch for `m` of 3 and above (set-up as for
  mode 2 but one channel and no retune; the single step is done at
  `rf[0]`, with the mode number passed on, and stored to `CHDC[0]`).
  No caller reaches it. It was exercised by direct calls only
  (section 7); an implementation may leave it out.
- With `bt` 0 and a mode range that does not include 2, the ordering
  would read flags that nobody wrote. No caller does that.
- With `n_rf` 12 (the driver's `k` = 0) mode 0 of the Wi-Fi run
  stores `RFDC[9..20]`; index 20 is `CHDC[0]` and is overwritten by
  mode 2.
- Mode 1 always uses `rf[1]`, whatever `n_rf` is.
- The Bluetooth capacitor bytes written in step 3.3.2 are not put
  back by this routine (see Open points).

### 3.4 Ordering of the per-channel results

Observed at 0x400d0c34..0x400d0ce5.
`void (uint32_t CHDC[14], const uint8_t F[14])`. No hardware access.

1. `t` = 1 if any of `F[0..13]` is 1, else 2.
2. For `i` = 0 .. 13 in order: if `F[i]` is 1, leave `CHDC[i]`
   alone. Otherwise let `j` be the index with `F[j] = t` that is
   nearest to `i` (smallest `abs(i - j)`; of two at the same
   distance the lower index; `j = i` if no flag equals `t`), and
   `CHDC[i] <- (CHDC[j] AND 0xffff0000) OR (CHDC[j] AND 0x1ff)`.

So a channel whose step did not end with flag 1 takes the word of the
nearest channel that did; if no channel ended with 1, the channels
with flag 0 take the word of the nearest channel with flag 2, and a
channel with flag 2, or any channel when no flag is 1 or 2, keeps its
own word with bits 9..15 cleared (they are 0 already).

The source words are read as the loop goes; this cannot matter,
because a word that serves as a source is either never rewritten (flag
1) or rewritten with itself.

### 3.5 Driver

Observed at 0x400d1330..0x400d155f. Arguments: `bt` (8 bits), the RF
gain list `rf`, `n_rf` (8 bits), and three that are not used (the
second, fourth and fifth of the original's six; `spec/hybrid_link.md`
(d)). It neither tests nor sets flags bits 8 and 17: its caller does
(`spec/init_baseband.md` 6.2 steps 5 and 6).

**Bluetooth form** (`bt` not 0):

1. `v0` = read I2C field 0x67/1/15 [2:0].
2. I2C field 0x67/1/15 [2:0] <- 0.
3. `TRX` bit 14 <- 1.
4. `TRX` bit 15 <- 1.
5. Entry 48 (parallel bus forced mode).
6. Entry 52 with 0 (receive chain words).
7. `r` = read back (1, 1); force (1, 1) <- `r OR 2`.
8. `IQC` bit 27 <- 0.
9. Entry 52 with 0.
10. `r` = read back (1, 1); force (1, 1) <- `r OR 2`.
11. Sweep (3.3) with `bt` = 1, `m0` = 0, `m1` = 1, `rf`, the three
    tables, `n_rf`.
12. `TRX` bit 15 <- 0.
13. Entry 52 with 0.
14. Entry 49 (memory-driven mode).
15. I2C field 0x67/1/15 [2:0] <- `v0`.

**Wi-Fi form** (`bt` = 0):

1. `TRX` bit 14 <- 1.
2. `TRX` bit 15 <- 1.
3. Entry 48.
4. Entry 52 with 0.
5. Load the flags word. If bit 10 (0x400) is clear: RX IQ calibration
   (4.7) with (0, 128, the address of `S[56]`, 0); then load the
   flags word again, OR 0x400 in, store.
6. `IQC` bit 27 <- 0.
7. Entry 52 with 0.
8. Sweep with `bt` = 0, `m0` = 0, `m1` = 3, `rf`, the three tables,
   `n_rf`.
9. `TRX` bit 15 <- 0.
10. Entry 52 with 0.
11. Entry 49.

Oddities, as observed:

- Steps 6 and 7 of the Bluetooth form are repeated as steps 9 and 10
  after the `IQC` write; the second entry 52 undoes the bit that step
  7 set, and step 10 sets it again.
- `TRX` bit 14 is not cleared by the driver itself. The sweep ends
  with entry 16 with 0, which clears bits 15 and 14, so the driver's
  own clearing of bit 15 changes nothing.
- The RX IQ calibration is inside the routine that flags bit 17
  guards: with bit 17 set and bit 10 clear it does not run.

**Meaning (not normative).**

- 3.2: a closed loop on one correction DAC pair. In modes other than
  1 the residual is not the absolute offset but the **difference**
  between two readings, with the first baseband stage off (word
  (1, 2) = 0) and on (32, the bus bit of stage code bit 0,
  `spec/init_defaults.md` 3.8). An offset that enters before that
  stage changes with its gain, an offset behind it does not, so the
  difference isolates the RF-stage offset and the loop nulls it
  without knowing the baseband offsets (**Likely**). Mode 1 then
  nulls what is left, with the RF correction fixed, once per
  baseband stage count: `nb` is the number of stages on, each
  doubling the gain, hence the step `2i >> (nb - 1)` and the wider
  tolerance `nb - 1` (**Likely**). If the bus reads back what entry
  50 forced, `nb` is 0, 1, 2, 3 for the four codes of mode 1, so
  `thr` is 1, 1, 1, 2 and `sh` 0, 0, 1, 2 (**Known** arithmetic).
- Step unit: one DAC step of the RF correction moves the difference
  reading by about one unit, since the loop subtracts the reading
  itself (**Likely**; it is the loop gain the code assumes).
- `g > 0x186`: `g` is the chain-enable word that entry 50 has just
  forced: 0x184, plus bit 1 and bits [6:3] from the RF gain setting.
  It is above 0x186 exactly when bits [6:3] of the RF gain byte are
  not all 0, i.e. for every setting of the lists except 0x00 and 0x04
  (**Known** arithmetic, if the bus reads back what was forced). At
  those higher RF gains a step is limited to 5 DAC steps per round
  (**Likely** because the loop gain is higher and the reading noisier
  there).
- Powers 44 and 45 (dB of section 2.3): a reading taken while a
  signal is on air is not trusted; the round is wasted rather than
  stepping on it (**Likely**).
- Flags: 1 "converged", 2 "did not converge but was close at least
  once in quiet conditions", 0 "failed" (**Known** from the steps).
  3.4 patches channels that did not converge with the result of the
  nearest channel that did, on the assumption that the offset
  changes slowly with frequency (**Likely**).
- 3.3: mode 0 finds the RF-stage correction for every RF gain
  setting, on channel 14, where step 2 left the synthesiser; mode 1
  the baseband-stage correction for 0, 1, 2 and 3 stages, at the
  second-lowest RF gain; mode 2 the RF-stage correction of the
  highest RF gain in use on each of the 14 channels, because there
  the offset depends on the LO frequency (**Likely**,
  `spec/state.md`). These are exactly the three sets the gain memory
  writer reads (`spec/init_baseband.md` 6.4).
- Bluetooth run: the RX capacitor codes are lowered by 5 before the
  measurement (`spec/cal_synth_rc.md` 3.5): **Guess** the tank is
  retuned to where the Bluetooth receiver operates. Only the RF
  corrections are measured; Bluetooth entries carry neutral baseband
  corrections (`spec/rx_gain.md`).
- Driver: bus word (1, 1) bit 1 is set for the Bluetooth
  measurements only; **Guess** it selects the Bluetooth receive
  path (the TX side uses the same bit for a PA code with bit 8,
  `spec/init_defaults.md` 3.9).

## 4. RX IQ calibration

The ROM functions of 4.1 to 4.6 are not replaced by the library. They
were read in `esp32_rev0_rom.elf`; their bytes, literals included, are
the same in `esp32_rev300_rom.elf`. They call each other, and entries
17, 19, 80, 81 and 82, through the ROM function table, so the
replaced entries 81 and 82 are the ones that run.

### 4.1 Entry 8, `rom_set_loopback_gain`

ROM 0x40003060..0x400030b4. `void (uint16_t pa, uint16_t w01, uint16_t bb)`.
Five forces, in this order:

| Call | bus | word | value |
|-----:|----:|-----:|-------|
| 1 | 4 | 1 | 127 |
| 2 | 5 | 1 | `pa` |
| 3 | 0 | 1 | `w01` |
| 4 | 1 | 1 | 0x1f9 |
| 5 | 1 | 2 | `bb` |

### 4.2 Entry 86, `rom_rxiq_set_reg`

ROM 0x40005a00..0x40005a63. `int8_t (int8_t v, bool sel)`; the low 8
bits of each argument are used. The same as entry 74
(`spec/cal_tx_dc_iq.md` 1.3) on other fields:

1. `lim` = 15 if `sel` is not 0, else 31.
2. `r` = `lim` if `s8(v) > lim`; `u8(-lim)` if `s8(v) < -lim`;
   otherwise `u8(v)`.
3. **Plain load** of 0x600050dc (`IQC`), then one store:
   - `sel` not 0: [20:16] replaced by `r AND 0x1f`;
   - `sel` = 0: [26:21] replaced by `r AND 0x3f`.
4. Return `r` (the 8-bit pattern).

Two accesses.

### 4.3 Entry 85, `rom_rxiq_get_mis`: mismatch from the correlation words

ROM 0x400058e4..0x400059f5.
`void (uint8_t shift, int8_t out[2], bool print)`.

1. Four **plain loads**, in this order: 0x60006080 (`IQA`), 0x6000608c
   (`IQD`), 0x60006088 (`IQX`), 0x60006084 (`IQB`). Each value is
   taken as int32_t and shifted right arithmetically by
   `(shift - 2) AND 31`; call the results `A`, `D`, `X`, `B`.
2. 32-bit, wrapping: `sm = A + D`, `df = B - X`, `cs = X + B`,
   `ad = A - D`.
3. 64-bit signed, wrapping, each product being the full 64-bit
   product of two int32_t:
   `den = sm * sm + df * df`;
   `n1 = sm * ad - df * cs`;
   `n2 = sm * cs + df * ad`.
4. If `den` is 0, `den = 1`.
5. `out[0] = (s8(q1) + 1) >> 1` with `q1 = (n1 << 9) / den`;
   `out[1] = (s8(q2) + 1) >> 1` with `q2 = (n2 << 9) / den`.
   The shift by 9 is on the 64-bit value and wraps; the division is
   the signed 64-bit division of `__divdi3` (truncating); of each
   quotient only the low 8 bits are used. Each result is stored as
   one byte (-64..64).
6. If `print` is not 0: one plain load of 0x600060e4 and a diagnostic
   print.

Four accesses (five with `print`). `out[0]` is written "gain
mismatch" and `out[1]` "phase mismatch" below.

### 4.4 Entry 87, `rom_rxiq_cover_mg_mp`: two correction rounds

ROM 0x40005a68..0x40005b46.
`void (uint8_t shift, int8_t *g_out, int8_t *p_out, bool print)`.

`len = (1 << shift) AND 0xffff`. `g = 0`, `p = 0` (kept as 8-bit
patterns). Two times:

1. `k = ((s8(p) * s8(p) + 128) >> 8) AND 0xff`.
2. `g <- u8(`entry 86 with `(s8(g - k), 1))`.
3. `p <- u8(`entry 86 with `(s8(p), 0))`.
4. Entry 81 with (1, `len`).
5. `(mg, mp)` = entry 85 with (`shift`, a local pair, `print`).
6. `g <- u8(k + mg + g)`; `p <- u8(p - mp)`.
7. Entry 82.

Then:

1. `g <- max(min(s8(g), 15), -15)`; entry 86 with (`g`, 1).
2. `p <- max(min(s8(p), 31), -31)`; entry 86 with (`p`, 0).
3. `*g_out <- g`, `*p_out <- p` (one byte each).

In step 6 the new `g` is formed from the value entry 86 returned in
step 2, that is, from the clamped register value, not from the `g`
before step 2.

### 4.5 Entry 88, `rom_rfcal_rxiq`: one measurement with the tone

ROM 0x40005b4c..0x40005bb4.
`void (uint8_t shift, int16_t tone, uint8_t att, int8_t out[2], bool print)`.

1. Plain load of 0x600050dc (`IQC`); store the value with bit 27 set.
2. Plain load of `IQC`; store the value with bit 28 cleared.
3. Entry 17 with (1, `tone`, `att`, 0, 0, 0) ("tone on at `att`",
   `spec/cal_tx_power.md` 1.3).
4. `(g, p)` = entry 87 with (`shift`, .., .., `print`).
5. Entry 19 with 1 (tone off).
6. `out[0] <- g`, `out[1] <- p`.

### 4.6 Entry 89, `rom_get_rfcal_rxiq_data`: up to four measurements, one word

ROM 0x40005bbc..0x40005cd8.
`uint16_t (int16_t tone, uint8_t att, bool print)`.

`sg = 0`, `sp = 0` (int16_t sums). For pass `n` = 1, 2, 3, 4:

1. `(g, p)` = entry 88 with (14, `tone`, `att`, a local pair,
   `print`); both taken as int8_t.
2. If `print` is not 0: a diagnostic print.
3. If `n >= 2` and `abs(g' - g) < 2` and `abs(p' - p) < 2`, where
   `g'` and `p'` are the pair of the pass before: the result is
   `rg = ((g + g' + 1) >> 1) AND 0xff`,
   `rp = ((p + p' + 1) >> 1) AND 0xff`; go to step 6.
   (The gain is compared first; the phase only when the gains
   agree.)
4. `sg <- s16(sg + g)`, `sp <- s16(sp + p)`; remember `(g, p)` as
   the pair of the pass before.
5. If `n` is 4: `rg = ((sg + 2) >> 2) AND 0xff`,
   `rp = ((sp + 2) >> 2) AND 0xff`; go to step 6. Otherwise the next
   pass.
6. `rg <- max(min(s8(rg), 15), -15)`;
   `rp <- max(min(s8(rp), 31), -31)`. Return
   `((rg AND 0x1f) << 6) OR (rp AND 0x3f)`.

So: it measures until two **consecutive** measurements agree within 1
in both numbers and returns their rounded mean; if the fourth still
disagrees with the third, it returns the rounded mean of all four.
With entry 88's shift of 14 each measurement is two estimator runs
with the length field of entry 81 at 0x4000.

Two observations about the code, neither of which changes the above:

- At the top of every pass the function saves the contents of a
  processor register as "the gain of the pass before". On the first
  pass nothing has set that register (the emulator's `--stale-log`
  reports the read, once per call); the saved value is not used on
  that pass, because the comparison of step 3 is skipped for
  `n` = 1. From the second pass on the register holds the gain the
  previous pass measured: after it has served as the pass counter for
  the print and for the "first pass" test, each path that goes round
  the loop reloads it with that gain. The comparison is therefore
  with the previous **measurement**, on every pass, as written in
  step 3 (checked by direct calls, section 7).
- The limits of step 6 cannot act: entry 87 has already limited every
  measurement to the same ranges, and a mean of values in a range is
  in it.

### 4.7 The procedure

Observed at 0x400d08ec..0x400d0c2e.
`void (bool bt, int16_t tone, uint16_t out[4], bool print)`. Its only
caller is the Wi-Fi form of the driver (3.5 step 5), with
(0, 128, the address of `S[56]`, 0).

Tables (read-only data, copied to the stack on entry):

- `PA[0..4]` = 0x0d, 0x0c, 0x04, 0x00, 0x00 (bytes, at 0x3f400070);
- `BG[0..4]` = 0x00, 0x20, 0x28, 0x2c, 0x2e (uint16_t, at 0x3f400078;
  the fifth is not used).

Steps:

1. Entry 10 with 1 (loopback on: I2C field 0x67/1/0 bit 6 <- 1, entry
   15 with 1, entry 16 with 1; `spec/cal_tx_dc_iq.md` 1.2).
2. I2C field 0x64/0/4 bit 7 <- 1.
3. `IQC` bit 27 <- 1. `IQC` bit 28 <- 0. `IQC` bit 12 <- 0. (Three
   read-modify-writes.)
4. `t = S16[76]` (the IQ word of the loopback TX IQ calibration,
   `spec/cal_tx_dc_iq.md`; loaded between the read and the write of
   the third read-modify-write of step 3).
   `tg = (t >> 6) AND 0x1f`, minus 32 if above 15;
   `tp = t AND 0x3f`, minus 64 if above 31.
   Entry 74 with (`tg`, 1); entry 74 with (`tp`, 0).
5. A DC quadruple `c[0..3]` with `c[0] = c[1] = 0x100` (set once,
   before the loop). For `i` = 0, 1, 2, 3:
   1. `bb = BG[i] + 128`; `pa = PA[i]`. Entry 8 with
      (`pa`, 0x104, `bb`).
   2. If `bt` is not 0: `r` = read back (1, 1); force
      (1, 1) <- `r OR 2`.
   3. Entry 84 with (4000, `c`, 10, 0, 0).
   4. `att = 24`. Up to two probes, `k` = 0, then 1:
      1. `a = att` (the attenuation that step 5 will use if the loop
         ends here).
      2. Force (1, 1) <- 0x1f1. Force (1, 1) <- 0x1f9.
      3. Entry 17 with (1, `tone`, `att`, 0, 0, 0).
      4. Entry 81 with (1, 0x3ff).
      5. `pw = s32(read ESTP) >> 7`.
      6. If `print` is not 0: read `ESTI`, read `ESTQ`, diagnostic
         print.
      7. Entry 82. Entry 19 with 1 (tone off).
      8. By `pw`:
         - `pw > 0x20000` (too strong): if `k` is 0 and `pa` is not
           0: `pa <- PA[i + 1]` (`att` unchanged, `a = att`);
           otherwise `att <- min(att + 24, 120)` and `a = att`. In
           both cases then force (5, 1) <- `pa`.
         - `0xfff < pw <= 0x20000` (in range): leave the probe loop
           without any access.
         - `pw <= 0xfff` (too weak): if `k` is 0 and `i` is not 0:
           `pa <- PA[i - 1]` (`att` unchanged, `a = att`); otherwise
           `att <- 0` and `a = 0`. In both cases then force
           (5, 1) <- `pa`.
   5. If `print` is not 0: a diagnostic print.
   6. `out[i] <-` entry 89 with (`tone`, `a`, `print`), stored as 16
      bits.
6. Entry 10 with 0.
7. I2C field 0x64/0/4 bit 7 <- 0.
8. `IQC` bit 28 <- 1. `IQC` bit 12 <- 1.

Notes:

- `c` is shared by the four passes: the word 1 pair that entry 84
  finds in one pass is its starting point in the next.
- A change of `pa` or `att` made by the second probe is not probed
  again; the measurement of step 5.6 uses it as it is.
- `att` can only be 0, 24, 48 or 72, so the limit of 120 never acts.
  It starts at 24 and each of the two probes can add 24 once. The
  first probe adds only when `pa` is 0 at that point, which is the
  pass `i` = 3 alone (`PA[3]` is 0; in the other passes a first probe
  that reads "too strong" takes the next PA code instead). So 72 is
  the fourth word's measurement with both probes reading "too
  strong", 48 a single addition, and 0 follows a probe that read
  "too weak" as the second probe or in the pass `i` = 0. Observed in
  the original:
  with `ESTP` held above the window, entry 89 is called with 48, 48,
  48 and 72 for `i` = 0..3 (section 7, "The implementation
  compared").
- The original takes the register number of step 7 from its loop
  counter, which is 4 at that point. As observed; the access is the
  same as in step 2.
- The original reads `PA[i - 1]` through a pointer one byte before
  the table; for `i` = 0 that byte is not table data, but the branch
  that would use it requires `i` not 0.
- `out` is written entry by entry, each after its measurement.

**Meaning (not normative).**

- The transmitter's test tone is looped back into the receiver, and
  the receiver's I/Q imbalance is measured from the correlations of
  the received tone and corrected in the `IQC` fields; the result is
  the correction that leaves no measurable mismatch (**Likely**).
  One word per baseband stage count 0, 1, 2, 3: `BG[i]` are the bus
  forms of stage codes 0, 1, 5, 13 (**Known** arithmetic: bit 5 of
  the bus word is stage bit 0, bits 3, 2, 1 are stage bits 2, 3, 4),
  and 128 puts 2 in the fine-step field. The gain memory writer picks
  the word by the number of stages on (`spec/rx_gain.md`).
- `PA[]`: the PA codes used for the loopback, from stronger to weaker
  (**Likely**); `pa` goes on bus word (5, 1), the PA code word. With
  more baseband gain a weaker drive is used. The probe keeps the
  level at the estimator inside a window of 0x1000..0x20000 (after
  the shift by 7; a factor of 32, 15 dB): too strong, take the next
  weaker PA code or add 24 units (6 dB if the unit is 0.25 dB,
  `spec/cal_tx_power.md` 0) of tone attenuation; too weak, go back to
  the stronger PA code or remove the attenuation (**Likely**).
- Step 4 loads the TX IQ correction that the loopback TX IQ
  calibration found (`S16[76]`), so that the tone that comes back is
  free of the transmitter's own imbalance (**Likely**). This is the
  reader of the "one further IQ-format word" of `spec/cal_data.md`.
- Bus word (1, 1) = 0x1f9 with a pulse of 0x1f1 (bit 3 off, then on)
  before each probe: **Guess** a reset of a peak detector or of the
  loopback amplifier.
- I2C 0x64/0/4 bit 7: **Guess** detunes or shorts the receiver input
  tank so that only the loopback signal reaches the mixer.
- Entry 85 (**Guess** for the physics, **Known** for the arithmetic):
  with `A` and `D` the powers of the two arms and `B`, `X` their
  cross-correlations, `out[0]` is 256 times `(A - D) / (A + D)` and
  `out[1]` 256 times `(B + X) / (A + D)` when `B` and `X` are equal:
  the amplitude imbalance and the sine of the phase error, in units
  of 1/256 (0.034 dB and 0.22 degrees). The correction fields are in
  the same units, since entry 87 adds the measured mismatch straight
  into them.
- Entry 87's `k` is `p * p / 256`, rounded: a second-order term by
  which the gain correction is reduced when a phase correction is
  applied (**Known** arithmetic; **Guess** the phase corrector adds a
  little amplitude).
- The result word is the 11-bit IQ word of a gain memory entry: gain
  in [10:6], phase in [5:0] (**Known**, the same format as the TX IQ
  words).

## 5. Hook-level contracts

The hook exists already (`src/cedar_hooks.h`):
`cedar_hook_rx_dc_cal(phy, bt, rf, n_total, codes, n_rf)`, called by
our RX gain driver (`spec/init_baseband.md` 6.2 steps 5 and 6) only
while flags bit 8 (`bt` true) or bit 17 (`bt` false) is clear; the
caller sets that bit afterwards. Behind it is the driver of section
3.5. `n_total` and `codes` are not used by the routine.

Common to both forms: the ROM table is installed; the RF half has
run; "initialised" (0x3ffb0044) is 1, which decides what the I2C
accesses on hosts 0 and 1 do (`spec/cal_tx_dc_iq.md` 1.2); steps B1 to
B11 have run; step 4 of the RX gain driver has run in the same call
(the synthesiser is tuned by ROM entry 63 and flags bit 9 is set).
"Retune state" is as in `spec/cal_tx_power.md` 7: everything
`spec/channel_change.md` 4 and 5 read and write; of the variables in
0x3ffb0000..0x3ffb02ff the retunes changed only the channel data
image (0x3ffb02ac, 20 bytes) and, transiently, "software retune in
progress" (0x3ffb02a5) in the runs made.

### 5.1 `cedar_hook_rx_dc_cal` with `bt` true (3.5, Bluetooth form)

- Reads: the list `rf[0..n_rf-1]` (init passes the Bluetooth list at
  0x3ffb0014 and 9); `BP[1]`; retune state. It does not read the
  flags.
- Writes: `RFDC[0..n_rf-1]`; `S[81]` (14); retune state. Nothing else
  in `S`; `BBDC` and `CHDC` are not touched.
- Hardware on return: tuned to channel 14; I2C 0x64/0/4 and 0x64/0/7
  as the sweep wrote them, unless the final retune rewrites them
  (Open points); I2C 0x67/1/15 [2:0] as on entry; `TRX[17:14]` = 0;
  `IQC` bit 27 = 0; parallel bus in memory-driven mode, the forced
  words as entry 52 with 0 and the last step left them.

### 5.2 `cedar_hook_rx_dc_cal` with `bt` false (3.5, Wi-Fi form)

- Reads: flags (bit 10); the list `rf` (init: the Wi-Fi list at
  0x3ffb0020, `n_rf` 9), including `rf[1]` and `rf[n_rf - 1]`;
  `S16[76]` (only if the RX IQ calibration runs); `RFDC[10]` and
  `BBDC[1]`, both after it has written them itself; `BP[1]`; retune
  state.
- Writes: if flags bit 10 was clear, `S16[56]`, `S16[58]`,
  `S16[60]`, `S16[62]` (the RX IQ words) and flags bit 10;
  `RFDC[9..8+n_rf]`; `BBDC[0..3]`; `CHDC[0..13]` (`RFDC[20..33]`);
  `S[81]` (14); retune state.
- Hardware on return: tuned to channel 14; `TRX[17:14]` = 0; `IQC`
  bit 27 = 0; if the RX IQ calibration ran, also `IQC` bits 28 and 12
  = 1, `IQC[4:0]` and `[10:5]` from `S16[76]`, `IQC[20:16]` and
  `[26:21]` the last RX IQ measurement, I2C 0x67/1/0 bit 6 = 0, I2C
  0x64/0/4 bit 7 = 0, tone off; parallel bus in memory-driven mode.

### 5.3 RX IQ: where a hook is needed

When this section was written the whole driver ran in the original
and the RX IQ calibration had no hook. A build that runs our driver
of section 3.5 and leaves section 4.7 to the original needs one **at
step 5 of the Wi-Fi form**: between the entry 52 of step 4 and the
`IQC` write of step 6. It exists now as proposed here
(`src/cedar_hooks.h`, used when `CEDAR_USE_HOOK_RX_IQ` is defined
and `CEDAR_USE_HOOK_RX_DC` is not; `spec/hybrid_link.md` (d)):

    void cedar_hook_rx_iq_cal(struct cedar_phy *phy);

- Called only while flags bit 10 is clear; the caller (our driver)
  sets bit 10 afterwards, as the original's driver does. The
  original's routine neither tests nor sets the flag.
- The shim function for it exists,
  `void cedar_shim_rx_iq_cal(void)` (`spec/hybrid_link.md` (d)): it
  calls the routine at 0x400d08ec (a global symbol) with
  (0, 128, the address of the original's `S[56]`, 0). The hook calls
  it between the usual export and import of `spec/hybrid_link.md`
  (d).
- Reads: `S16[76]`. Writes: `S16[56..62]` (four words). No retune, no
  other variable.
- Hardware on entry, as the driver's steps 1 to 4 leave it: forced
  bus mode, receive chain words of entry 52 with 0, `TRX` bits 14 and
  15 set; tuned to wherever the caller left the synthesiser (channel
  14 after a Bluetooth run in the same call, otherwise 2437 MHz).
  Hardware on return: as listed in 5.2 for the RX IQ part; in
  addition both sample clocks are gated off (entry 10 with 0) and the
  bus words are those of the last entry 8, entry 84 and probe. The
  driver's next steps (`IQC` bit 27, entry 52, the sweep's clock
  enables) do not depend on any of that.

Only the Wi-Fi form of the RX gain driver's step 6
(`spec/init_baseband.md` 6.2) reaches it; nothing else in the
library calls 0x400d08ec.

### 5.4 Table entries and shared pieces

- Entries 81, 82, 83 and 84 are replaced entries: the table must hold
  them whoever implements the calibrations, because ROM entry 87
  calls 81 and 82 through the table, and two routines of the original
  outside this file call them too (0x400d55ac: 81 and 82; 0x400d494c:
  84). They keep no state.
- Entries 8, 85, 86, 87, 88 and 89 are ROM code and can be called as
  they are by an implementation of section 4.7; sections 4.1 to 4.6
  are there for an implementation that wants its own, and to explain
  the trace. If the ROM's are called, the "previous gain" register of
  entry 89 (4.6) needs no care: its first-pass value is not used.
- The two forms share no variable besides the tables they write, and
  the Bluetooth form's results (`RFDC[0..8]`) are not read by the
  Wi-Fi form. Either form can be replaced without the other.
- The RX IQ calibration depends on the loopback TX IQ result
  `S16[76]` (step B7, `spec/cal_tx_dc_iq.md`) and on nothing else of
  the earlier calibrations.

## 6. State

Addresses in the reference ELF. Linkage as in `symbols.txt`.

| Address | Type | Meaning | Initial | Linkage | Read / written by |
|---------|------|---------|---------|---------|-------------------|
| 0x3ffb0058 | uint32_t | flags (`S[0..3]`) | 0 | global (the saved block) | bit 10 tested and set in 3.5 |
| 0x3ffb0090 (`S[56]`) | uint16_t[4] | RX IQ words | 0 | global | written in 4.7 |
| 0x3ffb00a4 (`S[76]`) | uint16_t | IQ word of the loopback TX IQ calibration | 0 | global | read in 4.7 |
| 0x3ffb00a9 (`S[81]`) | int8_t | current channel | 0 | global | written in 3.1 |
| 0x3ffb0120 | uint32_t[34] | RF DC words `RFDC`: 0..8 Bluetooth RF gain settings, 9..19 Wi-Fi RF gain settings (9..17 written at init), 20..33 channels 1..14 at the highest RF gain in use | 0 | global | written in 3.3, 3.4; index 10 read in 3.3 |
| 0x3ffb0218 | uint32_t[4] | baseband DC words `BBDC`, for 0, 1, 2, 3 baseband stages | 0 | global | written in 3.3; index 1 read in 3.3 |
| 0x3ffb01a9 (`BP[1]`) | uint8_t | crystal select | 0 | global (the block) | read in 3.1 |
| 0x3ffb0014 | uint8_t[9] | Bluetooth RF gain list (`spec/init_baseband.md` 6.1) | there | **file-local** | read through the `rf` argument |
| 0x3ffb0020 | uint8_t[12] | Wi-Fi RF gain list | there | **file-local** | read through the `rf` argument |
| 0x3ffb0044 | uint8_t | initialised | 0 | global | read by the I2C accessors under entries 38, 40, 41, 42 |
| 0x3ffb0034 | pointer | `g_phyFuns` | | global | every "entry n" |

Read-only data (file-local in the original; an implementation carries
its own copies):

| Address | Content |
|---------|---------|
| 0x3f400064 | `K[0..4]`, uint16_t: 0, 1, 5, 13, 29 (copied to the stack by the sweep) |
| 0x3f400070 | `PA[0..4]` of 4.7 |
| 0x3f400078 | `BG[0..4]` of 4.7 |
| 0x3f400084 | two uint16_t 0x100, 0x100: the initial DC pair of the sweep, replaced by every mode set-up before use |
| 0x3f400904 | `G[0..5]` of 2.5 |

Every function of sections 2 and 3 and the procedure of 4.7 is a
global symbol in the original. The two RF gain lists are file-local,
but these routines only receive their addresses as arguments. No
variable is private to these routines: all results are in `S`,
`RFDC` and `BBDC`, which the map of `spec/hybrid_link.md` (d)
already exchanges.

Value ranges: a stored DC word has both halves in 0..511. `n_rf` is
1..12 (9 at init); mode 1 needs `n_rf >= 2` to be meaningful. An RX
IQ word is 11 bits, gain -15..15 in [10:6] and phase -31..31 in
[5:0], both two's complement.

## 7. How this was checked

All with the original running in the project emulator, under scratch
drivers outside the repository (kept, for the session, in
`/tmp/claude-1000/s/757190270076/scratchpad/rxc/`: `rxmodel.py` is
the model, `h.py` the machine set-up, `full.py` and `direct.py` the
two drivers, `covrep.py` the coverage report). They build on the
harness of the TX power work (chain-tagged trace, reads through
`esp_dport_access_reg_read` marked apart from plain loads). Model
options `forced,fold` with the hooked I2C accessors and
`forced,fold,i2c` with the real ones; `--stale real` unless said.

**The model.** `rxmodel.py` was written from the steps of sections 2
to 4 and of the cited sections of other files (entries 46, 47, 48,
49, 50, 52, 15, 16, 17, 19, 10, 74, 93, the Bluetooth capacitor
byte). It takes every read value from the trace and must produce the
same kind (read through the access function, plain load, store, I2C
read, I2C write, delay, print), address and order of every access and
the same value of every store, and must end exactly where the trace
ends. The accesses of the retune proper (0x400daf0c) were skipped by
attribution to that function. After each replay the model's image of
0x3ffb0000..0x3ffb02ff was compared with the original's memory
(except the channel data image and 0x3ffb02a5, which the retune
owns), and results returned through pointers or as values were
compared too.

**What the emulator reads.** The estimator has no model in
`analysis/emu`: its result registers read as seed-derived constants,
so with the plain model every estimate of a run is the same, every
step runs its full round count or ends at once, and the parallel bus
read-back is a constant too. To reach the branches, the scratch
set-up adds, on top of the project's machine:

- the parallel bus read-back registers return what was last forced
  (so `nb`, `f` and `g` of 2.5 and 3.2 take their real values);
- "rand": every read of `ESTI`, `ESTQ`, `ESTP` and of `IQA` .. `IQD`
  is drawn afresh from mixtures that favour the thresholds (residuals
  around 0, 1, 2, 9, 10, 50; powers around 35, 44, 45, 47; the probe
  level around 0xfff and 0x20000);
- "radio": a small closed-loop model: the DC readings are a linear
  function of the four forced DC words and of the baseband gain word,
  with per-seed true offsets, loop gain (also negative) and noise;
  the power reading has a per-seed floor and spread; the correlation
  words follow the `IQC` correction fields, with noise; so searches
  converge, fail to converge or oscillate depending on the seed;
- optionally a busy strobe (`TRX` bit 31) and a late done bit (`EST`
  bit 31) for one to three polls, at random.

**Whole initialisation.** `register_chipv7_phy` with the estimator
model and seeds below; both calls of the driver were captured and
replayed (280 captures):

| Run | Seeds | Captures | Result |
|-----|-------|---------:|--------|
| full, plain model | 0..9 | 20 | identical |
| full, rand | 0..9 | 20 | identical |
| full, radio | 10..29, 212..223 | 64 | identical |
| full, rand, real I2C accessors | 30..39 | 20 | identical |
| full, radio, real I2C accessors, busy strobe and late done bit | 40..49 | 20 | identical |
| full, radio, never-written registers reading 0 | 50..55 | 12 | identical |
| full, rand, real I2C accessors, `volatile` (and busy bits for 200..211) | 56..61, 200..211 | 36 | identical |
| full, rand, busy bits | 62..69 | 16 | identical |
| full, plain model without the bus read-back | 70..75 | 12 | identical |
| full, radio, `--stale junk` | 76..81 | 12 | identical |
| full, rand, `--stale zero` | 82..85 | 8 | identical |
| full, radio, stale log on | 100..109 | 20 | identical |
| partial, from the data of the plain full runs, radio | 0..9 | 20 | identical |

A capture of the Bluetooth form is 1012 to 21404 accesses, one of the
Wi-Fi form 7032 to 62164 (1012 and 7032 with the plain model, where
the estimator reads constants, on the seeds where the retune takes
its shortest path).

What those two figures contain, since a count of the driver's own
accesses comes out lower: they are whole captures, with the hooked
I2C accessors (one trace entry per I2C read or write), and they
include the retunes proper (`spec/channel_change.md` 4), which this
file does not specify. On the seeds that give 1012 and 7032 every
retune takes its short path, 35 accesses: two in the Bluetooth form
(70) and fifteen in the Wi-Fi form (525). Without them the Bluetooth
form is **942** accesses and the Wi-Fi form 6507, and that is what a
replay with a retune that makes no access must give. With constant
estimator readings a step of mode 0 or 2 is 74 accesses (it ends in
its first round: the two readings it subtracts are equal) and a step
of mode 1 is 260 (all eight rounds: the constant reading was not
within tolerance), on all six seeds measured. On other seeds the
retune takes a longer path (67 or 286 accesses each) and the same
captures are 1076 or 1514 and 7512 or 10797; with the I2C master
modelled the shortest are 1055 and 7068. Measured again with
`analysis/emu` (`forced,fold`, seeds 0..5), the driver and the
retune timed as spans. In mode none the
driver is not called (3 runs).

**Direct calls.** After a full initialisation (and with "initialised"
set, as during init), single routines were called with random
arguments and state, the estimator model switching between plain,
rand and radio per call, random DC tables (also with halves above
511), a random `S16[76]` and random forced bus words: more than 7000
calls over seeds 1..13, 20..31 and 40..46, about a quarter of them
with the real I2C accessors. Per routine: entry 81, 82, 83 (lengths 0, 1,
0x3ff, 0x800, 0x7fff, 0xffff and 32-bit junk); 2.4; 2.5 (with and
without prints, starting values in and out of range, random baseband
gain words on the bus); 3.1; 3.2 (modes 0, 1, 2, 3, 7; all three flag results in every
mode that can give them); 3.3 (`bt` 0 and 1, every pair of `m0` 0..3
and `m1` 0..5, `n_rf` 0, 1, 2, 5, 9, 12, both lists, the flag array
pre-set on the stack); 3.4 (flag patterns without 1, without 1 and
2, only 1, mixed, values above 2); 3.5 (both forms, flags bit 10 set
and clear, `n_rf` 3, 9, 12, junk in the unused arguments and in the
upper bits of `bt`); 4.7 (`bt` 0 and 1, tones 128, 64 and -128, with
and without prints); entries 8, 10, 11, 74, 85, 86, 87, 88, 89
(entry 85 with shifts 0, 2, 3, 12, 14 and with all-zero words;
entries 74 and 86 at and beyond both limits; entry 89 ending after
2, 3 and 4 passes, by agreement and by the mean of four). After the
set-up errors of the drivers themselves were removed (two retunes in
a row counted as one; "initialised" not set), no call differed.

**Coverage.** Branch directions were recorded in all address ranges
of section 1. Every instruction was executed and every conditional
branch, conditional move, minimum and maximum went both ways, except
the eight of section 8.

**Registers read without having been set** (`--stale-log`, also
through `analysis/emu/trace_orig.py --model forced,fold,i2c --stale
real --stale-log register_chipv7_phy @init @cal full`): one, in ROM
entry 89 (4.6), once per call, value not used. None in the library's
functions of this file. Runs with `--stale junk` and `--stale zero`
gave traces the model reproduced equally.

**ROM revisions.** The bytes of entries 8, 10, 11, 74, 80, 85..89 and
93, literals included, are equal in `esp32_rev0_rom.elf` and
`esp32_rev300_rom.elf`.

**The implementation compared.** `src/cedar_cal_est.c` (entries 81
to 84 and the quietest estimate), `src/cedar_cal_rxdc.c` (3.1 to
3.5) and `src/cedar_cal_rxiq.c` (4.7), written from this file, were
run beside the original with the committed tools. All comparisons
are of every access in order, the final variables, the calibration
data and the model's state; `--stale real`; the model is that of the
initialisation cases (`forced,fold,i2c`), alone ("stock") or with
`--model-add cal` (`dcc,det,pbus,estloop`), without which every
estimate reads the same constants.

| What | How | Result |
|------|-----|--------|
| every calibration ours, no hook, our table: `compare.py --seeds 8 all` (48 cases, among them `init_full`, its four variants, `init_partial`, `init_badsum`, and `rx_gain_rerun`, `rx_gain_rerun_all`, `rx_gain_level`, which rerun the Wi-Fi form after init, the second with the Bluetooth form and 4.7 as well) | stock and `cal`, as host code and as Xtensa code (`--xt`) | 384 of 384 seed runs identical in each of the four; in the calibrating cases no code of the original was entered on our side |
| hybrid, the original's table: our driver with the original's 4.7 behind `cedar_hook_rx_iq_cal` (`--hybrid --ours rxdc`); driver and 4.7 ours, the rest the original's (`--ours rxdc,rxiq`); these with our Bluetooth TX power calibration; everything ours but 4.7; everything ours; nothing ours; everything ours with `--table ours` | 17 cases, 8 seeds, the same two models and two modes | 136 of 136 identical in every one of the 32 |
| single routines, the original at its address against ours as Xtensa code: `analysis/emu/direct.py --seeds 1..24 --calls 90` | random state, arguments and bus words; four models by seed; one call in eight with `ESTP` held high or at 0 | 2160 of 2160 calls identical (7.5 million accesses): entry 81 64, 82 62, 83 134, 2.4 172, entry 84 223, 3.1 65, 3.2 377, 3.4 187, 3.3 183, 3.5 173, 4.7 189 |
| one-line changes to scratch copies of the three files (`CEDAR_SRC`), 47 of them: thresholds, round counts, shifts, table values, masks, the order of two tests | `init_full`, 8 seeds, stock and `cal`; then `direct.py` | shown by the stock model: 18; by `cal`: 39; by one of the two: 40; of the other seven three were shown by direct calls (`QUIET_TRIES` 9 for 10, the accept power 44 for 45, the 9-bit mask of mode 2's baseband force) and four change no access on any path (49 against 50 and `>=` against `>` in the `e0` replacement, see 3.2; `>=` against `>` in the proportional step when the residual equals `thr`, which step 6 then does not apply; `sh2` for `nb` = 2, which is 6 either way) |

What the comparison settled that the steps alone had left open:

- the attenuation of 4.7 reaches 72 (the note there was wrong, the
  steps right): `direct.py --att72` holds `ESTP` above the window
  and records what entry 89 is called with, 48, 48, 48, 72 on both
  sides; in `init_full` with the stock model the fourth word is
  measured at 72 on four of eight seeds (an implementation limited
  to 48 differs there);
- nothing else: no difference between the implementation and these
  steps was found.

One difference appeared and was the emulator's, not the
implementation's. As Xtensa code the Bluetooth TX power calibration
chose another PA code than the original when it started from PA code
0x00. The interpreter went back to the start of a zero-overhead loop
when a taken jump landed on the loop's end address; on the chip only
falling into the end address goes back, and the compiler leaves a
counted loop early by exactly such a jump, with the loop's registers
already reused. The original's own code has one such jump (the same
table search, `spec/tx_power.md` 9), where going round again repeats
the same match, so no trace of the original changed: 30 traces
(full initialisations and channel and power-limit calls) had the
same accesses before and after the correction in
`analysis/emu/xtensa.py`; only instruction counts fell. The `--xt`
runs above were made after the correction.

What these runs do not show: anything about a board (section 9); the
branches of section 8; modes 3 and above of 3.3, which the
implementation leaves out; 4.7 with prints (the prints of ROM code
have no model).

## 8. Branches not reached

None of these can be taken with the values the code itself produces;
they are listed so that nobody looks for them in a trace.

| Where | Branch | Why not |
|-------|--------|---------|
| 2.4 | first estimate neither lower than 100 nor first | the first estimate is always taken; a power figure is at most 87 |
| 3.2 | the flag already non-zero when the rounds run out | it is set to 1 only on the way out |
| 4.6 | lower limits of step 6 acting (two places) | the inputs are already limited by entry 87; the upper limits are met with equality only |
| 4.7 | `att` above 120 (three places) | `att` is 0, 24, 48 or 72 |
| 4.7 | `att + 24` negative | the same |

Reached by direct calls only, never from the init path: every
diagnostic print (2.5, 4.3, 4.6, 4.7); `bt` not 0 in 4.7; modes 3 and
above and an empty mode range in 3.3; `n_rf` other than 9; negative
fields of `S16[76]` in a first calibration (it is 0 or the stored
value); starting DC values outside 0..511.

## 9. Open points

For hardware (two boards exist; none of this was tried):

- **Read-back.** Sections 2.5 and 3.2 take `nb`, `f` and `g` from the
  parallel bus read-back. If the chip returns what was forced, the
  values are those of the meaning notes; if a read-back register
  shows something else in forced mode, tolerances, shifts and the
  limit of 5 steps differ. A hybrid A/B run decides it: our
  implementation must read the bus, not assume.
- **Convergence.** Whether the steps converge in a few rounds on a
  board, how often flags 0 and 2 occur, and how far the stored DC
  words move between two calibrations of the same board. The compare
  of `spec/cal_data.md` 5 does not look at `RFDC` or `BBDC`, so a
  board test has to dump the tables (0x3ffb0120, 0x3ffb0218) or
  compare the gain memory. Expect the original against ours to agree
  within the noise of the original against itself, not bit for bit:
  the estimator readings are noise.
- **RX IQ words** are compared (two sub-fields each, more than 4
  apart counts). Their repeatability on a board is the first thing to
  measure before our 4.7 replaces the original's.
- **Unbounded waits.** Entry 81 waits for `EST` bit 31 without limit,
  entry 46 for `TRX` bit 31. If the RX sample clock is off the
  estimator may never finish; the driver enables the clock first, and
  an implementation must keep that order.
- **Bluetooth capacitor bytes.** The Bluetooth form rewrites I2C
  0x64/0/4 and 0x64/0/7 with the lowered codes and does not put the
  old values back. Whether the retune to channel 14 that follows
  restores them depends on the path the retune takes
  (`spec/channel_change.md` 4: the hardware sequencer path writes
  them from the frequency memory, **Likely**). If it does not, a
  second Bluetooth calibration would lower them again. To be checked
  by reading the two registers before and after on a board, or by
  specifying the retune path for this call.
- **Settling.** 10 us after forcing DC words, none after switching
  the tone on before entry 81 (4.7 step 5.4.3), 1 us around the start
  bit. Whether shorter or longer times change the results is a board
  question (the RC work found no settling trend for its own
  measurement).
- **Signal on air.** The 35/44/45/47 dB gates only make sense with
  an antenna connected and traffic present; the emulator cannot say
  what a busy channel does to the result. A board test in a busy and
  in a quiet environment should give the same DC words.

For the specifications:

- `ESTM[27:26]`, `EST[20:19]`, `IQC` bits 27 and 28, I2C 0x67/1/15
  [2:0] and 0x64/0/4 bit 7 have guessed meanings only.
- Which of `ESTI`/`ESTQ` and of bus 2/bus 3 is the in-phase arm is not
  known; nothing here depends on it.
- The sample rate of the estimator (how long 2049, 4001, 1024 and
  16385 samples take) is not known; the emulator's done bit is
  immediate.
- The routine at 0x400d55ac, which also calls entries 81 and 82, and
  the exported function at 0x400d2820 (clears flags bits 5, 9, 17 and
  reruns the RX gain driver, `spec/init_overview.md` 10) are outside
  this file. The second would rerun the Wi-Fi form of 3.5 after init,
  with "initialised" 0: the I2C accesses of entry 10 then pause the
  channel sequencer (`spec/init_defaults.md` 2.1). Flags bit 10 is
  set by then, so 4.7 does not run in that case.
- The emulator model of the estimator used here was scratch work.
  `analysis/emu/machine.py` now has it as model options for
  comparing an implementation of this file: `pbus` (bus read-back),
  `est` (the "rand" model) and `estloop` (the "radio" model), all
  in `compare.py --model-add cal`. Without them every seed takes
  the same few paths. The busy strobe and the late done bit are not
  among the options.

## 10. Corrections to other specifications

**Applied** to the files named, except the last item,
which corrects a note and no file; the list is kept as the record of
what changed. The references from this file to
`spec/cal_tx_dc_iq.md` for entries 10 and 74 (sections 1.2 and 1.3
there) were checked again against its final text.

- `spec/init_overview.md`, unit 12: entry 84 is listed with the RX DC
  calibration, but the RX DC sweep does not call it; it uses its own
  step routine (3.2). Entry 84 belongs to unit 13 (its only caller on
  the init path is the RX IQ calibration). The unit 12 ROM list
  should also name entry 38 (the I2C read of the Bluetooth capacitor
  byte). "Retunes: channel 14 three times, then 1..14" is right: once
  at the start and once at the end of the Bluetooth sweep, once at
  the start of the Wi-Fi sweep.
- `spec/init_overview.md`, unit 13: the tone is entry 17 and 19 as
  listed; entry 93 is not called by the RX IQ calibration itself (it
  is reached through entry 83 inside entry 84). The procedure also
  writes `IQC` bits 12, 27, 28 and, through entry 74, the TX IQ
  fields, and reads `S16[76]`.
- `spec/hybrid_link.md` (d), RX DC row: the routine also writes
  `S[81]` (14, by its retunes; the value was 14 already after step
  B6 in the runs made, so no change was seen), and the Wi-Fi run
  reads `S16[76]`.
- `spec/state.md`, "RX DC tables": entries 0..8 are the Bluetooth RF
  gain set (**Known** now, not Likely); the Wi-Fi RF gain entries
  written at init are 9..17 (`n_rf` 9), 18 and 19 stay 0; with
  `n_rf` 12 the twelfth would land on index 20, which is channel 1's
  word. The high half of a DC word is the bus 2 value and the low
  half the bus 3 value (**Known**).
- `spec/cal_data.md` 1.1: offset 76 has a reader, section 4.7 step 4
  (it is **Known**, not Guess, that it is an IQ word in the TX
  format; `spec/cal_tx_dc_iq.md` names its writer).
- `spec/init_baseband.md` 6.2, meaning of `IQC` bits 27 and 28: see
  section 0 here (27 is cleared for the DC calibration and set for
  the IQ calibration; 28 is cleared for the IQ calibration and set
  after it).
- `spec/rom_table.md`, descriptions of entries 85 to 89: 85 computes
  the gain and phase mismatch from four correlation registers; 86
  loads one RX correction field of `IQC`, limited to 15 or 31; 87
  does two measure-and-correct rounds; 88 wraps 87 in tone on and
  off; 89 repeats 88 until two consecutive results agree (at most
  four times) and packs the 11-bit word. All **Known** (ROM).
- The note handed to this analysis, that entry 89 "compares against
  the previous loop index rather than the previous sample on its
  later passes", is not what the code does: see 4.6. The register in
  question holds the pass index only between the call of entry 88
  and the reload; at the comparison it holds the previous
  measurement's gain. The part about the first pass (a register read
  before anything set it, value unused) is right.
