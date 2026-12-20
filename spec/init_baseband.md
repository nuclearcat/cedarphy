# Initialisation: baseband half, RX gain tables, register init

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py` (first byte..last byte). ROM addresses are in
`esp32_rev0_rom.elf`; the three ROM functions specified here have
the same code in `esp32_rev300_rom.elf`. Conventions and register
labels as in `spec/channel_change.md`, `spec/tx_power.md` and
`spec/state.md`; the map this file fills in is
`spec/init_overview.md` (steps B1..B16, units 5, 6, 9, 10, 11).

Status: step-exact for what runs when initialising from valid stored
calibration data in `cal_mode` none (milestone M3). Units 5 and 11 are
specified in full. Of units 6, 9 and 10 only the parts that run on that
path are specified; their calibration parts (M4) are named and left
out. Checked against emulator traces of the original (section 10).

## Contents

0. Notation and the flags word
1. The baseband half (steps B1..B16 in order, with every gate)
2. RC filter codes: apply (step B2) and the code formulas
3. Saved analogue gain pair (step B6)
4. Bluetooth TX gain table and attenuation (step B10)
5. Temperature sensor set-up (step B11)
6. RX gain: tune, table generation, gain memory, registers (step B12)
7. Baseband, AGC and MAC-side register init (step B14)
8. ROM functions used
9. State
10. Checks made
11. Open points

## 0. Notation and the flags word

- `REG[m:l] <- v` or "bit n <- v" is **one read-modify-write**: one
  read of the whole register through `esp_dport_access_reg_read`,
  then one plain 32-bit store of the value read with the field
  replaced. Two fields of one register written in two steps are two
  read-modify-writes, never merged.
- `REG <- v` with the words "whole word" is a plain 32-bit store
  with **no read**.
- "Plain load" is a read that does not go through
  `esp_dport_access_reg_read`. On these paths only ROM entry 30
  (section 8.3) makes plain loads.
- I2C accesses are block/host/register. "I2C write" is one call of
  ROM-table entry 40 (`rom_i2c_writeReg`: block, host, register,
  data); "I2C field write" is one call of entry 42
  (`rom_i2c_writeReg_Mask`: block, host, register, msb, lsb,
  value), which reads the register and writes it back.
- `sb[n]` is the byte at offset n of the saved block (0x3ffb0058 +
  n); `sb16[n]` the little-endian uint16_t there.
- **The flags word** is the uint32_t at saved block offset 0
  (0x3ffb0058), bits as in `spec/init_overview.md` section 2. "Bit n
  set skips X" always means: load the word, test that one bit, and if
  it is 1 do not run X. A step that runs ends with: load the word
  again, OR the bit in, store. No other bit is touched.
- "G" is the condition "re-entry flag (0x3ffb0042) is 0, or
  initialised flag (0x3ffb0044) is 0". The re-entry flag is loaded
  first; the initialised flag is loaded only if the re-entry flag is
  non-zero.

When the baseband half runs in `cal_mode` none with valid data, the
flags word is the stored word with bits 5, 9, 13 and 16 cleared and
bit 3 set by the reload (`spec/init_overview.md` section 1 phase 6),
then bit 13 set by step A7: for a stored 0x00dfff38 it is 0x00defd18
on entry to step B1.

## 1. The baseband half

Observed at 0x400d2b40..0x400d2c17. No arguments, no result. Called
once from `register_chipv7_phy` (phase 7), after the RF half.

| Step | What | Runs when | Short path (valid data, mode none) |
|-----:|------|-----------|------------------------------------|
| B1 | ROM-table entry 12 (replaced; unit 2), no arguments; then flags bit 16 <- 1 | flags bit 16 clear | bit 16 was cleared at boot: runs |
| B2 | RC filter procedure (section 2) | always | measurement skipped by flags bit 23; apply part runs |
| B3 | ROM-table entry 69 (`rom_txdc_cal_init`; unit 7) with four arguments: (address of the TX DC table `sb + 12`, current PA code, current baseband gain: the two uint16_t at 0x3ffb0008 and 0x3ffb000a, and 0); then flags bit 19 <- 1 | flags bit 19 clear | skipped, nothing done |
| B4 | TX capacitor tuning (0x400d7dd4; unit 8), no arguments | always called; returns at once when flags bit 18 is set | nothing done |
| B5 | supply and temperature reference (0x400d8ce0; unit 9), argument 0 | always called; returns at once when flags bit 22 is set | nothing done |
| B6 | TX power calibration driver (0x400d86f4; unit 9), argument 1 | always called | flags bit 20 set: section 3 only |
| B7 | TX IQ calibration (0x400d2870; unit 7), no arguments | always called; returns at once when flags bit 14 is set | nothing done |
| B8 | analogue TX gain memory (`spec/tx_power.md` 8) with (current PA code, current baseband gain), loaded from 0x3ffb0008 and 0x3ffb000a at this point | G | runs |
| B9 | per-rate slot selection registers (`spec/tx_power.md` 6) with argument 0, which selects the "fixed" form: eight plain writes | G | runs |
| B10 | Bluetooth TX procedure (section 4) | G | gain table and attenuation only |
| B11 | temperature sensor set-up (section 5) | always | runs |
| B12 | RX gain procedure (section 6) with (2437, 3) | always | tune, tables, gain memory, registers |
| B13 | analogue gain words (0x400d29d4; unit 2), no arguments | always | runs |
| B14a | TX/RX force (0x40083eb0; unit 2) with argument 0 | always | runs |
| B14b | register init (section 7), no arguments | always | runs |
| B15 | `sb[78]` (int16_t, RX noise floor) <- -384, then `sb[178]` (int16_t, smoothed noise estimate) <- -384 | always | runs |
| B16 | channel change with MAC protection (0x400db11c; unit 14) with (11, 0) | always | runs |

Exactly, in order:

1. Load the flags word. If bit 16 is clear: call entry 12; load the
   flags word again, OR 0x10000, store.
2. Call section 2.
3. Load the flags word. If bit 19 is clear: call entry 69 as in the
   table; load the flags word again, OR 0x80000, store. The fourth
   argument of entry 69 (`bool` in `spec/rom_table.md`) is the value
   `flags & 0x80000` that has just been tested, so it is always 0 at
   this call. (Read in the ROM, 0x40004e10..0x40004e91: a fourth
   argument that is not zero makes entry 69 read parallel bus word
   (1, 1) through entry 47 and force it back with bit 1 set through
   entry 46 before its five passes; with 0 that is skipped.)
4. Call B4, B5 (argument 0), B6 (argument 1), B7.
5. If G: B8, B9 (argument 0), B10.
6. B11; B12 with (2437, 3); B13; B14a with 0; B14b.
7. The two stores of B15 (16-bit each, value 0xfe80).
8. B16 with (11, 0).

The gates of B4, B5, B7 and the calibration parts of B6 and B10 sit
inside the called procedures, at their very start: each loads the
flags word and tests its own bit (18, 22, 14, 20; 12, 11, 15) before
anything else. With the bit set B4, B5 and B7 touch neither hardware
nor state.

With argument 0 the TX/RX force procedure of step B14a makes three
read-modify-writes of 0x3ff460a0 and nothing else: `[11:10] <- 0`,
`[9:8] <- 0`, `[13:12] <- 0`. (Stated here because the trace of
B14 starts with them; the procedure belongs to unit 2,
`spec/init_defaults.md`.)

**Meaning (not normative).**

- The order and the reasons for it are discussed in
  `spec/init_overview.md` section 3 (**Likely**).
- B14a releases the transmitter and receiver "force off" bits that
  the reset of the RF digital part set at the start of init, so the
  register init of B14b is the first thing that happens with the
  radio released (**Likely**; `spec/glossary.md` on 0x3ff460a0).
- B15: -384 is -96 dBm in 0.25 dBm (**Known** arithmetic). It is the
  value the first channel change (B16) hands to the noise floor
  setter (`spec/channel_change.md` 7.1), i.e. the noise floor the
  receiver starts with (**Known** from the flow).
- B16 tunes to channel 11 with bandwidth configuration 0. **Guess**:
  an arbitrary but valid channel, so that every per-channel register
  has been written once before the caller picks its own.

## 2. RC filter codes

Observed at 0x400d7908..0x400d7ba1. No arguments, no result.

1. Load the flags word. If bit 23 (0x800000) is clear: run the
   measurement (M4, below) and set bit 23. If it is set, nothing of
   the measurement runs.
2. Analogue filter for 20 MHz (`spec/bandwidth.md` 3; the procedure at
   0x40083f70 is called with argument 0): six I2C writes to block
   0x67, host 1, from `F[0..3]` = `sb[84..87]`.
3. Four I2C writes to block 0x67, host 1, in this order, each value
   truncated to 8 bits:

   | # | Register | Data |
   |---|----------|------|
   | 1 | 7 | `sb[88] - 2` |
   | 2 | 8 | `sb[88]` |
   | 3 | 5 | `sb[89] - 2` |
   | 4 | 6 | `sb[89]` |

   `sb[88]` and `sb[89]` are loaded again for each write.

Steps 2 and 3 are the "apply part": ten I2C writes, no read, no
delay. They run on every call.

### The measurement (M4) and the code formulas

The I2C sequence that produces the raw code is not specified here
(unit 6). It ends with one call of ROM-table entry 41
(`rom_i2c_readReg_Mask`) for block 0x6a, host 2, register 5, bits
5..0; the result `r` (0..63) is stored in `sb[80]`. The codes are
then computed as follows. This confirms `spec/narrowband.md` 2.1 and
adds the widths.

- `X = (r + 56) mod 256` (8 bits).
- All products and quotients are unsigned 32-bit; `/` truncates.
  `P20` is the byte at 0x3ffb002d (initially 95), `P40` the byte at
  0x3ffb002c (initially 195).

  | Code | Value before clamping `v` | Lower limit | Stored in |
  |------|------------------------|------------:|-----------|
  | `F[0]` | `(X * 750 / P20 - 57) / 10` | 2 | `sb[84]` |
  | `F[1]` | `(X * 750 / 95 - 57) / 10` | 14 | `sb[85]` |
  | `F[2]` | `(X * 620 / P40 - 57) / 10` | 2 | `sb[86]` |
  | `F[3]` | `(X * 620 / 195 - 57) / 10` | 14 | `sb[87]` |
  | Bluetooth | `(X * 400 / 30 - 57) / 10` | 2 | `sb[88]` and `sb[89]` (the same value) |

- The subtraction of 57 wraps as an unsigned 32-bit value and the
  division by 10 is unsigned. Clamping then takes the low 16 bits of
  `v` as a signed value `s`: the code is 127 if `s > 127`, the
  lower limit if `s` is below it, otherwise the low 8 bits of `v`.
  (With the initial `P20` and `P40` nothing wraps: the smallest
  intermediate value is 121.)
- Store order: `sb[84]`, `sb[86]`, `sb[85]`, `sb[87]`, `sb[88]`; then
  the flags word is loaded; then `sb[89]`; then the flags word is
  stored with bit 23 set. All of these are RAM accesses with no
  hardware access in between, so no trace shows the order
  (`spec/cal_synth_rc.md` 4.1 gives the measurement step by step).
- A `P20` or `P40` of 0 is a division by zero in the original
  (processor exception). Outside the value range.

Check values (original run in the emulator): `r` = 0 gives 38, 38,
12, 14, 68, 68; `r` = 22 gives 55, 55, 19, 19, 98, 98; `r` = 56
gives 82, 82, 29, 29, 127, 127; with `P20` = 40 and `P40` = 30,
`r` = 13 gives 123, 48, 127, 16, 86, 86.

**Meaning (not normative).**

- What the codes are and what the constants probably mean:
  `spec/bandwidth.md` 3 and `spec/narrowband.md` 2 (**Likely**).
- Step 3 loads the Bluetooth channel filter: registers 7 and 8 are
  one code pair, 5 and 6 another, each written as "code - 2, code",
  the same staggering as the 20 MHz transmit pair of registers 3 and
  4 (**Known** arithmetic; **Guess** that 7, 8 are the transmit and
  5, 6 the receive side or the reverse). Both pairs get the same
  code, because `sb[88]` and `sb[89]` are computed identically; two
  bytes exist so that they could differ (**Guess**).
- The apply part runs on every boot because block 0x67 loses its
  registers with power, while the codes are kept in the saved block
  (**Likely**). The internal I2C defaults of unit 2 have already
  written registers 5..8 once from the same two bytes
  (0x40084080..0x40084115, **Known**); the second write here is
  redundant when no measurement ran.

## 3. Saved analogue gain pair

Step B6, observed at 0x400d86f4..0x400d8797; this section covers the
path taken when flags bit 20 is set (0x400d8784..0x400d8797). The
argument (1 at init) is not used on this path.

1. Load the flags word. If bit 20 (0x100000) is clear, the TX power
   calibration runs (M4, unit 9, not specified here).
2. Otherwise: current PA code (uint16_t at 0x3ffb0008) <- `sb16[188]`;
   current baseband gain (uint16_t at 0x3ffb000a) <- `sb16[190]`.

No hardware access.

**Meaning (not normative).** The calibration chose an analogue
operating point (PA code and baseband gain) and stored it; with
stored data it is simply taken over, so that step B8 writes the TX
gain memory for the calibrated pair instead of the built-in default
(0x5f, 0x120) (**Known** from the flow). Section 7.1 copies the same
pair again; that copy matters on wake, when this step does not run.

## 4. Bluetooth TX gain table and attenuation

Step B10. Driver observed at 0x400d1954..0x400d1986; the apply part at
0x40080818..0x4008083d (file-local in the original), with its three
sub-procedures at 0x40080780..0x4008080a, 0x400802e0..0x400803d9 and
0x40080280..0x400802c7.

### 4.1 Driver

1. Load the flags word. If bit 12 is clear: Bluetooth TX DC
   calibration (M4, unit 10), then load the flags word again.
2. If bit 11 of the word just loaded is clear: Bluetooth TX IQ
   calibration (M4).
3. Call the Bluetooth TX power calibration (0x400d87e0, M4). It loads
   the flags word and returns at once, with nothing done, when bit 15
   (0x8000) is set.
4. If the byte at 0x3ffb0038 ("Bluetooth gain forced") is zero: the
   apply part, 4.2. Otherwise nothing.

### 4.2 Apply part

1. Slot table, 4.3.
2. TX/RX force off, enter (`spec/tx_power.md` 7).
3. Gain memory entries, 4.4, with both arguments 255.
4. Attenuation registers, 4.5, on `sb[129..136]`.
5. TX/RX force off, leave.

79 accesses: 6, 1 + 8 x 8, 2, 6.

### 4.3 Slot table

Inputs: `sb[138]` (uint8_t, Bluetooth TX attenuation from the power
calibration), the int8_t at 0x3ffb029e (Bluetooth attenuation offset,
initially 0), the uint16_t at 0x3ffb0004 (Bluetooth PA code, initially
0x7a; on a boot that calibrates, the Bluetooth TX power calibration
may have changed it just before, `spec/cal_bt_tx.md` 2.1 step 4.6),
`sb16[144]`.

1. `t = sb[138] + offset` as an int (offset sign-extended);
   `a = t mod 256`.
2. For `k` = 0..7:
   1. `x = -76 - t + 12 * k`, reduced to 16 bits and taken as
      int16_t.
   2. Analogue gain selection (`spec/tx_power.md` 9) in Bluetooth
      mode (mode argument 1) with requested gain `x`, current PA code
      = the Bluetooth PA code, and a baseband gain variable preset to
      `sb16[144]` (not changed in this mode, not used afterwards).
      Results: `x'` and a PA code `p`. The Bluetooth PA code
      variable itself is not changed (a copy is passed, made anew for
      every `k`).
   3. `sb[120 + k] <- p mod 256`.
   4. `d = (a + (x' mod 256) - (160 + 12 * k)) mod 256`, taken as
      int8_t. `sb[129 + k] <-` 0 if `d < 0`, 64 if `d > 64`, else
      `d`.

