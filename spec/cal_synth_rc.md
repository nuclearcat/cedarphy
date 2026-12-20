# Calibration: synthesiser records, RC filter measurement, compare and export

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py` (first byte..last byte). ROM addresses are in
`esp32_rev0_rom.elf`; the ROM functions used here have the same code
in `esp32_rev300_rom.elf`.

This file specifies, step by step, three calibration bodies that
milestone M3 still runs in the original library through hooks
(`spec/hybrid_link.md`, "Entry points taken over in M3", part (d)):

- unit 3 of `spec/init_overview.md` in full: the synthesiser
  calibration at every frequency and the frequency memory fill (step
  A6, flags bit 4), behind `cedar_hook_synth_calibrate_all` (section 3);
- the measurement part of unit 6, the RC filter calibration (step B2,
  flags bit 23), behind `cedar_hook_rc_filter_measure` (section 4);
- phase 8 of `register_chipv7_phy`: the compare of fresh results
  with the stored reference and the export into the calibration
  structure, behind `cedar_hook_cal_compare` and
  `cedar_hook_cal_export` (section 5).

What other files already specify is referred to and not repeated, with
one exception: the short primitives every step of section 3 is built
from are restated in section 2, so that the synthesiser calibration can
be implemented from this file alone. Where a restatement and the
original place disagree, the original place is wrong and section 10
says so.

## Contents

0. Conventions and labels
1. The three procedures and their hooks
2. Primitives and ROM functions relied on
3. Synthesiser calibration and frequency memory fill
4. RC filter calibration: the measurement
5. Phase 8: compare, export, stamp
6. Replacing the hooks one at a time
7. State
8. How this was checked
9. Open points
10. Corrections to other specifications

## 0. Conventions and labels

As in `spec/init_entry.md` section 0 and `spec/init_defaults.md`
section 1:

- "Read" of a peripheral register is one call of
  `esp_dport_access_reg_read(address)`; writes are plain 32-bit
  stores. `R[h:l] <- v` and "bit n <- b" are **one** read followed
  by **one** write, each line its own read-modify-write.
- Delays are `ets_delay_us`.
- "Entry n" is a call through ROM-table entry n (`spec/rom_table.md`),
  with the pointer fetched from the table `g_phyFuns` points to at
  the moment of the call.
- Internal I2C registers are written block/host/register, for example
  0x62/1/5. The four access forms (section 2.1):

  | Written here as | Entry | Arguments |
  |-----------------|------:|-----------|
  | I2C read | 38 | (block, host, register), returns 8 bits |
  | I2C write | 40 | (block, host, register, data) |
  | masked read | 41 | (block, host, register, msb, lsb), returns the field |
  | masked write, "0x62/1/0 [7:7] <- 0" | 42 | (block, host, register, msb, lsb, data) |

  A masked write is one I2C read followed by one I2C write of the
  whole register. It is never merged with a neighbouring masked write
  of the same register.
- `sext8(x)`, `sext16(x)`: the low 8 or 16 bits of `x` as a
  two's-complement number. Integer division truncates toward zero.
- Short names as in `spec/cal_data.md`: `K` (the calibration
  structure, 1904 bytes), `P` (init data, 128 bytes), `S` (the saved
  calibration block, 196 bytes at 0x3ffb0058), `flags` (`S[0..3]` as
  uint32_t, the calibration-done flags), `RFDC`, `BBDC`; `BP` (the
  board parameter block, 94 bytes at 0x3ffb01a8). `BP[1]` is the
  crystal select: 0 for 40 MHz, 1 for 26 MHz, 2 for 24 MHz
  (`spec/init_data.md`).
- Registers: `FSW` 0x3ff4e0c4, `MRD` 0x3ff4e0c0, `MWR` 0x3ff4e148
  (`spec/synthesiser.md`). No other memory-mapped register is touched
  by the procedures of this file, apart from what the I2C layer of
  `spec/init_defaults.md` section 2 does underneath every I2C access.
- "The flag is tested" for a `flags` bit always means: load the
  32-bit word, test the one bit. "Bit n is set" means: load the word
  again, OR the bit in, store. No other bit is touched.

## 1. The three procedures and their hooks

| Hook (`src/cedar_hooks.h`) | Step | Original routine | Flag bit | Section |
|------|------|------------------|---------:|--------:|
| `cedar_hook_synth_calibrate_all` | A6 | 0x400d9934..0x400d9a6e, reached through the guard at 0x400d9a78..0x400d9a8a | 4 | 3 |
| `cedar_hook_rc_filter_measure` | B2, first half | 0x400d7908..0x400d7ba1 up to and including the store of `flags` (the code before 0x400d7b44) | 23 | 4 |
| `cedar_hook_cal_compare` | phase 8 | 0x400d37d0..0x400d3ac6, compare form | none | 5 |
| `cedar_hook_cal_export` | phase 8 | 0x400d33e0..0x400d3554 | none | 5 |

Each of the first two is called only while its flag bit is clear and
sets the bit itself at the end. Nothing in them depends on the
calibration mode: full, partial and the fallback from a bad checksum
run the same steps (the emulator traces of the three are identical
for these procedures).

Where they sit in the init sequence:

- A6 is the first thing the sequencer driver does
  (`spec/init_defaults.md` 6.8 step 1), after the internal I2C
  defaults (A4) and the parking of the parallel bus (A5), and before
  the sequencer is programmed (A7). The hardware channel sequencer is
  off and `FSW` bit 8 is clear (phase 2 of the entry point).
- B2 is the second step of the baseband half (`spec/init_baseband.md`
  section 1), after the gain memory defaults.
- Phase 8 follows the last step of the baseband half (B16) directly.
  No hardware access lies between the end of B16 and the first access
  of the export.

## 2. Primitives and ROM functions relied on

All of these are called through the ROM table. "ROM" entries are
served by ROM code on the chip; "replaced" entries by the library
(and, in a build of ours, by the versions written from
`spec/init_entry.md` section 2).

### 2.1 Internal I2C accessors: ROM entries 38, 40, 41, 42

| Entry | ROM name | ROM address | What it does |
|------:|----------|-------------|--------------|
| 38 | `rom_i2c_readReg` | 0x40004148..0x40004162 | truncates its three arguments to 8 bits, calls entry 37 through the table, returns its result |
| 40 | `rom_i2c_writeReg` | 0x400041a4..0x400041be | truncates its four arguments to 8 bits, calls entry 39 through the table |
| 41 | `rom_i2c_readReg_Mask` | 0x400041c0..0x400041f8 | `v` <- entry 38 (through the table); returns `((v >> lsb) AND ((1 << (msb - lsb + 1)) - 1)) AND 0xff` |
| 42 | `rom_i2c_writeReg_Mask` | 0x400041fc..0x4000425d | `v` <- entry 38; `mask = ((1 << (msb - lsb + 1)) - 1) << lsb`; entry 40 with `((v AND NOT mask) OR (data << lsb)) AND 0xff` |

In entry 42 `data` is truncated to 8 bits but not to the width of
the field. Every masked write of this file passes a value that fits
its field, so this does not show.

Entries 37 and 39 (replaced; `spec/init_defaults.md` 2.1 and 2.2) turn
one read into eight register accesses and one write into three when
no master is busy. During init the "initialised" byte (0x3ffb0044) is
1, so they do not pause the channel sequencer. In the emulator's
simple I2C model one read is one line (IR) and one write one line
(IW); the access counts below are given for both models.

### 2.2 Entry 11, `rom_get_data_sat` (ROM)

ROM 0x4000312c..0x40003137. `int32_t (int32_t value, int32_t upper, int32_t lower)`.
Signed 32-bit comparisons: if `upper < value` return `upper`;
otherwise return the larger of `value` and `lower`. Written
`clamp(value, upper, lower)` below. No hardware access.

### 2.3 Entry 80, `rom_abs_temp` (ROM)

ROM 0x400054f0..0x400054f6. `int32_t (int32_t)`: the absolute value.
Used by the compare of section 5 only.

### 2.4 Entry 58, `rom_write_rfpll_sdm` (ROM)

ROM 0x40004740..0x400047a0. Argument: the address of three bytes
`d[0..2]`. Five I2C writes (entry 40, through the table) to block
0x63, host 0, each byte loaded just before its write:

| # | Register | Data |
|---|----------|------|
| 1 | 0 | 7 |
| 2 | 3 | `d[0]` |
| 3 | 4 | `d[1]` |
| 4 | 5 | `d[2]` |
| 5 | 0 | 23 |

(The same as `spec/init_baseband.md` 8.2.)

### 2.5 Entries 56, 60, 57, 59 (replaced)

Specified in `spec/init_entry.md` 2.2 to 2.5; restated in one line
each. The steps of section 3 use them exactly as given there.

- **Entry 56** (0x400db534..0x400db538, ROM name `rom_rfpll_reset`):
  returns at once. No access.
- **Entry 60** (0x400d91bc..0x400d9254, `rom_rfpll_set_freq`),
  `void (uint32_t f, uint8_t xtal, int16_t offset, uint8_t *out)`: pure
  arithmetic, `spec/init_entry.md` 2.3. It writes the three divider
  bytes `out[0..2]` for frequency `f` MHz, crystal `xtal` (1: 26 MHz,
  2: 24 MHz, 4: 32 MHz, everything else 40 MHz) and offset `offset` in
  1/1024 MHz. Section 3 always passes offset 0 and `xtal = BP[1]`.
  With offset 0 and a 40 MHz crystal the bytes are close to those of
  `(f / 30 - 32) * 65536`, but the last byte depends on the
  single-precision rounding of 2.3 there, which must be followed:
  2400 gives 48, 0, 0; 2401 gives 48, 8, 136; 2412 gives
  48, 102, 102; 2484 gives 50, 204, 205 (exact arithmetic would end
  in 204). With `xtal` 1: 2400 gives 91, 19, 177; with `xtal` 2:
  2400 gives 101, 85, 85.
- **Entry 57** (0x400d90e0..0x400d913d, `rom_restart_cal`): four
  masked writes to 0x62/1/0, in this order: [6:6] <- 1, [5:5] <- 0,
  [5:5] <- 1, [6:6] <- 0.
- **Entry 59** (0x400d9150..0x400d918f, `rom_wait_rfpll_cal_end`):
  up to 100 rounds of "delay 20 us, then masked read of 0x62/1/7
  [7:7]"; it returns at the first read that gives 1. After the 100th
  read gives 0 it makes one `phy_printf` call and returns. It
  returns nothing, so the caller cannot tell a time-out from success.

**Meaning (not normative).**

- Entries 38 to 42 are thin wrappers so that the low-level access can
  be replaced in one place (**Known** from the ROM code).
- Entry 58 brackets the divider bytes with 7 and 23 in register 0
  (bit 4 low, then high): **Guess** "hold" and "load" of the
  sigma-delta modulator (`spec/init_baseband.md` 8).
- Entry 57: a rising edge on bit 5 of 0x62/1/0 starts the VCO's
  automatic capacitor search, bit 6 holds the search logic in reset
  meanwhile (**Likely** for bit 5, **Guess** for bit 6). Entry 59:
  0x62/1/7 bit 7 is "search finished" (**Likely**); 100 x 20 us is
  2 ms (**Known** arithmetic).

## 3. Synthesiser calibration and frequency memory fill

Unit 3 of `spec/init_overview.md`. Five procedures; 3.1 is the one
behind the hook, the others are called by it.

| Section | Observed at | Signature | Symbol in the original |
|---------|-------------|-----------|------------------------|
| 3.1 guard | 0x400d9a78..0x400d9a8a | `void (void)` | global |
| 3.2 loop over the records | 0x400d9934..0x400d9a6e | `void (void)` | **file-local** |
| 3.3 VCO calibration at one frequency | 0x400d95c8..0x400d966a | `void (uint16_t f, int16_t offset, uint8_t *div, uint8_t *res)` | global |
| 3.4 RX capacitor registers for a level | 0x400d92cc..0x400d9365 | `void (uint8_t level)` | global |
| 3.5 Bluetooth RX capacitor byte | 0x400d98d4..0x400d9909 | `uint8_t (uint8_t reg)` | global |

Also used: store one frequency memory record (0x400d97b4..0x400d9822;
`spec/cal_data.md` 3.3, `spec/init_entry.md` 2.1) and the RX
capacitor code formulas (0x400d9264..0x400d92bd;
`spec/synthesiser.md` 3).

### 3.1 Guard

Observed at 0x400d9a78..0x400d9a8a. The flag is tested for bit 4; if
it is set, return (no access, nothing written). Otherwise run 3.2.

The sequencer driver (`spec/init_defaults.md` 6.8 step 1,
0x400da9c4) makes the same test itself and calls 3.2 directly; the
guard is a second, global way in that does the same thing. An
implementation needs one procedure "if bit 4 is clear, run 3.2".

### 3.2 The loop over the records

Observed at 0x400d9934..0x400d9a6e. No arguments, no result.

Local values: `n` (number of passes), `i` (pass counter), `top`
(a 32-bit value), `start` (8 bits), three divider bytes `d[0..2]`,
two result bytes `cap` and `sec`.

1. Load the "Wi-Fi channels only" byte (0x3ffb02a7). `n` = 14 if it is
   not zero, else 85. `n` is decided here once.
2. Masked write 0x62/1/0 [7:7] <- 0.
3. Masked write 0x62/1/2 [7:7] <- 0.
4. `a` <- I2C read 0x68/3/0. Then `b` <- I2C read 0x66/4/5.
   `top = ((a << 24) | (b << 16))` as a 32-bit value (`a` and `b` are
   8-bit results).
5. `start` <- 110. `i` <- 0.
6. One pass:
   1. Load the "Wi-Fi channels only" byte again. Choose the frequency
      `f` (MHz) and the record number `c`:
      - byte zero: `f = 2400 + i`, `c = i`;
      - byte not zero and `i <= 12`: `f = 2412 + 5i`,
        `c = 12 + 5i`;
      - byte not zero and `i > 12`: `f = 2484`, `c = 84`.
   2. I2C write 0x62/1/1 <- `start`.
   3. VCO calibration (3.3) with (`f`, 0, address of `d`, address of
      the pair `cap`, `sec`).
   4. `start` <- `cap`.
   5. `b1` <- Bluetooth RX capacitor byte (3.5) of register 4; then
      `b2` <- the same of register 7.
   6. The record:

          w[0] = (sec << 8) | cap
          w[1] = (d[0] << 16) | (d[1] << 8) | d[2]
          w[2] = top | (b2 << 8) | b1

   7. Store the record (`spec/cal_data.md` 3.3) with record number
      `c` and the three words: 21 accesses of `FSW` and `MWR`.
   8. `i <- i + 1`. If `i >= n` leave the loop, otherwise do the
      next pass.
7. Bit 4 of `flags` is set.

So with the byte zero the passes are the 85 frequencies 2400..2484
MHz into records 0..84, in ascending order; with the byte not zero
they are the 14 Wi-Fi channel frequencies 2412, 2417, ..., 2472 and
2484 MHz into records 12, 17, ..., 72 and 84. In the second form the
other 71 records of the frequency memory are not written at all.

Oddities, reproduced as observed:

- Step 6.2 writes the capacitor code found at the previous frequency
  (110 before the first) into 0x62/1/1 before every calibration.
- The byte at 0x3ffb02a7 is loaded once for `n` and once per pass. If
  it changes during the loop the count stays and the choice of
  `f` and `c` follows the new value: for example cleared after two
  passes of a 14-pass run, the remaining passes take 2402, 2403, ...,
  2413 into records 2..13. Nothing changes it during init
  (section 7); an implementation may read it once.
- `top` is read once, before the loop, and is the same in every
  record of one run.
- A time-out of the wait inside 3.3 is not noticed: the record is
  built from whatever the registers read.

### 3.3 VCO calibration at one frequency

Observed at 0x400d95c8..0x400d966a. Arguments: `f` (the low 16 bits
are used), `offset` (`sext16`), `div` (address of three bytes),
`res` (address of two bytes). No result. Only 3.2 calls it, with
offset 0.

1. Entry 56, no arguments (does nothing).
2. Entry 60 with (`f`, `BP[1]`, `offset`, `div`): the three divider
   bytes are written to `div[0..2]`. No access.
3. Entry 58 with (`div`): five I2C writes to block 0x63 (2.4).
4. Entry 57: four masked writes to 0x62/1/0 (2.5).
5. Entry 59: the wait (2.5), 1 to 100 rounds of delay and read.
6. RX capacitor registers (3.4) with level 0: one masked read and two
   I2C writes.
7. `res[0]` <- masked read 0x62/1/5 [7:0]. This is `cap`.
8. `v` <- I2C read 0x62/1/2.
9. `q` <- masked read 0x62/1/6 [3:0].
10. `res[1]` <- `(v AND 0xf0) | q | 0x80`, 8 bits. This is `sec`:
    bit 7 set, bits 6:4 from register 2, bits 3:0 from register 6.

Register 0x62/1/5 is read twice per frequency, in step 6 (inside 3.4)
and in step 7. The two reads are separate accesses; the first decides
the RX capacitor registers, the second is the code that is stored.

### 3.4 RX capacitor registers for a level

Observed at 0x400d92cc..0x400d9365. Argument: `level` (low 8 bits).
No result. The only caller is 3.3, with level 0; the other levels are
given because the code is there and was exercised by direct calls.

1. `x` <- masked read 0x62/1/5 [7:0].
2. `(c1, c2)` <- the two RX capacitor codes of
   `spec/synthesiser.md` 3 for `x`:
   `c1 = clamp((24x - 340) / 227, 15, 0)`,
   `c2 = clamp((23x + 29) / 207, 15, 0)` (two calls of entry 11).
3. With `flip(c)` = `c + 8` if `c < 8`, else `c - 8`:
   - level 0 or 1: nothing;
   - level 2: `c2 <- flip(c2)`;
   - level 3 and above: `c1 <- flip(c1)` and `c2 <- flip(c2)`.
4. I2C write 0x64/0/4 <- `c1 | 0x40`.
5. I2C write 0x64/0/7 <- `c2 | 0x40`.

Both writes replace the whole register: bit 6 set, the code in the
low nibble, everything else 0.

### 3.5 Bluetooth RX capacitor byte

Observed at 0x400d98d4..0x400d9909. Argument: `reg` (low 8 bits).
Result: 8 bits.

1. `v` <- I2C read 0x64/0/`reg`.
2. `k = clamp((v AND 0xf) - 5, 15, 1)` (entry 11; the lower limit is
   1, not 0).
3. Return `(v AND 0xf0) | k`.

No write. In 3.2 the register read here is the one 3.4 has just
written, so `v` is `0x40 | c` and the result is
`0x40 | max(c - 5, 1)`: 0x41 for `c` up to 6, 0x4a for `c` = 15.
The upper limit 15 can never act, because a nibble minus 5 is at most
10.

The same procedure is called twice by the RX DC calibration sweep of
unit 12 (0x400d0d20); that use is not part of this file.

### 3.6 The record that is written

Per frequency, from 3.2 step 6.6 (this makes the **Likely** table of
`spec/synthesiser.md` section 1 normative for what init writes):

| Word | Bits | Content |
|------|------|---------|
| 0 | [7:0] | `cap`: 0x62/1/5 as read in 3.3 step 7 |
| 0 | [15:8] | `sec`: 0x80, plus bits 6:4 of 0x62/1/2, plus 0x62/1/6 [3:0] |
| 0 | [31:16] | 0 |
| 1 | [23:16], [15:8], [7:0] | divider bytes `d[0]`, `d[1]`, `d[2]` of entry 60 for `f`, the crystal and offset 0 |
| 1 | [31:24] | 0 |
| 2 | [7:0] | result of 3.5 for 0x64/0/4 |
| 2 | [15:8] | result of 3.5 for 0x64/0/7 |
| 2 | [23:16] | 0x66/4/5, read once before the loop |
| 2 | [31:24] | 0x68/3/0, read once before the loop |

A worked example (emulator, 40 MHz crystal): 0x62/1/5 reads 140,
0x62/1/2 reads with bits 6:4 = 5, 0x62/1/6 [3:0] reads 1, 0x68/3/0
reads 0xa5, 0x66/4/5 reads 0x86. Then `c1` = (3360 - 340) / 227 = 13
and `c2` = (3220 + 29) / 207 = 15; 0x64/0/4 <- 0x4d, 0x64/0/7 <-
0x4f; the Bluetooth bytes are 0x48 and 0x4a. Record 0 (2400 MHz) is
0x0000d18c, 0x00300000, 0xa5864a48; record 1 is 0x0000d18c,
0x00300888, 0xa5864a48.

### 3.7 Accesses and state on return

Per pass, when the wait ends at its first read: 45 accesses in the
simple I2C model (1 + 5 + 8 + 2 + 3 + 3 + 2 + 21, the wait being one
delay and one read), 146 through the I2C masters (3 + 15 + 44 + 9 +
14 + 24 + 16 + 21). Steps 2 to 4 of 3.2 add 6 or 38. A full run is
3831 or 12448 accesses for 85 records and 636 or 2082 for 14; every
further round of a wait adds one delay and one read (1 or 8
accesses). With every wait timing out a full run has 8500 delays.

What the procedure leaves behind:

- `flags` bit 4 set. No other variable of the library is written.
- The frequency memory records listed above.
- `FSW` [7:0] = address of word 2 of the last record (254), bit 9
  clear; `MWR` = word 2 of the last record.
- 0x62/1/0: bit 7 clear, bit 6 clear, bit 5 set. 0x62/1/2: bit 7
  clear. 0x62/1/1: the code found at the last frequency but one.
- 0x63/0/3..5: the divider of the last frequency (2484 MHz);
  0x63/0/0 = 23.
- 0x64/0/4 and 0x64/0/7: `0x40 | c1` and `0x40 | c2` of the last
  frequency.

The next step (A7) reads 0x62/1/0 and builds a sequencer constant
from it (`spec/init_defaults.md` 7), so the three bits of that
register are part of what later steps see.

**Meaning (not normative).**

- What is measured: for each frequency the synthesiser block is given
  the divider value and told to search, by itself, the setting of
  its switched capacitor bank at which the PLL locks with the tuning
  voltage centred (**Likely**; standard VCO band calibration). The
  search result is read back from 0x62/1/5 (the 8-bit capacitor
  code, no unit: more code, more capacitance, lower frequency,
  **Guess** for the direction) and 0x62/1/6 [3:0] (**Guess**: a VCO
  bias or amplitude code found by the same engine).
- Steps 2 and 3 of 3.2 clear bit 7 of registers 0 and 2 for the
  duration. Bit 7 of register 0 is the tracking comparator enable of
  `spec/synthesiser.md` 4 (**Likely**), switched off while the
  engine searches. Bit 7 of register 2 is **Guess** "use the nibble
  written here instead of the engine's": it is cleared so that the
  engine chooses, and every stored `sec` has it set so that a
  channel change replays the stored nibble.
- Step 6.2, the start code: writing the previous result into
  0x62/1/1 gives the search a starting point next to the answer,
  since neighbouring frequencies need neighbouring codes (**Guess**).
  110 is then a typical code for the bottom of the band (**Guess**).
  Whether the engine uses register 1 as a start at all, or only as
  the code in force until the search ends, cannot be told from the
  code.
- The divider word is described in `spec/synthesiser.md` 1: the VCO
  runs at 4/3 of the carrier, the three bytes are `N - 32` with 16
  fraction bits (**Likely**).
- 3.4 sets the LNA and second-stage tank capacitors from the VCO
  code just found, with the Wi-Fi formulas (**Likely**,
  `spec/synthesiser.md` 3). "Level" 2 and 3 shift one or both codes
  by half the range (8 of 16), **Guess** to detune a stage on purpose
  for a reduced-gain or test mode; init never asks for it.
- 3.5: the record stores the two tank codes minus 5, not below 1, for
  Bluetooth reception (**Likely** minus 5 is a deliberate detuning or
  a different optimum for the Bluetooth front-end setting; **Guess**
  the floor of 1 keeps the bank from being switched off entirely).
  Bit 6 of both registers travels with the code because the
  sequencer writes whole bytes (**Known** from the record layout).
- `top`: 0x66 on host 4 is `I2C_BBPLL`, the baseband PLL, and its
  register 5 is the one ESP-IDF's clock code writes as
  `I2C_BBPLL_OC_DCUR` when it sets the PLL up for the crystal
  (**Known**, `soc/regi2c_bbpll.h` and `hal/clk_tree_ll.h`); 0x68 on host 3 is **Guess** the clock
  generator block (the RC measurement of section 4 gates a clock
  there). Both bytes are in record bytes 10 and 11, which no
  sequencer step uses (`spec/synthesiser.md` 2: the source map only
  names bytes 0, 1, 4, 5, 6, 8, 9). **Guess**: a fingerprint of the
  clock configuration the records were made with, or debugging
  residue.
- The Wi-Fi-only form exists to shorten boot when Bluetooth is not
  used: 14 searches instead of 85 (**Likely**). The byte is set
  through `phy_set_wifi_mode_only(bool)` (public declaration in
  ESP-IDF's `esp_private/phy.h`; observed at 0x400db364..0x400db371,
  it stores its argument in the byte and does nothing else).
- Timing (**Known** arithmetic, **Likely** as a prediction): at least
  one 20 us wait per frequency, so 1.7 ms of waits for 85
  frequencies plus the I2C transfers (about 150 register accesses per
  frequency); at worst 85 x 2 ms = 170 ms if every search times out.

## 4. RC filter calibration: the measurement

Step B2 of the baseband half is one routine in the original, observed
at 0x400d7908..0x400d7ba1, `void (void)`. `spec/init_baseband.md`
section 2 specifies its frame (the test of `flags` bit 23), the code
formulas and the apply part. This section adds the measurement, i.e.
what runs when bit 23 is clear, up to the raw code `r`.

### 4.1 Steps

Runs only when `flags` bit 23 is clear (tested once, at the start).
All register accesses are masked writes (entry 42) or one masked read
(entry 41).

1. 0x6a/2/6 [4:0] <- 2.
2. 0x6a/2/0 [5:4] <- 2.
3. `dv` = 7 if `BP[1]` is 1; 6 if `BP[1]` is 2; 11 for every other
   value (0 in particular). 0x6a/2/4 [7:4] <- `dv`.
4. 0x68/3/1 [5:5] <- 1.
5. 0x6a/2/4 [0:0] <- 1.
6. 0x6a/2/4 [3:3] <- 0.
7. 0x6a/2/4 [3:3] <- 1.
8. Delay 100 us.
9. `r` <- masked read 0x6a/2/5 [5:0] (0..63). `S[80] <- r`.
10. 0x68/3/1 [5:5] <- 0.
11. 0x6a/2/4 [0:0] <- 0.
12. Compute the six codes from `r` exactly as
    `spec/init_baseband.md` section 2 says ("The measurement (M4)
    and the code formulas": `X = (r + 56) mod 256`, the five
    quotients with `P20` at 0x3ffb002d and `P40` at 0x3ffb002c, the
    clamps) and store `S[84]`, `S[86]`, `S[85]`, `S[87]`,
    `S[88]`, `S[89]`.
13. Bit 23 of `flags` is set.

Steps 5 to 7 are three separate masked writes of the same register,
each with its own read. Steps 10 and 11 write 0 whatever the bits
held before step 4.

That is how `r` reaches the formulas: it is the value of step 9,
used once in step 12 and kept in `S[80]`. Nothing else reads
`S[80]` in the library; the codes are not recomputed from it later.

### 4.2 Measurement accesses and apply accesses

The original's routine continues, whether or not it measured, with
the apply part (`spec/init_baseband.md` section 2 steps 2 and 3).
The split, in the order the accesses are made:

| Part | Accesses | Count: simple I2C model / through the masters |
|------|----------|-----:|
| measurement | steps 1 to 7: seven masked writes (0x6a/2/6, 0x6a/2/0, 0x6a/2/4, 0x68/3/1, 0x6a/2/4 three times); the 100 us delay; the masked read of 0x6a/2/5; steps 10 and 11: two masked writes (0x68/3/1, 0x6a/2/4) | 20 / 108 |
| apply | six I2C writes to 0x67/1 registers 3, 4, 10, 1, 2, 9 (`spec/bandwidth.md` 3, 20 MHz column), then four I2C writes to 0x67/1 registers 7, 8, 5, 6 | 10 / 30 |

The measurement makes no access to block 0x67 and the apply part none
to blocks 0x6a and 0x68. The apply part reads the codes from `S`
after the measurement has stored them.

Today's hybrid build runs the whole routine in the original when the
hook is called and then applies again in our code, so the ten apply
writes appear twice (`spec/hybrid_link.md` part (d), "RC filter").
With the measurement implemented from 4.1 the hook body is steps 1 to
13 and nothing else, the apply part runs once, in our code, and the
sequence is that of the original alone.

**Meaning (not normative).**

- What is measured: the bias block has a circuit that compares an
  on-chip RC time constant with a clock derived from the crystal and
  reports the result as a 6-bit code (**Likely**; the general
  technique is standard). On-chip R and C each vary by ten percent
  and more between chips; the code tells how far this chip is from
  nominal, and the filter capacitor codes are scaled with it.
- `r` has no unit of its own. In the formulas it enters as
  `X = r + 56` and every code is linear in `X`, so one step of `r`
  is 1/56 to 1/119 of the capacitance, about 1 to 2 % (**Known**
  arithmetic on the formulas). **Guess**: `r` is a count of clock
  periods above a fixed 56, a larger `r` meaning a slower RC and
  therefore, oddly, more code; so more likely it counts the other
  way (how many unit capacitors were needed to reach a fixed time),
  a larger `r` meaning smaller unit capacitors. The two boards at
  hand read 38 (`spec/narrowband.md` 8a).
- Step 3: [7:4] of 0x6a/2/4 depends on the crystal only: 11 for
  40 MHz, 7 for 26 MHz, 6 for 24 MHz. **Guess** a divider that brings
  the crystal to a common reference rate: 40/11 = 3.64 MHz, 26/7 =
  3.71 MHz, 24/6 = 4.0 MHz. The 24 MHz value fits less well (10 %
  off the other two), so either the field is not a plain divider or
  24 MHz boards calibrate 10 % differently.
- Steps 1 and 2 are **Guess** fixed settings of the measurement
  (range or reference selection). Step 4: a clock gate in block 0x68
  that feeds the measurement (**Guess**). Step 5: enable. Steps 6
  and 7: a start pulse on bit 3, falling then rising (**Likely** from
  the shape). 100 us is the conversion time allowed (**Known** as a
  number); there is no "done" bit, the code is read after a fixed
  wait.
- Steps 10 and 11 switch the clock and the circuit off again to save
  current (**Likely**).

## 5. Phase 8: compare, export, stamp

Phase 8 is steps 18 to 21 of `spec/init_entry.md` 1.2 (the same as
step 13 of `spec/cal_data.md` section 6). The procedures it calls are
specified step by step in `spec/cal_data.md`: the checksum and stamp
in section 2, the copy-out in section 4, the comparison in section 5.
All of that was re-checked for this file (section 8) and stands as
written. This section gives the sequence with every argument, and the
hook contracts.

### 5.1 Sequence

`chk`, `calibrate` and the 196-byte local buffer `O` are those of
`spec/init_entry.md` 1.1. `O` was filled in step 12 there, before
any calibration ran, with `K[1036..1231]`: the image of `S` in the
stored structure.

Phase 8 runs only if `calibrate` is 1 (and the re-entry byte is 0).

1. If `chk` is 0: `n` <- comparison (`spec/cal_data.md` 5,
   observed at 0x400d37d0..0x400d3ac6) with arguments (`cal_data`,
   address of `O`, 1). `ret` <- 1 if `n` is not 0, else 0.
   If `chk` is 1: no call, `ret` <- 1.
2. Copy-out (`spec/cal_data.md` 4, observed at
   0x400d33e0..0x400d3554) with argument (`cal_data`).
3. Stamp (`spec/cal_data.md` 2, observed at
   0x400db438..0x400db4fe) with arguments (0, `cal_data`,
   `init_data`).

`ret` is the return value of `register_chipv7_phy`.

Hardware accesses: only step 2 makes any, three per frequency memory
word (`FSW` read, `FSW` write, `MRD` read): 765 for 85 records,
126 for 14. Steps 1 and 3 make none.

### 5.2 The comparison, in one place

The exact item list is the table of `spec/cal_data.md` section 5. In
summary:

- "old" is `O` (the stored reference), "new" is `S` as phase 7 left
  it. For each item `d = old - new` is formed in 32 bits and its
  absolute value taken through entry 80; the item counts when
  `|d| >= 5`. A difference of 4 does not count, of 5 does, in
  either direction.
- 68 items: 10 + 6 unsigned 16-bit DC words (Wi-Fi TX DC, the first
  two of each row of four; Bluetooth TX DC likewise); 2 + 4 + 3
  IQ words as two signed sub-fields each ([10:6] as 5 bits, [5:0] as
  6 bits; bits [15:11] ignored); 24 signed TX attenuation bytes; one
  unsigned Bluetooth attenuation byte; the first 9 TX capacitor
  bytes.
- The count is kept in 16 bits and returned; the entry point only
  asks whether it is zero.
- Not compared, although freshly calibrated: the frequency memory
  records, the RC code and the filter codes (`S[80]`,
  `S[84..89]`), the RX DC tables, the backoff anchors, the
  calibrated target powers, the analogue gain pair, the supply
  reading, the flags. A change in any of those alone gives return
  value 0. They are still exported.
- The first argument is not used in the compare form. The selector is
  taken as 8 bits (0x100 selects the copy form).

Which reference meets which new values:

| Mode, checksum | `O` holds | `S` at phase 8 | Typical result |
|----------------|---------|--------------|----------------|
| partial (0), good | stored block | restored from the same block, then every calibration redone | 0 unless the hardware moved |
| full (2..255), good | stored block | `S` as it was before the call (zero after a reset), then every calibration | 0 unless the hardware moved |
| any, bad | not filled, not used | calibrated | 1 without comparing |

### 5.3 The export, in one place

`spec/cal_data.md` section 4 is exact; nothing to add to its steps.
For orientation: the records are read back from the hardware memory
(85, or the same 14 as in 3.2 when the "Wi-Fi channels only" byte is
not zero, the byte being loaded once for the count and once before
every pass after the first), then `S`, `RFDC` and `BBDC` are copied
byte by byte. `K[0..11]`, `K[1032..1035]` and `K[1384..1903]` are
not written by the export; the stamp then writes `K[0..3]` and
`K[1384..1387]`.

What is exported is the frequency memory as it is at that moment, not
as section 3 wrote it: the software retunes that the later
calibrations make can step a record's capacitor code
(`spec/synthesiser.md` 4), and such steps are in the exported
records, with their count in word 0 bits [31:24].

**Meaning (not normative).**

- The threshold of 5 is in each field's own unit: 5 DC code steps, 5
  IQ correction steps, 5 quarter-dB attenuation steps (1.25 dB), 5
  capacitor code steps (**Known** for the units of the attenuation,
  `spec/tx_power.md`; **Likely** for the others).
- Only transmitter results are compared (**Known** from the list).
  **Guess**: they are the ones that matter for regulatory output
  power and spectral quality, and the ones that drift with
  temperature and supply; the synthesiser records are corrected at
  run time by tracking anyway.
- The return value 1 makes ESP-IDF store the structure again
  (`spec/cal_data.md` 6, **Known**). So after a partial calibration
  the flash copy is rewritten only when a transmitter result moved
  by 5 or more; otherwise the old copy stays although the new
  structure differs from it in the uncompared fields.

## 6. Replacing the hooks one at a time

Today each hook exports our state to the original's variables, calls
the original's routine and imports the state back
(`spec/hybrid_link.md` part (d)). A hook whose body is implemented
from this file works on our own state and needs neither the export
before nor the import after; the calibrations that still run in the
original get what it produced through the export that *their* hooks
make before calling. For that to hold, every variable the procedure
writes must be covered by that export, and every variable it reads
must have been imported. The complete lists follow; they were
obtained by comparing all of the original's `.data` and `.bss`
(0x3ffb0000..0x3ffb02ca) before and after each routine in the
emulator.

### 6.1 `cedar_hook_synth_calibrate_all`

| | |
|---|---|
| Precondition | `flags` bit 4 clear (the caller tests it; the original's guard tests it again). I2C defaults written (A4). Hardware channel sequencer off. |
| Reads (variables) | `flags` (0x3ffb0058); `BP[1]` crystal select (0x3ffb01a9); "Wi-Fi channels only" (0x3ffb02a7); `g_phyFuns` (0x3ffb0034) for entries 11, 38, 40, 41, 42, 56 to 60 |
| Writes (variables) | `flags` bit 4 <- 1. Nothing else. |
| Reads (hardware) | I2C 0x62/1 registers 0, 2, 5, 6, 7; 0x64/0 registers 4, 7; 0x66/4 register 5; 0x68/3 register 0; `FSW` |
| Writes (hardware) | I2C 0x62/1 registers 0, 1, 2; 0x63/0 registers 0, 3, 4, 5; 0x64/0 registers 4, 7; `FSW` [7:0] and bit 9; `MWR`; the frequency memory (85 or 14 records) |
| Later readers of the result | step A7 (reads record 12 for the channel data, and 0x62/1/0); every retune, ours or the original's, through the hardware memory and `flags` bit 4; the export of phase 8 |

In a hybrid build the table slots 56, 57, 59 and 60 hold the
original's versions. Our 3.3 calls our own versions of those four
directly and ROM entries 58, 11 and 38 to 42 through the table, as
our code does elsewhere; the accesses are the same either way.

The frequency memory is hardware, so the original's calibrations see
our records without any exchange. `flags` bit 4 reaches the
original's `S` with the next hook's export; the original's retune
tests it (`spec/channel_change.md` 4), so it must be set in our
state before the first later hook, which 3.2 step 7 does.

### 6.2 `cedar_hook_rc_filter_measure`

| | |
|---|---|
| Precondition | `flags` bit 23 clear (the caller tests it). |
| Reads (variables) | `BP[1]` (0x3ffb01a9); `P20` (0x3ffb002d, uint8_t, initially 95); `P40` (0x3ffb002c, uint8_t, initially 195); `flags`; `g_phyFuns` for entries 41, 42 |
| Writes (variables) | `S[80]` (0x3ffb00a8); `S[84..87]` (0x3ffb00ac..0x3ffb00af); `S[88]`, `S[89]` (0x3ffb00b0, 0x3ffb00b1); `flags` bit 23 <- 1. Nothing else. |
| Hardware | masked writes to 0x6a/2 registers 6, 0, 4 and 0x68/3 register 1; masked read of 0x6a/2/5; one delay |
| Later readers of the result | the apply part of step B2; every bandwidth change (`spec/bandwidth.md` 3), ours or the original's, through `S[84..87]`; the internal I2C defaults on wake (`S[88]`, `S[89]`); the export |

`P20` and `P40` are variables of the original; the shared-state map
carries them (fields for 0x3ffb002c and 0x3ffb002d) and the import
reads them, so a measurement of ours uses the original's values. Nothing on the init path writes them; one
exported routine of the original (0x400d2a9c..0x400d2ae2, one 8-bit
argument: zero stores 95 and 195, non-zero stores 75 and 150) does,
and nothing inside the library calls it. An implementation that used
the constants 95 and 195 would be exact unless some other binary has
called that routine before init.

When the hook was the whole of step B2 in the original, the caller's
own apply part followed it and repeated ten writes. With the
measurement alone in the hook the caller's apply part is the only
one (4.2).

### 6.3 `cedar_hook_cal_compare` and `cedar_hook_cal_export`

| | Compare | Export |
|---|---------|--------|
| Arguments | `ref`: the 196-byte reference `O` | `cal_data`: `K` |
| Reads (variables) | `S` at the offsets of `spec/cal_data.md` 5; `g_phyFuns` for entry 80 | "Wi-Fi channels only" (0x3ffb02a7); all of `S`; `RFDC` (0x3ffb0120, 34 words); `BBDC` (0x3ffb0218, 4 words) |
| Writes (variables) | none | none |
| Writes (buffer) | none (`ref` is only read) | `K[12..1031]` (or the 14 records), `K[1036..1383]` |
| Hardware | none | `FSW` [7:0] (read-modify-write), `MRD` (read); on return `FSW` [7:0] = 254 |
| Result | the count, 0..68 | none |

Both read state that the last calibrations wrote in the original's
variables. As long as any calibration before phase 8 still runs in
the original, our state has that data only through the import its
hook made afterwards; the import of `spec/hybrid_link.md` part (d)
brings every item of the map back, which covers `S`, `RFDC` and
`BBDC`. So the two phase 8 hooks can be replaced independently of
each other and of the calibrations, in any order. The export must
write the 196 bytes of `S` in the layout of `spec/cal_data.md` 1.1
including the bytes no specified procedure uses (they are in our
image of the saved block, `spec/hybrid_link.md` "State written by
initialisation").

Our own compare needs no ROM entry: an absolute value is all entry 80
contributes.

**Meaning (not normative).** The order in which to take the four over
is free (**Known** from the lists above: no procedure of this file
reads a variable that only another procedure of this file writes,
except `S` through the saved block image, which every hook
exchanges whole). The synthesiser calibration is the largest single
piece of hardware access among them and the one with the simplest
contract.

## 7. State

Variables the procedures of this file read or write. All are global
symbols in the original; **no state variable here is file-local**.
Meaning names are those of `spec/state.md` and `spec/cal_data.md`.

| Address | Type | Size | Meaning | Initial | Used here |
|---------|------|-----:|---------|---------|-----------|
| 0x3ffb0058 | uint32_t | 4 | `flags`, calibration-done flags (`S[0..3]`) | 0 | bit 4 tested 3.1, set 3.2; bit 23 tested and set 4.1 |
| 0x3ffb00a8 | uint8_t | 1 | `S[80]`, raw RC code `r` (0..63) | 0 | written 4.1 |
| 0x3ffb00ac | uint8_t[4] | 4 | `S[84..87]`, filter capacitor codes `F[0..3]` | 0 | written 4.1 |
| 0x3ffb00b0 | uint8_t[2] | 2 | `S[88..89]`, Bluetooth filter capacitor codes | 0 | written 4.1 |
| 0x3ffb0058 | 196 bytes | 196 | `S`, the saved calibration block | 0 | read 5 (compare: the offsets of `spec/cal_data.md` 5; export: all) |
| 0x3ffb0120 | uint32_t[34] | 136 | `RFDC` | 0 | read 5 (export) |
| 0x3ffb0218 | uint32_t[4] | 16 | `BBDC` | 0 | read 5 (export) |
| 0x3ffb01a9 | uint8_t | 1 | `BP[1]`, crystal select 0..2 | 0 | read 3.3, 4.1 |
| 0x3ffb02a7 | uint8_t | 1 | Wi-Fi channels only | 0 | read 3.2, 5 (export) |
| 0x3ffb002d | uint8_t | 1 | `P20`, transmit corner parameter for 20 MHz | 95 | read 4.1 |
| 0x3ffb002c | uint8_t | 1 | `P40`, transmit corner parameter for 40 MHz | 195 | read 4.1 |
| 0x3ffb0034 | pointer | 4 | `g_phyFuns` | 0 | read at every "entry n" |

Who writes the inputs: `BP[1]` is written by the init data parse
(phase 4), before any procedure of this file runs. The byte at
0x3ffb02a7 is written only by `phy_set_wifi_mode_only`
(0x400db364..0x400db371), never by init. `P20` and `P40` are written
only by the routine at 0x400d2a9c..0x400d2ae2 (section 6.2).

Functions: one is file-local in the original, the loop of 3.2 at
0x400d9934..0x400d9a6e. A hybrid link reaches it through the global
guard of 3.1 (0x400d9a78), as the shim does today. Every other
function named in this file is a global symbol.

No procedure of this file keeps state of its own between calls.

**Meaning (not normative).** `S[80]` is kept although nothing reads
it back (**Known**: no reader in the library); **Guess** for
diagnostics, or for the vendor's test firmware. `P20` and `P40`: the
transmit filter corner as a parameter, 9.5 and 19.5 MHz by default,
7.5 and 15.0 MHz in the alternative setting (**Likely** units of
0.1 MHz, `spec/narrowband.md` 2.1); the receive corner is fixed.

## 8. How this was checked

With scratch programs outside the repository, built on
`analysis/emu/machine.py`. Method as in `spec/init_entry.md` section
9: the original runs in the emulator and every access is recorded
(kind, address, value, whether a register read went through
`esp_dport_access_reg_read`, and the chain of calls it was made
under); a second program written from the steps of this file replays
each procedure against the record, taking read values from it, and
requires every access, delay and value written to be the one the
steps give, in order, and the record of the procedure to end where
the model ends. After the replay the original's variables
(0x3ffb0000..0x3ffb02ff) must equal the state before plus exactly the
changes the steps name, the frequency memory of the model must hold
exactly the records computed, and for phase 8 the structure `K` must
be byte-identical.

Two I2C models were used for every procedure: `forced,fold,i2c`
(the ROM accessors and the replaced entries 37 and 39 run as code;
the replay expands each I2C access by `spec/init_defaults.md` 2.1 to
2.3) and `forced,fold,burst` (accessors answered by the model).
Readings were varied in three ways: the seed; "volatile" registers
(0x62/1/5, 0x62/1/6, 0x62/1/7 and 0x6a/2/5 return a new seed-derived
value at every read, so that capacitor codes differ per frequency
and waits end after different numbers of rounds); forced values
(lists of values for one register).

| Procedure | Runs | Result |
|-----------|------|--------|
| 3.1, 3.2 with everything below it, by direct calls of 0x400d9a78 with seed-derived variables | seeds 0..9 plain (5 of 10 seeds time out at every frequency: 8500 delays); seeds 0..6 volatile; never-written registers reading 0; simple model with and without `burst`; crystal select 0, 1, 2, 3, 4, 7; "Wi-Fi channels only" 1 (seeds 30..39) and 255; bit 4 already set (no access); wait ending at round 4, at round 100, and timing out, by forced values; the byte at 0x3ffb02a7 changing between two given reads (four cases, both directions) | all identical; 3831 / 12448 accesses in the base case |
| 3.3 by 600 direct calls of 0x400d95c8 | frequencies 2400..2484 and one with bits above 16 set, offsets 0, +-1, 5, -300, 32767, -32768 and one with bits above 16, crystal values 0..4, 9, 0x101 | identical; output bytes equal |
| 3.4 by direct calls of 0x400d92cc | levels 0..7, 255, 256, 258, 0x103, 0x1ff with volatile readings; every code 0..255 at levels 0, 2, 3 | identical; all sixteen values of both codes seen, both clamps of both formulas |
| 3.5 by direct calls of 0x400d98d4 | registers 4 and 7 (also with bits above 8 set); every register value 0..255 | identical |
| 4.1 and the apply part, by 2160 direct calls of 0x400d7908 | three I2C models, six seeds; bit 23 clear and set; crystal select 0, 1, 2, 3, 200; all 64 values of `r`; `P20`, `P40` default, random 1..255 and 1..5 | identical; state changes exactly `S[80]`, `S[84..89]`, bit 23 |
| comparison, by direct calls of 0x400d37d0 | 300 random pairs of blocks; every byte of the block changed alone (which bytes can count); every one of the 59 items with differences of +-3, +-4, +-5, +-6 (for IQ words in either sub-field); the maximum; the copy form; selector 0x100 | count equal to `spec/cal_data.md` 5 every time; no access; 68 at most |
| export, by direct calls of 0x400d33e0 | two I2C models, four seeds, "Wi-Fi channels only" 0, 1, 0x80, random `K` and frequency memory | identical; `K` byte-identical; 765 / 126 accesses |
| stamp and check, by direct calls of 0x400db438 | 40 random structures: stamp, check, check after one changed bit inside and outside the summed range, first argument 0x100 and 0x201 | equal to `spec/cal_data.md` 2 |
| all of them inside `register_chipv7_phy` | seeds 0..16, each with twelve calls: full from a zeroed structure; partial with the structure just exported; partial with one compared word of the reference moved by +5, +4, -5 and restamped; full with a valid structure, unchanged and with one reference byte moved; partial and none with a changed byte (bad checksum); none with a valid structure; none with stored bit 4 cleared; none with stored bit 23 cleared. Seeds 7..9 volatile; 10, 11, 16 with "Wi-Fi channels only"; 12 with a 26 MHz crystal, 13 with 24 MHz; 14, 15 in the simple model | the segments of 3.2, of step B2 and of the export replay without a difference in all 204 calls; the compare is called exactly when `chk` is 0 and `calibrate` is 1, with the reference equal to the stored image; the return value is 1 for +-5, 0 for +4 and for an unchanged reference, 1 for a bad checksum; the final `K` equals export plus stamp; in mode none `K` changes only in bytes 0..3 |

Afterwards the implementation written from this file was compared
with the original by `analysis/emu/compare.py --hybrid`, with all
four procedures in our code, each one alone and none, the others
running in the original (`spec/hybrid_link.md`, "How this was
checked"): trace, return value, calibration structure, model state
and all variables identical on every seed, also with the volatile
readings, the 14-record form, the 26 MHz crystal, `P20`/`P40` at 75
and 150, and one compared item of the reference moved by 3 to 6.

Model artefact met: the emulator's frequency memory stores a word on
a rising edge of `FSW` bit 9, and with some seeds the never-written
`FSW` reads with bit 9 already set, so the first word of the first
record is not stored in the model. The direct-call runs start with
that bit clear. Nothing in init writes bit 9 before section 3 runs
(the sequencer defaults of step A2 are read-modify-writes of other
`FSW` fields), so on hardware it is whatever reset leaves,
**Likely** 0. If it were 1, the first "bit 9 <- 1" would be no edge
and word 0 of the first record would not be stored.

Branches not reached, and why:

- 3.5: the upper limit 15 of the clamp. It cannot act for any
  register value (a nibble minus 5 is at most 10).
- 4.1 step 12: the lower limits of `F[0]`, `F[2]` and the Bluetooth
  code, both limits of `F[1]`, the upper limit of `F[3]`, and the
  unsigned wrap of "minus 57". With `r` in 0..63 and 8-bit `P20`,
  `P40` the intermediate values never get there. Reached: upper
  limits of `F[0]`, `F[2]` (small `P20`, `P40`) and of the
  Bluetooth code (`r` >= 45), lower limit of `F[3]` (`r` <= 5).
- `P20` or `P40` equal to 0 (a division by zero in the original);
  outside the value range, not run.
- Entries 37 and 39 with the "initialised" byte at 0 (sequencer
  pause around hosts 0 and 1). The procedures of this file only run
  during init, where the byte is 1; the direct calls set it.
- Section 3 with a non-zero offset inside the loop: the loop always
  passes 0 (3.3 itself was run with other offsets).
- The compare and export on the "other re-entry values" path of
  `spec/init_entry.md` 1.3, which is unreachable.
- A change of `P20`, `P40` inside a whole init (direct calls only).
- Nothing about real radio behaviour: readings are seed-derived, so
  codes, lock times and `r` are arbitrary numbers. Whether a wait
  ever times out, what codes a chip returns, and whether two reads of
  0x62/1/5 agree are hardware questions (section 9).

## 9. Open points

To be checked on real hardware:

- The VCO search: how many 20 us rounds the wait of entry 59 takes at
  each frequency, and whether it ever reaches 100. A time-out is
  silent apart from the log line, so a board test of our
  implementation should count rounds.
- 0x62/1/5 is read twice per frequency (3.3 steps 6 and 7). If the
  register can still change after "finished" is reported, the RX
  capacitor registers and the stored code come from different
  values. Compare the two reads on a board.
- The records of a structure written by the original on a board
  against section 3.6: `cap` falling or rising monotonically with
  frequency, `sec` with bit 7 set, word 2 [31:16] the same in all
  records, the two Bluetooth bytes equal to
  `0x40 | max(c - 5, 1)` of the codes that `spec/synthesiser.md` 3
  gives for that record's `cap` (unless tracking has stepped the
  record since: word 0 [31:24] not zero), and the divider bytes
  against entry 60 (this also settles the floating-point open point
  of `spec/init_entry.md` section 10).
- Whether the start code written to 0x62/1/1 matters: calibrate with
  our implementation and with the original on the same board and
  compare `cap` per record; they should agree within a step or two.
- The RC code: `r` on several boots of one board (expected: the same
  value, or +-1), and that it does not depend on whether Wi-Fi was
  running before a warm reset. Whether 100 us is always enough is
  only visible as a stable `r`.
- The state of 0x68/3/1 bit 5 and 0x6a/2/4 bit 0 before the
  measurement. Steps 10 and 11 clear them unconditionally; if either
  is 1 before step 4 on a board, the measurement changes hardware
  state beyond its own results.
- `FSW` bit 9 before the first record is stored (see the model
  artefact in section 8).
- How often a partial calibration returns 1 on a board at constant
  temperature, i.e. how the +-4 window compares with the
  repeatability of the transmitter calibrations. (This becomes
  testable for our own calibrations as they are taken over.)

Others:

- `P20` and `P40`: settled for the hybrid build, the map has the
  two bytes and the import reads them (checked in the emulator with
  75 and 150 in the original's variables). A standalone build has no
  routine that sets them yet; the one at 0x400d2a9c is out of scope
  until some firmware is found to call it. ESP-IDF's open sources do
  not call it; the other binary libraries and CedarMAC were not
  searched.
- Meaning of 0x6a/2/6 [4:0], 0x6a/2/0 [5:4], 0x6a/2/4 [7:4] and of
  0x68/3/1 bit 5: guesses only (section 4).
- What 0x62/1/6 [3:0] is, and whether bit 7 of 0x62/1/2 is an
  override enable: guesses only (section 3).
- The level argument of 3.4 other than 0 has no caller in the pinned
  library. It is specified and checked, but an implementation needs
  only level 0.
- The "Wi-Fi channels only" oddity of `spec/cal_data.md` 4 applies to
  the fill as well: with the byte set, 71 records of the hardware
  memory keep whatever they held (unknown after power-up), and
  nothing stops Bluetooth or a later full-range user from reading
  them.

## 10. Corrections to other specifications

Found while writing this file, and since applied to the files named
(the list is kept as a record of what changed).

- `spec/init_baseband.md` section 2, "Store order: ... `sb[88]`; then
  flags bit 23 <- 1; then `sb[89]`": the order in the original is
  `sb[88]`, load of the flags word, `sb[89]`, store of the flags
  word. All are RAM accesses with nothing in between, so no trace
  shows the difference.
- `spec/init_overview.md` section 4, unit 3: the I2C list gives
  0x62/1 "registers 0, 1, 2 written; 5, 6, 7 read". Register 2 is
  also read whole (3.3 step 8), and registers 0 and 2 are read by
  their masked writes. The outline there puts "derive the RX
  capacitor codes" after the read of the capacitor code; in fact the
  RX capacitor registers are written first, from a read of their own
  (3.3 steps 6 and 7). Its sentence "with all-zero I2C defaults the
  85-frequency fill takes 8500 extra reads" (section 7) should read
  8500 reads in all, 8415 more than the minimum.
- `spec/synthesiser.md` section 1, meaning table: "word 2 [7:0] LNA
  tank capacitor code for Bluetooth reception" and section 3 "For
  Bluetooth the record stores these codes minus 5": exactly, each
  byte is `0x40 | clamp(code - 5, 15, 1)`, so the nibble is never
  0 and bit 6 is part of the stored byte (3.5). "Word 2 [31:16]
  copies of two unrelated analogue registers": [31:24] is 0x68/3/0
  and [23:16] is 0x66/4/5. Its open point "Who fills ... the
  frequency memory" is answered by section 3 of this file; the
  **Likely** labels on the contents of words 0 to 2 as written by
  init can become **Known**.
- `spec/synthesiser.md` section 3: the input is taken as 16 bits,
  not 8, and the two results are stored as 16-bit values. All callers
  pass an 8-bit code.
- `spec/state.md`, saved calibration block: offset 80 (raw RC
  code), 88 and 89 (Bluetooth filter codes) are listed only in the
  meaning note as **Likely**; they are written by 4.1 and can be
  table rows. `P20` (0x3ffb002d) and `P40` (0x3ffb002c) are not in
  its "Single variables" table; they are listed in
  `spec/init_baseband.md` section 9 and `spec/narrowband.md`, which
  is enough, but a hybrid map built from `spec/state.md` alone
  misses them (section 6.2).
- `spec/hybrid_link.md` part (d), note "RC filter": nothing wrong
  (the 30 repeated accesses are the count through the I2C masters,
  10 in the simple model), but the note and the "except the one
  repeated filter set-up" of part (f) become obsolete once the
  measurement is implemented from section 4 of this file.
- `spec/cal_data.md` sections 2, 4 and 5 were re-checked item by
  item and need no change. Its open point "Which calibration step
  each flag bit guards" is answered for bits 4 and 23 here.