No hardware access. `sb[128]` is not written.

### 4.4 Gain memory entries

Inputs: `pa_arg`, `bb_arg` (uint8_t each; 255 means "from the saved
block").

1. One read of 0x3ff46000 through `esp_dport_access_reg_read`;
   `base` = bits [25:18] of the value. No write.
2. `g = sb16[144]`. If `bb_arg` is 255: `lo = g & 0x3f`,
   `hi = (g >> 6) & 0xff`. Otherwise `lo = bb_arg & 0x3f`,
   `hi = bb_arg >> 6`.
3. Row select from `g` (always from the saved block): `g` = 0 gives
   row 0; `g` = 0x30 gives row 2; anything else gives row 1.
4. `e = sb16[146 + 2 * row]` (Bluetooth TX IQ word);
   `w[i] = sb16[152 + 8 * row + 2 * i]` for i = 0..3 (Bluetooth TX
   DC words).
5. `A = w[0] << 12 | w[1] << 3 | w[2] >> 6 | e << 21`
6. `B0 = w[3] << 17 | w[2] << 26 | hi | lo << 3`
7. For `k` = 0..7: `p = sb[120 + k]` if `pa_arg` is 255, else
   `pa_arg`; write one gain memory entry (ROM-table entry 13,
   replaced; `spec/tx_power.md` 8) with
   `(A, B0 | p << 10, (base + 8 + k) mod 256)`.

All values 32-bit, overlapping bits OR together, as in
`spec/tx_power.md` 8. Only the call with (255, 255) is on the init
path and was checked against traces.

### 4.5 Attenuation registers

Input: address of eight bytes `v[0..7]` (here `sb[129..136]`).

1. `n[k] = (-v[k]) mod 256` for k = 0..7.
2. If the byte at 0x3ffb0038 is zero (it is loaded again here):
   0x3ff4600c <- `n[0] | n[1] << 8 | n[2] << 16 | n[3] << 24`, whole
   word; then 0x3ff46010 <- the same of `n[4..7]`, whole word.

**Meaning (not normative).**

- The Bluetooth transmitter uses the same analogue blocks as Wi-Fi,
  with its own eight gain memory entries directly after the eight
  Wi-Fi ones: `base` is the field step B8 has just set to 110
  (`spec/tx_power.md` 8), so the entries are 118..125 (**Known**
  arithmetic, **Likely** reading). Reading the field back instead of
  using the constant is as observed.
- Entry format: the same packing as a Wi-Fi TX entry, with the
  Bluetooth DC and IQ results in place of the Wi-Fi ones (**Known**
  from the formulas).
- Eight slots 12 units apart: with 0.25 dB units, a ladder of eight
  Bluetooth power levels 3 dB apart (**Likely**; the units are those
  of the PA gain table of `spec/tx_power.md` 9).
- `x = -76 - t + 12k` is the analogue gain wanted for level `k`,
  relative to the Bluetooth PA code 0x7a: -19 dB at the bottom, less
  the calibrated attenuation (**Likely**). Because
  `-76 - 160 = -236 = 20 (mod 256)`, step 2.4 is
  `d = 20 + (x' - x)`: 5 dB of digital attenuation plus whatever
  the chosen PA code has in excess of the request, limited to 16 dB
  (**Known** arithmetic). The same "5 dB of digital margin" appears
  in the Wi-Fi procedure (`spec/tx_power.md` 7).
- 0x3ff4600c and 0x3ff46010 are **Likely** the Bluetooth
  counterparts of the Wi-Fi digital gain registers 0x3ff46004 and
  0x3ff46008: one signed byte per level in 0.25 dB, here always 0 or
  negative.
- "Bluetooth gain forced" (0x3ffb0038) is **Guess** a test facility
  that freezes these settings; no code on the init path sets it.
- Row select: baseband gain codes 0, 0x30 and "other" pick one of
  the three calibrated Bluetooth settings (**Likely**; the
  calibration of unit 10 fills three rows).

## 5. Temperature sensor set-up

Step B11, observed at 0x400da3d0..0x400da42c. No arguments, no result,
no state. Four read-modify-writes of `SENS_SAR_TSENS_CTRL_REG`
(0x3ff4884c):

1. `[23:16] <- 2`
2. bit 25 <- 1
3. bit 24 <- 0
4. bit 24 <- 1

**Meaning (not normative).** Field names from `soc/sens_reg.h`
(**Known**): [23:16] is `SENS_TSENS_CLK_DIV` (reset value 6), bit 25
`SENS_TSENS_POWER_UP_FORCE` ("power up controlled by software"), bit
24 `SENS_TSENS_POWER_UP`. So: clock divider 2, software control, and
a low-to-high edge on power-up that starts the sensor (**Likely**).
The reading itself is taken later by the procedure of
`spec/tx_tracking.md` 6, which pulses the same power-up bit; this
set-up gives it the divider and the software-control bit it relies on
(**Likely**). A second caller exists outside the init path (an
exported function at 0x400da438..0x400da44b, which stores the low
byte of its argument at 0x3ffb02a4 and then calls this procedure).

## 6. RX gain: tune, table generation, gain memory, registers

Step B12. Driver observed at 0x400d25e0..0x400d280c; table generation
at 0x400d0714..0x400d0872; gain memory writer at
0x400d1100..0x400d12d2 (the procedure of `spec/rx_gain.md`; section 6.4
below is its complete form and replaces the sketch under "General
form" there).

### 6.1 Constant tables

| Name | Content | Address in the reference ELF |
|------|---------|------------------------------|
| `K[0..4]` | uint16_t: 0, 1, 5, 13, 29 | 0x3f400064 (read-only data) |
| `WIFI_RF[0..11]` | bytes: 0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x48, 0x50, 0x54, 0x58, 0x5c | 0x3ffb0020 (initialised data, file-local) |
| `BT_RF[0..8]` | bytes: 0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x50, 0x54 | 0x3ffb0014 (initialised data, file-local) |
| `WIFI_STEP[0..11]` | int8_t: 5, 9, 6, 5, 3, 6, 5, 4, 6, 4, 5, 0 | 0x3f400088 (read-only data) |
| `BT_STEP[0..11]` | int8_t: 5, 9, 6, 5, 3, 6, 9, 12, 0, 0, 0, 0 | 0x3f400094 (read-only data) |

Only the driver refers to the two RF lists, and it only passes them
on as inputs. The driver copies the
two step tables to its stack on every call and uses the copies.

### 6.2 Driver

Inputs: `freq` (uint16_t, MHz; 2437 at init), `k` (uint8_t; 3 at init).
No result.

1. `n_rf = (12 - k) mod 256`.
2. `n_bb` (byte at 0x3ffb0012) <- 22 if `k < 3`, else 28.
3. RF gain setting for the top entries (byte at 0x3ffb001d) <-
   `WIFI_RF[n_rf - 1]`.
4. Load the flags word. If bit 9 (0x200) is clear:
   1. ROM-table entry 63 (section 8.1) with (crystal select = board
      parameter block offset 1, the byte at 0x3ffb01a9; `freq`; 0).
   2. Bluetooth codes `CB[]` and result `mb` <- table generation (6.3)
      with `lpf_max` = 28, `RF` = `BT_RF`, `STEP` = `BT_STEP`,
      `n_rf` = 9, `max_bb` = 6. `sb[177] <- mb`.
   3. Wi-Fi codes `CW[]` and result `mw` <- table generation with
      `lpf_max` = `n_bb` (loaded again from 0x3ffb0012), `RF` =
      `WIFI_RF`, `STEP` = `WIFI_STEP`, `n_rf` = the `n_rf` of step 1,
      `max_bb` = 0. `sb[176] <- mw`.
   4. Flags bit 9 <- 1.
5. If flags bit 8 (0x100) is clear: Bluetooth RX DC calibration (M4,
   unit 12, 0x400d1330) with (1, address of the saved block, `BT_RF`,
   `(sb[177] + 1) mod 256`, `CB`, 9); flags bit 8 <- 1.
6. If flags bit 17 (0x20000) is clear: Wi-Fi RX DC and IQ calibration
   (M4, the same procedure) with (0, address of the saved block,
   `WIFI_RF`, `(sb[176] + 1) mod 256`, `CW`, `n_rf`); flags bit 17 <- 1.
7. If flags bit 5 (0x20) is clear:
   1. Gain memory writer (6.4) with `bt` = 1, `upd` = 0, `RF` =
      `BT_RF`, `RFDC` = the RF DC words from index 0 (0x3ffb0120),
      `BBDC` = the baseband DC words (0x3ffb0218), `CHDC` = the RF DC
      words from index 20 (0x3ffb0170), `n_total` =
      `(sb[177] + 1) mod 256`, codes `CB`.
   2. The same with `bt` = 0, `upd` = 0, `RF` = `WIFI_RF`, `RFDC` =
      the RF DC words from index 9 (0x3ffb0144), the same `BBDC` and
      `CHDC`, `n_total` = `(sb[176] + 1) mod 256`, codes `CW`.
   3. Flags bit 5 <- 1.
8. Registers:
   1. 0x3ff5c02c `[14:8] <- sb[176] & 0x7f`
   2. 0x3ff5c0a4 `[21:15] <- sb[177] & 0x7f`
   3. 0x3ff450dc bit 11 <- 1
   4. 0x3ff450dc bit 12 <- 1
   5. 0x3ff450dc bit 27 <- 1
   6. 0x3ff450dc bit 28 <- 1

Each flag test in steps 5 to 7 uses the word as it is at that moment
(after the updates of the earlier steps).

At init bits 9 and 5 have been cleared in phase 6 and bits 8 and 17
are set, so steps 4, 7 and 8 run and steps 5 and 6 do not. With
`k` = 3: `n_rf` = 9, `n_bb` = 28, RF gain setting 0x50, `mb` = 78,
`mw` = 72; 152 gain memory entries.

Oddities, reproduced as observed:

- `CB` and `CW` live on the driver's stack (two arrays of 40 and 45
  uint32_t, two codes per word; the 79 Bluetooth codes fill all but
  one half-word of the first) and exist only when step 4 ran in the
  same call. A call with bit 9 set and bit 5, 8 or 17 clear would use
  uninitialised memory. No caller produces that combination: phase 6
  clears 9 and 5 together, and the only other caller (an exported
  function at 0x400d2820..0x400d283d, not on the init path, which
  clears flags bits 5, 9 and 17 and then calls this driver with
  (2437, its argument)) clears 9 as well.
- The synthesiser is retuned (step 4.1) also when no calibration
  follows.
- `k` above 11 indexes before `WIFI_RF`. Value range: 0..11.

**Meaning (not normative).**

- `k` is **Likely** "how many of the highest Wi-Fi RF gain settings
  to leave out": with 3 the list stops at 0x50 and the settings 0x54,
  0x58, 0x5c are never used. To make up for the lost RF gain the
  baseband range is extended from 22 to 28 (`n_bb`). **Guess**: the
  top RF settings were dropped on this chip for linearity or
  stability, at the cost of some noise figure.
- 2437 MHz is channel 6, the middle of the band, the natural place
  for calibrations that are done once (**Likely**).
- 0x3ff5c02c `[14:8]` and 0x3ff5c0a4 `[21:15]`: the highest table
  index the AGC may use, for Wi-Fi and for Bluetooth (**Likely**; the
  values are exactly the last indexes written).
- 0x3ff450dc bits 11, 12, 27, 28: bits 11 and 12 belong to the TX
  I/Q correction and bits 27 and 28 to the RX I/Q correction. Bit 12
  (**Likely**) lets the hardware take the TX IQ correction from the
  gain memory entry in use instead of from the register fields: the
  TX IQ calibration clears it around its search and sets it again;
  bit 11 (**Guess**) enables that correction as such
  (`spec/cal_tx_dc_iq.md` 0). Bit 28 (**Likely**) is the same
  switch for the RX IQ correction: cleared for the RX IQ calibration
  and set after it; bit 27 (**Likely**) enables the RX IQ correction:
  the RX IQ calibration sets it and the RX DC calibration clears it
  for its measurements (`spec/cal_rx.md` 0). Set one at a time as
  observed.

### 6.3 Table generation

Observed at 0x400d0714..0x400d0872. Inputs: `lpf_max` (uint8_t),
`RF[]` (bytes), `STEP[]` (int8_t), `n_rf` (uint8_t), `max_bb`
(uint8_t), and a print flag that both callers pass as 0. Outputs: the
16-bit codes `c[0], c[1], ...` and a uint8_t result.

Working values: `s` = 0 (index into `RF` and `STEP`), `g` = 0
(baseband gain count, 8 bits), `i` = 0 (entry index).

Repeat:

1. If `g == STEP[s]` and `s < n_rf - 1`:
   1. `s <- s + 1`.
   2. While `STEP[s] == 0` and `s < n_rf - 1`: `s <- s + 1`.
   3. `g <- 0` if `s < n_rf - 1`, else `g <- max_bb`.
2. `c[i] = ((K[g div 6] << 3) + (g mod 6) + (RF[s] << 8)) mod 65536`.
3. If `g > lpf_max`: stop; the result is `i`.
4. `g <- (g + 1) mod 256`; `i <- i + 1`. If `i` is now 127: stop; the
   result is 85 (and 127 codes have been produced).

Details:

- The comparisons with `n_rf - 1` are signed (`n_rf` = 0 gives -1).
  `STEP[s]` is compared as a signed 8-bit value with `g` as an
  unsigned one.
- So every RF setting but the last gets the codes `g` = 0 ..
  `STEP[s] - 1`; RF settings whose step is 0 are left out; the last
  RF setting (index `n_rf - 1`) gets `g` = `max_bb` .. `lpf_max + 1`.
  The result is the index of the last code.
- Storage in the original: code `i` is the low half of word `i / 2`
  when `i` is even (the high half is zeroed by the same store) and is
  added into the high half of word `(i - 1) / 2` when `i` is odd. Only
  the sequence of codes matters to what follows.
- The print flag, when non-zero, makes the procedure call
  `phy_printf` once per code and once at the end. Not specified; no
  caller enables it.
- `g` above 29 reads past `K`. Value range: `lpf_max` at most 28,
  `max_bb` at most 29, every used `STEP` at most 30.

Check values for the two calls at init (`k` = 3). The low byte of a
code for `g` = 0..5 is 0x00..0x05, for 6..11 0x08..0x0d, for 12..17
0x28..0x2d, for 18..23 0x68..0x6d, for 24..29 0xe8..0xed.

| Wi-Fi: indexes | RF byte | `g` | | Bluetooth: indexes | RF byte | `g` |
|---------------:|--------:|-----|-|-------------------:|--------:|-----|
| 0..4 | 0x00 | 0..4 | | 0..4 | 0x00 | 0..4 |
| 5..13 | 0x04 | 0..8 | | 5..13 | 0x04 | 0..8 |
| 14..19 | 0x30 | 0..5 | | 14..19 | 0x30 | 0..5 |
| 20..24 | 0x34 | 0..4 | | 20..24 | 0x34 | 0..4 |
| 25..27 | 0x38 | 0..2 | | 25..27 | 0x38 | 0..2 |
| 28..33 | 0x40 | 0..5 | | 28..33 | 0x40 | 0..5 |
| 34..38 | 0x44 | 0..4 | | 34..42 | 0x44 | 0..8 |
| 39..42 | 0x48 | 0..3 | | 43..54 | 0x50 | 0..11 |
| 43..72 | 0x50 | 0..29 | | 55..78 | 0x54 | 6..29 |

**Meaning (not normative).**

- A code is the gain code of `spec/rx_gain.md`: RF setting in the
  high byte, baseband stage code `K` in bits [7:3], fine step in bits
  [2:0] (**Known** arithmetic, **Likely** reading). `g` counts fine
  steps, six per baseband stage.
- `STEP[s]` is the number of table entries spent at RF setting `s`
  before moving to the next one, i.e. **Likely** the gain difference
  to the next RF setting in the unit of one fine step (**Guess**
  1 dB): the baseband gain is walked up until it has covered that
  difference, then the RF gain takes over and the baseband starts
  again at 0. That makes the whole table monotonic in gain with equal
  steps (**Likely**).
- At the last RF setting the baseband runs over its whole range.
  `max_bb` = 6 for Bluetooth: it starts one full baseband stage up
  (**Known** arithmetic), **Guess** because the Bluetooth receive
  path needs a minimum baseband gain there.
- The Wi-Fi table has 73 entries, the top 30 at RF setting 0x50; the
  Bluetooth table has 79 (**Known**, from the rules and from the
  emulator). The per-channel rewrite of `spec/rx_gain.md` covers
  exactly those top 30 (`n_bb + 2`).
- 85 as the "table full" result and the limit of 127 entries:
  **Guess** 127 because the index fields are 7 bits wide; 85 is
  0x55, **Guess** a marker value.
- The same numbers as `WIFI_STEP` (5, 9, 6, 5, 3, 6, 5, 4, 6, 4, 5)
  stand in bytes 2..12 of ESP-IDF's default init data, which this
  library version does not read (`spec/init_data.md`). **Guess**: an
  earlier version took the steps from the init data.

### 6.4 Gain memory writer

Observed at 0x400d1100..0x400d12d2. Inputs: `bt` (8 bits, zero or
non-zero), `upd` (8 bits, zero or non-zero), `RF[]` (bytes), `RFDC[]`,
`BBDC[]`, `CHDC[]` (uint32_t each), `n_total` (uint8_t), codes `c[]`
(as produced by 6.3). State read: `n_bb` (0x3ffb0012), current
channel `sb[81]`, RX IQ words `Q[0..3]` = `sb16[56 + 2 * i]`.

`first = (n_total - n_bb - 2) mod 256`, with `n_bb` loaded once.
`n = first` if `upd`, else 0. `e = 0`, `j = 0` (both 8 bits).

While `n < n_total`:

1. The code:
   - `upd` set:
     `code = (((K[e div 6] & 0xff) * 8 + (e mod 6)) mod 256) | RF[0] << 8`.
   - `upd` clear: `code = c[n]`, and
     `e = (6 * (number of set bits in code[8:3]) + code[2:0]) mod 256`.
2. The RF DC word `w`:
   - if `n < first` or `bt`: if `(code & 0xff00) != RF[j] << 8` then
     `j <- (j + 1) mod 256`; `w = RFDC[j]`;
   - otherwise `w = CHDC[(ch - 1) mod 65536]` with `ch` = `sb[81]`
     taken as int8_t (loaded for every entry).

   `hi = w >> 16`, `lo = w & 0xffff`.
3. The baseband DC and IQ terms:
   - `bt`: `ta = 128`, `tb = 0x200000`, `iq = 0`.
   - otherwise: `b = BBDC[min(e div 6, 3)]`, `bh = b >> 16`,
     `bl = b & 0xffff`; `ta = bh >> 1`; `tb = (bh << 31) + (bl << 13)`;
     `cn` = number of set bits in `code[7:3]`, capped at 3;
     `iq = (Q[cn] & 0x7ff) << 2`.
4. `A = (code << 17) + (hi << 8) + ta`
5. `B = (lo << 22) + tb + iq`
6. Write one gain memory entry (ROM-table entry 13, replaced;
   `spec/tx_power.md` 8) with `(A, B, (n + off) mod 256)`, `off` = 128
   if `bt`, else 0.
7. If `upd`: `e <- (e + 1) mod 256`.
8. `n <- (n + 1) mod 256`.

All sums are 32-bit and wrap. If `n_total` is 0, or `upd` is set and
`first >= n_total`, nothing is written.

Notes:

- With `upd` set, `bt` clear and `RF` pointing at the RF gain setting
  for the top entries, this is the per-channel rewrite of
  `spec/rx_gain.md` (every entry has `n >= first`, so every `w` is the
  channel word).
- Step 2 compares the code's RF byte with the list element at `j` and
  moves on by one when they differ. It does not look at the previous
  code. For the tables of 6.3 with no zero step this is the same as
  "next element when the RF byte changes"; `j` ends at 8 for the
  Bluetooth table (RF DC words 0..8) and at 7 for the Wi-Fi table
  (RF DC words 9..16; the entries at 0x50 use the channel word). If a
  zero step made 6.3 skip an RF setting, `j` would advance on every
  following entry. Reproduce as observed.
- At init the current channel is the one in the restored saved block
  (11 after any completed init, because step B16 and phase 9 record
  11).
- Each gain memory entry is 8 accesses (`spec/tx_power.md` 8): 632
  for the Bluetooth table, 584 for the Wi-Fi table.

**Meaning (not normative).** As in `spec/rx_gain.md`: each entry
carries the gain code, two RF and two baseband DC corrections of 9
bits, and an IQ correction of 11 bits; Bluetooth entries carry the
neutral value 256 in both baseband DC fields and no IQ correction
(**Known** arithmetic, **Likely** reading). RF DC words 9..16 belong
to the Wi-Fi RF settings 0x00..0x48 and words 20..33 to channels
1..14 at the top RF setting, as `spec/state.md` says; words 17..19 are
not read on this path (**Known** from the indexes; **Guess** that
they are spares for the three RF settings left out by `k` = 3).

## 7. Baseband, AGC and MAC-side register init

Step B14b; also step 8 of `phy_wakeup_init` (`spec/init_overview.md`
section 6). Observed at 0x400818a0..0x40081966, with the parts named
below. All of it runs from IRAM. No arguments, no result. 158
accesses, no delay, no I2C.

### 7.1 Sequence

1. Current PA code (uint16_t at 0x3ffb0008) <- `sb16[188]`; current
   baseband gain (uint16_t at 0x3ffb000a) <- `sb16[190]`.
2. TX timing registers, 7.2.
3. Baseband registers, 7.3.
4. AGC registers, 7.4.
5. 0x3ff5d040 (`WDI`) bit 31 <- 1.
6. 0x3ff5d03c (`WDR`) <- 0x401800aa, whole word.
7. Baseband enable pulses, 7.5.
8. Frequency-tracking set-up, 7.6 (called with argument 1, which it
   does not use).
9. ROM-table entry 105 (replaced), 7.7. No arguments.
10. ROM-table entry 30 (ROM), section 8.3. No arguments.
11. 0x3ff5c030 (`AGC_B`) `[17:11] <- 0x34`.
12. 0x3ff5c11c (`ANT`) <- 0x0000e000, whole word.
13. 0x3ff5c120 <- 0x1e101e1c, whole word.
14. 802.11b receiver options A, 7.8.
15. 802.11b receiver options B, 7.9, with argument 1.

**Meaning (not normative).**

- Step 1: see section 3.
- Steps 5, 6: the baseband watchdog (`spec/runtime.md` names the two
  registers `WDI` and `WDR`). 0x401800aa has bit 30 set, the "reset
  enable" of `WDR` (**Likely**); the low bits 0x1800aa are **Guess**
  a time-out and a key. Bit 31 of `WDI` is **Guess** the watchdog
  enable.
- Step 11 writes 52 into a field that step 4 has just set to 52 with
  a whole-word write (0x03c1a4d5 has 0x34 in bits [17:11], **Known**
  arithmetic). **Guess**: an AGC target or settling constant that an
  older version of the whole-word default had differently.
- Step 12: `ANT` is the antenna control register of
  `spec/runtime.md`; 0xe000 clears its bits 1, 3 and 11 (single
  antenna, no diversity, **Likely**) and sets bits 13..15
  (**Guess**).
- Step 13: unknown; four bytes 0x1e, 0x10, 0x1e, 0x1c (30, 16, 30,
  28), **Guess** four thresholds or gain limits.

### 7.2 TX timing registers

Observed at 0x40081040..0x400810eb.

1. 0x3ff5d000 (`BB0`) `[28:11] <- 0x1efd0`
2. 0x3ff46048 `[15:8] <- 0xa4`
3. 0x3ff5c400 `[18:16] <- 0`
4. 0x3ff450d0 bit 30 <- 0
5. 0x3ff450c4 <- 1000000 (0x000f4240), whole word
6. 0x3ff450c8 <- 1000000, whole word
7. 0x3ff4e054 `[7:0] <- 100`
8. TX delay for 20 MHz (`spec/bandwidth.md` 4; the procedure at
   0x40080e18 is called with argument 0).

**Meaning (not normative).**

- Step 1 writes three things at once (**Known** arithmetic):
  `[28:23]` = 30, the TX timing constant that step 8 writes again
  (`spec/bandwidth.md` 4); `[22:17]` = 63 and `[16:11]` = 16,
  **Guess** two more 6-bit timing values of the same family (ramp or
  PA-on lead times in sample ticks).
- Step 2: an unknown front-end constant, 164 (`spec/narrowband.md`
  lists it as unknown too). **Guess**: PA enable lead time, given the
  company it keeps.
- Steps 4 to 6: the TX sample-rate converter is not bypassed and its
  two ratio terms are equal, i.e. ratio 1 (**Likely**,
  `spec/narrowband.md` 1.4). Step 3 clears a field the frequency
  offset procedure also clears; **Guess** a mode of the same
  converter.
- Step 7: 0x3ff4e054 is in the block of the internal I2C masters and
  channel sequencer; **Guess** the delay, in microseconds or clock
  ticks, between a transmit request and the sequencer's TX settings.
- Step 8 reads 0x3ff450d0 after step 4 has cleared its bit 30, so on
  this path it writes 980 to the Bluetooth timing field unless the
  hardware reads the bit back as 1 (**Known** from the order; 980 in
  every emulator run).

### 7.3 Baseband registers

Observed at 0x400813c0..0x400814d6.

1. 0x3ff5cc48 <- 0x170433af, whole word
2. 0x3ff5cce4 bit 22 <- 0
3. 0x3ff5c400: one read-modify-write that clears bits 14, 13 and
   [7:0] and ORs in 0x60a5 (`[14:13] <- 3` and `[7:0] <- 0xa5`
   together)
4. 0x3ff5cd04 <- 0x51510556, whole word
5. 0x3ff5cd08 <- 0x51510556, whole word
6. 0x3ff5cc0c (`BW_B`) <- 0x001241fc, whole word
7. 0x3ff5cc08 <- 0x090b4d20, whole word
8. 0x3ff5ccdc <- 0x0195c83c, whole word
9. 0x3ff5c044 `[24:16] <- 0x1fb`
10. 0x3ff5c024 `[17:9] <- 0x1b4`
11. 0x3ff5c094 <- 0x01b8dd03, whole word
12. 0x3ff5cc04 `[8:2] <- 11`
13. 0x3ff5ccd8 <- 0x00000186, whole word

**Meaning (not normative).**

- Step 1: `[23:0]` = 0x0433af = 275375 is `80 / 2437 * 2^23`, the
  sampling-to-carrier ratio for 2437 MHz, and `[28:24]` = 23 is its
  number of fraction bits (**Known** arithmetic on the reading of
  `spec/glossary.md` and `spec/spur.md` 6). A default for channel 6;
  every channel change rewrites the low 24 bits.
- Step 3: `[14:13]` = 3 is the normal TX digital filter
  (`spec/channel_change.md` 9, **Likely**); 0xa5 is unknown,
  **Guess** two 4-bit TX scaling values (10 and 5).
- Step 6 writes `BW_B` whole, with bit 0 = 0 ("primary is the lower
  half", `spec/bandwidth.md`). On wake the bandwidth configuration is
  applied afterwards and sets the bit again when needed (**Known**
  from `spec/init_overview.md` section 6). The other bits are unknown
  OFDM receiver options (bits 21 and 22 are clear;
  `spec/narrowband.md` section 4 has a guess for them).
- Steps 4, 5, 7, 8, 13: unknown OFDM receiver constants. 0x51510556
  twice: **Guess** the same filter or tracking coefficients for two
  paths (20 MHz halves, or I and Q). 0x186 = 390 is **Guess** a
  time-out in samples or symbols.
- Steps 9, 10: 9-bit two's-complement fields, 0x1fb = -5 and
  0x1b4 = -76 (**Known** arithmetic). **Guess**: thresholds, the
  second one in dBm (-76 dBm is close to the 802.11 minimum
  sensitivity level for the lowest OFDM rates).
- Step 11: a whole-word default that 7.4 writes again and of which
  7.8 rewrites one field with the value it already has.
- Step 12: 11, **Guess** a detection or correlation threshold of the
  OFDM receiver.

### 7.4 AGC registers

Observed at 0x4008119c..0x40081342.

1. 0x3ff5c004 bit 16 <- 0
2. 0x3ff5c0a4 `[13:7] <- 60`
3. 0x3ff5c0a4 `[6:0] <- 60`
4. 0x3ff5c0c4 <- 0x6450403f, whole word
5. 0x3ff5c030 (`AGC_B`) <- 0x03c1a4d5, whole word
6. 0x3ff5c094 <- 0x01b8dd03, whole word
7. 0x3ff5c02c <- 0x324048fe, whole word
8. 0x3ff5c02c bit 23 <- 1
9. 0x3ff5c02c bit 23 <- 0
10. 0x3ff5c018 `[2:0] <- 4`
11. 0x3ff5c018 bit 30 <- 1
12. 0x3ff5c01c (`AGC_A`) `[7:0] <- 191`
13. 0x3ff5c028 `[8:0] <- 0x1ba`
14. 0x3ff5c0f8 `[17:9] <- 0x1ba`
15. 0x3ff5c038 (`AGC_C`) bit 27 <- 0
16. 0x3ff5c088 `[7:0] <- 5`
17. 0x3ff5c104 bit 15 <- 0
18. 0x3ff5c07c (`AGC_E`) `[23:16] <- 0x9c`

Oddity, reproduced as observed: step 7 replaces the whole of
0x3ff5c02c, including the field `[14:8]` that section 6.2 step 8.1
wrote from `sb[176]` a moment earlier, with the constant 0x48 = 72.
That is the same number only because the Wi-Fi table generated with
`k` = 3 ends at index 72. It also replaces the RX gain offset
`[7:0]` with 0xfe; the next channel change writes that field again
(`spec/channel_change.md` 7.2).

**Meaning (not normative).**

- Step 5: `AGC_B` `[5:4]` = 1, "AGC running" (**Likely**,
  `spec/glossary.md`). The rest of the word is unknown AGC timing and
  step-size configuration.
- Steps 7 to 9: 0x324048fe is `[31:24]` = 50, `[14:8]` = 72,
  `[7:0]` = -2 (**Known** arithmetic). With the glossary's reading of
  bit 23 and `[31:24]` as "force the gain table index: enable and
  index", the pulse on bit 23 forces index 50 once and lets go:
  the AGC starts from a mid-table gain (**Likely**).
- Steps 2, 3: two 7-bit fields set to 60, next to the Bluetooth
  maximum index in `[21:15]` (section 6.2). **Guess**: start and
  fallback gain indexes of the Bluetooth AGC.
- Steps 10, 11: 0x3ff5c018 is the noise floor register; `[2:0]` = 4
  and bit 30 are **Guess** the averaging length and an enable of the
  noise estimator that entry 30 then switches to automatic.
- Step 12: 191 = 0xbf = -65 as a signed byte, **Likely** the CCA
  energy threshold in dBm (`spec/glossary.md`).
- Steps 13, 14: 0x1ba = -70 as a 9-bit two's-complement value, the
  same number in two registers; **Guess** a signal-detect threshold
  in dBm for two detectors.
- Step 18: -100 (`spec/glossary.md` on `AGC_E`, **Guess**).
- Steps 1, 15, 17: single option bits switched off; unknown.
  Step 16: 5, unknown small count.
- Step 4: 0x64, 0x50, 0x40, 0x3f = 100, 80, 64, 63: **Guess** a set
  of descending saturation or target levels.

### 7.5 Baseband enable pulses

Observed at 0x400814fc..0x4008157d. Seven read-modify-writes of
0x3ff00024 (`DPORT_WIFI_BB_CFG_REG`):

1. bit 28 <- 1
2. bit 1 <- 0
3. bit 1 <- 1
4. bit 1 <- 0
5. bit 1 <- 1
6. bit 1 <- 0
7. bit 1 <- 1

**Meaning (not normative).** Bit 1 is **Likely** the baseband enable
that `phy_close_rf` clears (`spec/init_overview.md` section 6). It is
left set after three off-on cycles; **Guess** the repeated edges
clock a reset through logic that has no free-running clock yet. Bit
28 is unknown, **Guess** a clock or power option needed before the
enable.

### 7.6 Frequency-tracking set-up

Observed at 0x40082f14..0x40082f49. One argument, not used.

1. 0x3ff5ccb8 `[31:29] <- 1`
2. 0x3ff5c85c `[3:0] <- 0`

**Meaning (not normative).** **Guess** (as in `spec/narrowband.md`):
carrier or sampling frequency tracking options of the OFDM receiver
(0x3ff5ccb8) and of the 802.11b receiver (0x3ff5c85c).

### 7.7 ROM-table entry 105 and entry 71 (both replaced)

Entry 105, observed at 0x40082f58..0x40082f7c. No arguments.

1. Call ROM-table entry 71 through the table, no arguments.
2. 0x3ff4e060 (`PM`) bit 1 <- 1.

Entry 71, observed at 0x400830d0..0x40083142. No arguments.

1. 0x3ff4e05c bit 23 <- 0
2. 0x3ff4e05c bit 21 <- 0
3. 0x3ff4e050 (`PD`) bit 0 <- 0
4. 0x3ff460c0 bit 7 <- 1
5. 0x3ff4e050 (`PD`) `[7:6] <- 3`
6. SAR ADC set-up for the detector (`spec/tx_tracking.md` 4, which
   starts with `set_xpd_sar(1)`).

`spec/tx_tracking.md` 4 mentions entry 71 but specifies only its
last step; steps 1 to 5 are specified here for the first time.

**Meaning (not normative).** Entry 71 switches the TX power detector
on (public ROM name `rom_en_pwdet`, **Known**): **Guess** bits 23 and
21 of 0x3ff4e05c are power-down or test-mode bits of the detector,
`PD` bit 0 a manual-start bit that must be low for hardware-triggered
conversions, 0x3ff460c0 bit 7 the front-end side of the detector
enable, and `PD[7:6]` the detector's gain or path selection. `PM` bit
1 arms the background power tracking (`spec/glossary.md`,
**Likely**): from here on the hardware samples the detector during
transmissions and `spec/tx_tracking.md` reads the results.

### 7.8 802.11b receiver options A

Observed at 0x400817b8..0x40081841.

1. 0x3ff5c0a0 `[23:16] <- 0x80`
2. 0x3ff5c01c (`AGC_A`) `[23:16] <- 0x0c`
3. 0x3ff5c094 `[15:9] <- 0x6e`
4. 0x3ff5c0f0 `[7:0] <- 128`
5. 0x3ff5c0b8 bit 11 <- 1

**Meaning (not normative).** Step 2 is the detection threshold that
"AGC on" also writes, 12 (`spec/channel_change.md` 2, **Likely**).
Step 3 writes 110 into a field that already holds 110 from the
whole-word default 0x01b8dd03 (**Known** arithmetic). Steps 1 and 4:
0x80 is -128 as a signed byte or 128 unsigned; **Guess** a restart
threshold of the 802.11b detector switched to its extreme, and a
scale of 128 meaning "1.0". Step 5: **Guess** enables the restart of
802.11b reception on a stronger signal.

### 7.9 802.11b receiver options B

Observed at 0x40081630..0x40081777. Input: `on` (low 8 bits; init and
wake pass 1). Six read-modify-writes:

| # | Field | `on` non-zero | `on` zero |
|---|-------|--------------:|----------:|
| 1 | 0x3ff5c044 `[24:16]` | 0x1ff | 0x1fb |
| 2 | 0x3ff5c044 `[13:8]` | 0x21 | 0x18 |
| 3 | 0x3ff5c124 `[15:10]` | 0x21 | 0x18 |
| 4 | 0x3ff5c124 `[3:0]` | 3 | 4 |
| 5 | 0x3ff5c804 `[15:12]` | 9 | 6 |
| 6 | 0x3ff5c104 `[8:0]` | 0x1e2 | 0x1d2 |

The library has no other caller; the "zero" column is from the code
only and was not run.

**Meaning (not normative).** The "zero" column holds the plain
defaults (its first value is the one 7.3 step 9 writes), the
"non-zero" column an optimised set (**Likely**, from the two-column
structure). Signed readings (**Known** arithmetic): 0x1ff = -1
against -5; 0x1e2 = -30 against 0x1d2 = -46; 33 against 24 in two
registers. **Guess**: detection thresholds of the 802.11b (DSSS)
receiver made less sensitive to false alarms; 0x3ff5c804 is in the
802.11b receiver block.

## 8. ROM functions used

Names are the ROM linker-script names; numbers the ROM-table entries
of `spec/rom_table.md`. All calls go through the table, so a replaced
entry called from ROM code runs the library's replacement.

### 8.1 Entry 63, `rom_set_rf_freq_offset`

ROM 0x40004ca8..0x40004ceb. Arguments: crystal select (low 8 bits
used), frequency in MHz (low 16 bits used), offset (low 16 bits,
sign-extended). No result.

1. Call entry 56 (`rom_rfpll_reset`, replaced), no arguments.
2. Call entry 60 (`rom_rfpll_set_freq`, replaced) with (frequency,
   crystal select, offset, address of a 3-byte buffer on this
   function's stack).
3. Call entry 58 (`rom_write_rfpll_sdm`, 8.2) with the address of the
   buffer.
4. Call entry 57 (`rom_restart_cal`, replaced), no arguments.
5. Call entry 59 (`rom_wait_rfpll_cal_end`, replaced), no arguments.

Entries 56, 57, 59 and 60 are the unit 3 primitives
(`spec/init_entry.md`). For orientation, what they do in step B12, as
seen in the traces: entry 56 nothing; entry 60 no hardware access
(for 2437 MHz and the 40 MHz crystal the three bytes are 0x31, 0x3b,
0xbb); entry 57 four I2C field writes to block 0x62, host 1,
register 0 (bit 6 <- 1, bit 5 <- 0, bit 5 <- 1, bit 6 <- 0); entry
59 up to 100 rounds of "delay 20 us, read block 0x62, host 1,
register 7", ending at the first read with bit 7 set, with nothing
further when all 100 fail.

### 8.2 Entry 58, `rom_write_rfpll_sdm`

ROM 0x40004740..0x400047a1. Argument: address of three bytes
`d[0..2]`. Five I2C writes through entry 40, block 0x63, host 0:

| # | Register | Data |
|---|----------|------|
| 1 | 0 | 7 |
| 2 | 3 | `d[0]` |
| 3 | 4 | `d[1]` |
| 4 | 5 | `d[2]` |
| 5 | 0 | 23 |

### 8.3 Entry 30, `rom_noise_floor_auto_set`

ROM 0x40003bdc..0x40003c25. No arguments, no result. Four
read-modify-writes made with **plain loads** (not through
`esp_dport_access_reg_read`) and through the 0x6001xxxx addresses of
the registers:

1. 0x6001c018 (the register the library addresses as 0x3ff5c018)
   bit 23 <- 1
2. 0x6001c018 bit 28 <- 1
3. 0x6001d044 (0x3ff5d044, `NGATE`) bit 0 <- 1
4. 0x6001d050 (0x3ff5d050, `NARM`) bit 0 <- 1

**Meaning (not normative).**

- 8.1 is "set this frequency and calibrate the VCO for it" in one
  call (**Known** from the sequence): compute the divider, write it,
  restart the capacitor search, wait for it. 8.2 brackets the three
  divider bytes with control values 7 and 23 in register 0 (bit 4
  low, then high), **Guess** "hold" and "load" of the sigma-delta
  modulator.
- 8.3: the hardware noise floor estimator is switched on and its
  first measurement armed (**Likely**; `spec/runtime.md` describes
  `NGATE` and `NARM` as gate and re-arm, and bits 23 and 28 of
  0x3ff5c018 as measurement control). Nothing on the init path reads
  the result.
- The two address forms are the same hardware (the 0x3ff40000 and
  0x60000000 ranges are aliases of the peripheral bus, **Known** for
  the SoC). The project emulator keeps them as separate cells
  (`spec/init_overview.md` section 7), so in its traces step 1 does
  not see what section 7.4 wrote to 0x3ff5c018.

## 9. State

Addresses in the reference ELF. "Global" and "file-local" are as in
the original's symbol table.

| Address | Type | Meaning | Initial | Linkage | Read / written by |
|---------|------|---------|---------|---------|-------------------|
| 0x3ffb0058 | uint32_t | flags word (saved block offset 0) | 0 | global (the saved block) | tested in 1, 2, 3, 4.1, 6.2; bits 16, 19 set in 1; bits 9, 5 set in 6.2 |
| 0x3ffb0042 | uint8_t | re-entry (`spec/state.md`) | 0 | global | read in 1 (G) |
| 0x3ffb0044 | uint8_t | initialised (`spec/state.md`) | 0 | global | read in 1 (G) |
| 0x3ffb0008 | uint16_t[2] | current analogue gain: PA code, baseband gain (`spec/state.md`) | 0x5f, 0x120 | global | written in 3 and 7.1; read in 1 (B3, B8) |
| 0x3ffb0004 | uint16_t | Bluetooth PA code | 0x7a | global | read in 4.3; written by the Bluetooth TX power calibration (`spec/cal_bt_tx.md` 2.1) |
| 0x3ffb029e | int8_t | Bluetooth attenuation offset | 0 | global | read in 4.3 |
| 0x3ffb0038 | uint8_t | Bluetooth gain forced | 0 | global | read in 4.1 and 4.5 |
| 0x3ffb0012 | uint8_t | `n_bb` (`spec/state.md`) | 22 | global | written in 6.2 (28 at init); read in 6.2, 6.4 |
| 0x3ffb001d | uint8_t | RF gain setting for the top entries (`spec/state.md`) | 0x5c | file-local | written in 6.2 (0x50 at init) |
| 0x3ffb0014 | uint8_t[9] | `BT_RF` | section 6.1 | file-local | read in 6.2..6.4 |
| 0x3ffb0020 | uint8_t[12] | `WIFI_RF` | section 6.1 | file-local | read in 6.2..6.4 |
| 0x3ffb002d | uint8_t | `P20` (`spec/narrowband.md`) | 95 | global | read in 2 (measurement only) |
| 0x3ffb002c | uint8_t | `P40` | 195 | global | read in 2 (measurement only) |
| 0x3ffb01a9 | uint8_t | crystal select (board parameter block offset 1) | 0 | global (the block) | read in 6.2 |
| 0x3ffb0120 | uint32_t[34] | RF DC words (`spec/state.md`) | 0 | global | read in 6.4: 0..8 Bluetooth, 9..16 Wi-Fi, 20..33 per channel |
| 0x3ffb0218 | uint32_t[4] | baseband DC words | 0 | global | read in 6.4 |

Saved block fields (offsets from 0x3ffb0058):

| Offset | Type | Meaning | Read / written by |
|-------:|------|---------|-------------------|
| 56 | uint16_t[4] | RX IQ words | read in 6.4 |
| 78 | int16_t | RX noise floor | written in 1 (B15) |
| 80 | uint8_t | raw RC code `r` | written by the measurement of 2 |
| 81 | int8_t | current channel | read in 6.4 |
| 84 | uint8_t[4] | filter codes `F[0..3]` | read in 2 (through `spec/bandwidth.md` 3); written by the measurement |
| 88, 89 | uint8_t | Bluetooth filter codes | read in 2; written by the measurement |
| 120 | uint8_t[9], eight used | Bluetooth PA code per level | 120..127 written in 4.3; read in 4.4 |
| 129 | int8_t[9], eight used | Bluetooth digital attenuation per level, 0..64 | 129..136 written in 4.3; read in 4.5 |
| 138 | uint8_t | Bluetooth TX attenuation (from the power calibration) | read in 4.3 |
| 144 | uint16_t | Bluetooth baseband gain | read in 4.3, 4.4 |
| 146 | uint16_t[3] | Bluetooth TX IQ words | read in 4.4 |
| 152 | uint16_t[3][4] | Bluetooth TX DC words | read in 4.4 |
| 176 | uint8_t | Wi-Fi RX gain maximum (last table index) | written and read in 6.2 |
| 177 | uint8_t | Bluetooth RX gain maximum | written and read in 6.2 |
| 178 | int16_t | smoothed noise estimate | written in 1 (B15) |
| 188 | uint16_t[2] | calibrated analogue gain pair | read in 3 and 7.1 |

Offsets 120 and 129 are named here for the first time. They are
inside the saved block and therefore inside the stored calibration
data, but they are recomputed on every boot before use.

File-local in the original: the function at 0x40080818 (apply part of
section 4.2), the variables at 0x3ffb0014, 0x3ffb001d and 0x3ffb0020,
and the read-only tables of section 6.1. Everything else named in
this file is global.

**Meaning (not normative).** After init `n_bb` is 28 and the RF gain
setting is 0x50, not the initial 22 and 0x5c on which
`spec/state.md` and `spec/rx_gain.md` base their examples (**Known**,
emulator; already noted in `spec/init_overview.md`).

## 10. Checks made

All with the original running in the project emulator
(`analysis/emu/machine.py`) under scratch drivers outside the
repository, with the register behaviour of `spec/init_overview.md`
section 7 forced. Reads through `esp_dport_access_reg_read` were
marked in the trace, so the read form of every access was compared
too.

- **Replay of this file's steps.** A model written from sections 1 to
  8 was run against the trace of `register_chipv7_phy(init, cal, 1)`
  followed by `phy_wakeup_init()`, with `cal` exported by a full
  calibration at the same seed. The model takes every read value from
  the trace and must produce the same kind, address and order of
  every access and the same value of every write, from the start of
  step B2 to the end of step B14b, and again for the register init
  inside the wake. Steps B8, B9 and B13 were skipped by attribution
  to their functions. Result: no difference for seeds 0, 1, 2, 3
  (two of them with the VCO wait running all 100 rounds), two runs
  with all unwritten registers reading 0, and eight runs (seeds 4 to
  11) in which the stored data was changed before the mode-none run:
  random RX IQ words, RF and baseband DC words, filter and Bluetooth
  filter codes, current channel 1..14, Bluetooth attenuation,
  baseband gain (0, 0x30, 0x20, 0x120, 0xa0 or random), Bluetooth IQ
  and DC words, with the checksum recomputed; and with the Bluetooth
  PA code set to 0x7a, 0x5f, 0x7f, 0x40, 0x00, 0x74, 0x10, 0x6f, the
  attenuation offset to 0, 5, -10, 127, -128, 16, -32, 51 and, in one
  run, "Bluetooth gain forced" set (step B10 then makes no access and
  leaves `sb[120..136]` alone). Segment sizes: B2 10, B10 79, B11 8,
  B12 1243 (1441 with the full wait), B14a + B14b 6 + 158, wake 158.
- **State.** After each of those runs `sb[120..127]`, `sb[129..136]`,
  `sb[176]`, `sb[177]`, `n_bb` and the RF gain setting in the
  original's memory equal the model's.
- **Table generation and gain memory writer alone.** 1000 direct
  calls of each with random arguments (step tables with and without
  zeros, 1..12 RF settings, `max_bb` 0..29, `lpf_max` 0..28; for the
  writer both `bt` and `upd` values, `n_bb` 0..28, random DC and IQ
  words, generated and fully random code lists, shortened
  `n_total`): codes, result, and every gain memory access agree.
- **RC code formulas.** Seventeen full calibrations: the six stored
  codes equal the formulas of section 2 for the `r` each run read
  (0, 1, 11, 22, 24, 46, 49, 56, 58, 59 with the initial `P20`,
  `P40`; 13, 24, 45 with 40 and 30; 12, 51 with 255 and 255).
- **Flags.** With a stored word of 0x00dfff38 the word is 0x00defd18
  on entry to the baseband half, 0x00dffd18 after B1, 0x00dfff38
  after B12.
- **ROM code.** Entries 30, 58 and 63 were read in
  `esp32_rev0_rom.elf` and their instruction bytes compared with
  `esp32_rev300_rom.elf`: identical.

Not checked by a run: the "zero" column of 7.9; section 4.4 with
arguments other than 255; the M4 branches that this file only names.

## 11. Open points

- The measurement part of section 2 (the I2C sequence before the
  read of the raw code), the calibrations behind flags bits 8, 11,
  12, 15, 17, 19, 20 and the procedures of steps B4, B5, B7 are M4
  and not specified here.
- Entries 56, 57, 59 and 60 (called by ROM entry 63) and the
  procedures of steps B1, B13 and B14a are specified by the files
  for units 2 and 3; section 8.1 and section 1 only say what was
  seen of them.
- Section 4.3 relies on `spec/tx_power.md` 9, including the case
  of a PA code that is not in the table (the original then uses an
  uninitialised value; `spec/tx_power.md` 9.1, path D, specifies 0). The initial Bluetooth PA code 0x7a is in the
  table; 0x3ffb0004 is otherwise referenced only by the Bluetooth power
  calibration (M4, `spec/cal_bt_tx.md` 2.1), which can change it on a
  boot that calibrates and stores table codes only; 0x3ffb029e also by code at 0x400839fb, 0x40083b9b
  and 0x40083c14, outside the init path and not analysed here.
- Section 4.4 reads `base` back from 0x3ff46000 instead of using 110.
  On hardware this only works if the field reads back as written;
  the emulator cannot tell.
- Section 7.2 step 8: whether 0x3ff450d0 bit 30 can read back as 1
  after being cleared (it is called a status "or option" in
  `spec/glossary.md`) decides between 980 and 1020 in the Bluetooth
  timing field. Needs a board.
- Entry 71 calls `set_xpd_sar(1)`; in an ESP-IDF build that is the
  component's function, not the weak default the emulator runs
  (`spec/tx_tracking.md` 5).
- The stack arrays of section 6.2 are uninitialised when flags bit 9
  is set on entry. An implementation that keeps the generated tables
  in static storage behaves the same on every reachable path; say so
  in the implementation.
- The two exported functions that call into sections 5 and 6 from
  outside init (0x400da438..0x400da44b and 0x400d2820..0x400d283d)
  are not in `spec/interface.md`. If a consumer needs them they are
  small: the first is in section 5's note; the second clears flags
  bits 5, 9 and 17, which makes section 6.2 run the Wi-Fi RX DC
  calibration (M4).
- Almost every constant of section 7 is unexplained. The guesses are
  marked. Reading the registers on a board with the original running
  would at least show which fields are status and which read back as
  written.
