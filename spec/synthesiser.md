# Synthesiser: frequency memory and retune helpers

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF. Conventions as in
`spec/channel_change.md`.

Status: the four helpers used by a channel change are specified. How
the frequency memory is first filled is specified in
`spec/cal_synth_rc.md` section 3.

## Registers

| Label | Address | Use |
|-------|---------|-----|
| `FSW`  | 0x3ff4e0c4 | [7:0] memory address / channel code; bit 9 memory write strobe; other fields in `spec/channel_change.md` |
| `MRD`  | 0x3ff4e0c0 | frequency memory read data at address `FSW[7:0]` |
| `MWR`  | 0x3ff4e148 | frequency memory write data |
| `CHD0..CHD4` | 0x3ff4e130, +4, +8, +0xc, +0x10 | channel data bytes 0..19, little-endian, four per register |

Internal I2C (through ROM-table entry 41, masked read, arguments block,
host, register, msb, lsb): block 0x62 on host 1 is the synthesiser.

**Meaning (not normative).** These registers are part of one hardware
unit at 0x3ff4e000 that contains the internal I2C masters, a small RAM
(the frequency memory) and a sequencer that replays a list of I2C
writes to retune the radio (**Likely**; register-level detail in
`spec/glossary.md` section 1.3).

The I2C blocks involved (**Likely**):

| Block, host | Role | Confidence |
|-------------|------|------------|
| 0x62, 1 | synthesiser VCO: tuning-capacitor code, calibration engine, tracking comparator | **Likely** |
| 0x63, 0 | synthesiser fractional-N divider (the block `rom_write_rfpll_sdm` writes) | **Likely** |
| 0x64, 0 | receive front end: tank capacitor codes of the LNA and the following stage | **Likely** |

## 1. Frequency memory

The hardware holds a small memory with three 32-bit words per 1 MHz step.
For channel code `c` (MHz above 2400, 0..84) the words are at addresses
`3c`, `3c+1`, `3c+2`.

- Select: `FSW[7:0] <- address` (one read-modify-write of `FSW`).
- Read: select, then read `MRD`.
- Store: write `MWR`, `FSW` bit 9 <- 1, `FSW` bit 9 <- 0 (each strobe
  step is its own read-modify-write of `FSW`). Stores to the selected
  address; it does not select again.
- Modify: select once, read `MRD`, compute, store. This is the only
  form of write used below.

Known contents:

| Word | Bits | Meaning |
|------|------|---------|
| 0 | [7:0]   | synthesiser tuning-capacitor code |
| 0 | [31:24] | stepped together with [7:0] by the tuning-capacitor correction (a count of steps taken, see the meaning table below) |
| 1 | [23:0]  | synthesiser frequency word (fractional divider); the frequency-offset correction adds to it |
| 1 | [31:24] | kept unchanged by the correction |
| 0..2 | all | twelve bytes from which the channel data bytes are taken (section 2) |

What init writes into each word is in the meaning table below; the
normative statement is `spec/cal_synth_rc.md` 3.6.

**Meaning (not normative).**

Why it exists: **Likely** Bluetooth changes frequency every 625 us,
too fast for software, so the chip can retune by itself: the baseband
names a frequency in MHz, the sequencer looks up that frequency's
record and writes it to the analogue blocks. 85 records cover
2400..2484 MHz. Wi-Fi uses the same records for its 14 channels.

One record is twelve bytes, three words. What init puts in them
(the contents are **Known**, specified in `spec/cal_synth_rc.md` 3.6;
the confidence column is about where each byte goes and what it is
for):

| Word | Bits | Content | Goes to | Confidence |
|------|------|---------|---------|------------|
| 0 | [7:0] | VCO tuning-capacitor code found by calibrating at this frequency | block 0x62 register 1 | **Likely** |
| 0 | [15:8] | second VCO setting: bit 7 set, bits 6:4 copied from the block's register 2, low nibble a second calibration result (**Guess**: VCO bias or amplitude code) | block 0x62 register 2 | **Likely** |
| 0 | [23:16] | 0, unused | | **Likely** |
| 0 | [31:24] | 0 after calibration. The tuning-capacitor correction adds its step here as well as to [7:0], so this byte is the net number of steps taken since calibration, modulo 256: a drift counter, not a second copy of the code. | not sent to hardware | **Likely** |
| 1 | [23:16] | integer part of the divider, minus 32 | block 0x63 register 3 | **Likely** |
| 1 | [15:8], [7:0] | fraction of the divider, high and low byte | block 0x63 registers 4 and 5 | **Likely** |
| 1 | [31:24] | 0, unused | | **Likely** |
| 2 | [7:0] | LNA tank capacitor byte for Bluetooth reception: `0x40 | clamp(code - 5, 15, 1)` of the Wi-Fi code of section 3, so the nibble is never 0 and bit 6 is part of the byte | block 0x64 register 4 | **Likely** |
| 2 | [15:8] | second-stage tank capacitor byte for Bluetooth reception, formed the same way | block 0x64 register 7 | **Likely** |
| 2 | [23:16] | copy of I2C 0x66/4 register 5, read once before the fill (**Guess**: kept for diagnostics or to validate restored data) | not sent to hardware | **Likely** |
| 2 | [31:24] | copy of I2C 0x68/3 register 0, read once before the fill (same **Guess**) | not sent to hardware | **Likely** |

The divider word (**Likely**, from the arithmetic of ROM-table entry
60, which the library replaces): the VCO runs at 4/3 of the carrier,
and

    N = (4/3 * (f_MHz + offset/1024)) / crystal_MHz
    word = (N - 32) * 65536, as integer byte, fraction byte, fraction byte

For channel 1 with a 40 MHz crystal: VCO 3216 MHz, N = 80.4, integer
byte 48, fraction 0x6666. One unit of the 24-bit word is
`crystal / 65536` at the VCO: 610 Hz for 40 MHz, 397 Hz for 26 MHz,
366 Hz for 24 MHz; multiply by 3/4 for the carrier (**Known**
arithmetic once the formula is accepted). Subtracting 32 is **Guess**
the divider's fixed minimum count.

Three words per MHz and 85 steps make 255 words, which is why an 8-bit
address is enough and why `3c + 2` for c = 84 is 254 (**Known**
arithmetic).

The strobe on `FSW` bit 9 is **Likely** edge-triggered: the code
always sets it and clears it with two separate writes.

## 2. Load per-channel data

Observed at 0x400da8bc..0x400da992 and 0x400da294..0x400da375.

Input: channel code `c`.

State: a 20-byte channel data image `D[0..19]` kept in RAM, and an
11-entry source map `S[0..10]` filled at init (pending).

1. Read the three memory words `m0, m1, m2` for `c`. Treat them as
   twelve bytes `B[16..27]`, little-endian (`B[16]` is `m0[7:0]`,
   `B[27]` is `m2[31:24]`).
2. Derive the two RX capacitor codes from `m0[7:0]` (section 3).
3. For `i` in 0..10, with `a = S[i]`:
   - `a <= 15`: `D[i]` keeps its previous value
   - `16..19`: `D[i] <-` byte `a - 16` of `m0`
   - `20..23`: `D[i] <-` byte `a - 20` of `m1`
   - `24` and above: `D[i] <-` byte `a mod 4` of `m2`

   (so values above 27 wrap within `m2`; they do not occur in practice).
4. `t <- (D[9] & 0xf0) | first RX code`; `D[9] <- t`;
   `D[10] <- (t & 0xf0) | second RX code`.

   The high nibble of `D[10]` is taken from `D[9]`, not from its own
   previous value. Reproduce as observed.
5. Write `D[0..10]` to the hardware: byte `i` goes to
   `CHD(i div 4)` bits `[8*(i mod 4)+7 : 8*(i mod 4)]`, one
   read-modify-write per byte, in ascending order.

**Meaning (not normative).**

What the sequencer does with the data (**Likely**; this is the content
of the source map `S` and of the step table that init programs):

| Step i | I2C target | Data | `S[i]` | Confidence |
|-------:|------------|------|-------:|------------|
| 0 | block 0x63 reg 0 | constant 0 | 15 | **Likely** |
| 1 | block 0x62 reg 1 | record byte 0: VCO capacitor code | 16 | **Likely** |
| 2 | block 0x62 reg 2 | record byte 1: second VCO setting | 17 | **Likely** |
| 3 | block 0x63 reg 0 | constant 7: open the divider for writing | 0 | **Likely** |
| 4 | block 0x63 reg 3 | record byte 6: divider integer | 22 | **Likely** |
| 5 | block 0x63 reg 5 | record byte 4: divider fraction low | 20 | **Likely** |
| 6 | block 0x63 reg 4 | record byte 5: divider fraction high | 21 | **Likely** |
| 7 | block 0x63 reg 0 | constant 0x17: latch the divider | 1 | **Likely** |
| 8 | block 0x62 reg 0 | constant: restart the loop with the tracking comparator on | 2 | **Likely** |
| 9 | block 0x64 reg 4 | record byte 8: LNA capacitor code | 24 | **Likely** |
| 10 | block 0x64 reg 7 | record byte 9: second-stage capacitor code | 25 | **Likely** |

So `S[i]` is "where step i gets its data byte": 0..15 name one of
sixteen constant bytes held in the sequencer, 16..27 name a byte of the
selected record. This procedure does in software, for the Wi-Fi mode
of the sequencer, what the hardware does by itself in Bluetooth mode:
it resolves each step's source and deposits the byte in channel data
register `i`. Constant steps (source <= 15) keep the value init put
there.

The channel data image has 20 bytes because the sequencer supports up
to 20 steps (**Likely**); 11 are used.

Step 4 of the procedure overrides the low nibbles of bytes 9 and 10:
the record holds the Bluetooth values of the two receive capacitor
codes, and Wi-Fi wants its own (section 3). The high nibbles are other
fields of the same two analogue registers and are kept. Taking the
high nibble of `D[10]` from `D[9]` is **Guess** a slip in the
original; it is harmless when both registers have the same high
nibble, which is the case after init (**Likely**: init writes both
with bit 6 set and nothing else).

## 3. RX capacitor codes from the synthesiser capacitor code

Observed at 0x400d9264..0x400d92bd.

Input: `x`, the synthesiser capacitor code, taken as a 16-bit value
(every caller passes an 8-bit code). Output: two codes, stored as
16-bit values.

- first (LNA): `(24*x - 340) / 227`
- second (VGA): `(23*x + 29) / 207`

Integer division truncating toward zero, then each is clamped to 0..15
by ROM-table entry 11 (`rom_get_data_sat`, called with value, 15, 0).

**Meaning (not normative).**

- **Likely**: the LNA and the stage after it have tuned (LC) loads that
  must resonate at the channel frequency. Their capacitor banks are
  built from the same kind of unit capacitors as the VCO's, so the VCO
  code that calibration found for this frequency already says how far
  this chip's capacitors are from nominal. The two formulas are
  straight-line fits from the 8-bit VCO code to the two 4-bit receive
  codes.
- The constants are fit coefficients, not physical quantities
  (**Guess**): slope 24/227 = 0.106 and offset -340/227 = -1.5 for the
  first, slope 23/207 = 0.111 and offset +29/207 = +0.14 for the
  second. A VCO code of about 14..156 maps onto 0..15.
- For Bluetooth the record stores these codes minus 5, not below 1,
  with bit 6 of the register in the same byte: exactly
  `0x40 | clamp(code - 5, 15, 1)` (`spec/cal_synth_rc.md` 3.5).
  **Likely** Bluetooth receives with a deliberately different tuning.
- Entry 11 is `clamp(value, upper, lower)` (**Known**: read in the
  ROM, it returns `upper` if the value exceeds it, else the larger of
  value and `lower`). The open point about it is settled.

## 4. Tuning-capacitor correction

Observed at 0x400831f8..0x400832e5. Runs from IRAM.

Inputs: channel code `c`; "Wi-Fi channel" flag. Outputs: return value
-1, 0 or +1; the new capacitor code (only meaningful when non-zero is
returned).

1. Read synthesiser I2C register 0, bit 7 (masked read, msb 7, lsb 7).
   If 0, return 0.
2. Read synthesiser I2C register 5 as `s` (masked read, msb 7, lsb 0).
   - bit 1 set: `step = -1`
   - else bit 0 set: `step = +1`
   - else return 0.
3. Modify memory word 0 for `c` (address `3c`): with `w` the value
   read, `lo = (w[7:0] + step) mod 256`,
   `hi = (w[31:24] + step) mod 256`, store
   `(w & 0x00ffff00) | lo | hi << 24`.
4. (merged into step 3)
5. Output capacitor code `lo`.
6. If "Wi-Fi channel": `CHD0[15:8] <- lo` (channel data byte 1).
7. Return `step`.

Register 0 bit 7 and register 5 bits 1:0 are read as "comparator result
valid", "capacitor too high", "capacitor too low". Provisional names.

**Meaning (not normative).** All **Likely**.

- After the PLL has settled, a window comparator on the VCO control
  voltage shows whether the loop is being held near one end of its
  range. Register 0 bit 7 says the comparator is switched on;
  register 5 bit 1 means the capacitor code is too high (step down),
  bit 0 too low (step up). (**Likely**)
- One step per call: the caller re-runs the sequencer and asks again,
  so the code walks toward the centre one unit at a time. (**Likely**)
- Writing the new code into the frequency memory makes the correction
  stick for later visits to this channel and for the hardware-driven
  path. Writing it to channel data byte 1 makes the next software
  trigger use it; byte 1 is the step that writes block 0x62 register 1.
  (**Likely**)
- Word 0 bits [31:24] receive the same step, so they count the net
  drift since calibration (see section 1). (**Likely**)
- "Runs from IRAM": it is also called from the periodic tracking that
  runs with the flash cache possibly disabled. (**Guess**)
- When the flag "Wi-Fi channel" is false the caller is the Bluetooth
  tracking, which must not disturb the Wi-Fi channel data. (**Likely**)

## 5. Frequency-offset correction

Observed at 0x400d9698..0x400d979e.

Inputs: frequency offset (int16_t), crystal select.

State: the correction currently applied, `applied` (int16_t, initially
0); "Wi-Fi channels only" flag.

1. Target correction, as int16_t:
   - crystal select 0: `(9 * offset) >> 2`
   - otherwise: `(27 * offset) >> 3`

   (arithmetic shifts).
2. If target equals `applied`, return.
3. `diff = target - applied`.
4. For each memory entry in the list below: modify it, storing
   `((w & 0x00ffffff) + diff) | (w & 0xff000000)` for the value `w`
   read.

   The sum is not masked to 24 bits before the OR. Reproduce as observed.
5. `applied <- target`.

Entries visited:

- "Wi-Fi channels only" set: the 14 Wi-Fi channels, addresses
  `37 + 15*k` for k = 0..12 (channels 1..13) and 253 (channel 14).
- otherwise: all 85 steps, addresses `3*k + 1` for k = 0..84.

The flag is re-read on every pass of the loop.


**Meaning (not normative).**

- The frequency offset is the crystal's error as seen at the carrier,
  in units of 1/1024 MHz, about 0.98 kHz (**Likely**: ROM-table entry
  60 adds it to `f_MHz * 1024`). Init data can force it: byte 106
  times 8, i.e. steps of about 7.8 kHz (**Likely**).
- The scale factors convert offset units to divider-word units
  (**Known** arithmetic, given the formula in section 1): one offset
  unit is 1302 Hz at the VCO; a divider unit is 610 Hz with a 40 MHz
  crystal, 397 Hz with 26 MHz, 366 Hz with 24 MHz. The exact factors
  would be 2.13, 3.28 and 3.56. The code uses 9/4 = 2.25 for 40 MHz
  and 27/8 = 3.375 for both others: small-integer approximations,
  about 5 % high for 40 MHz, 3 % high for 26 MHz and 5 % low for
  24 MHz. The error is a few percent of an offset that is itself a few
  tens of kHz at most, so it does not matter.
- Only the difference from the correction already applied is added, so
  the stored words always carry the full current correction and the
  procedure can be called at any time. (**Known** from the steps)
- "Wi-Fi channels only": **Likely** set when Bluetooth is not in use;
  init then calibrates and stores only the 14 Wi-Fi frequencies, and
  only those records exist to be corrected. `37 + 15*k` is word 1 of
  channel code `12 + 5*k` (3 * 12 + 1 = 37, 3 * 5 = 15) and 253 is
  word 1 of code 84 (**Known** arithmetic).
- The unmasked sum: the top byte of word 1 is 0 and unused, and the
  24-bit word is at least 48 * 65536, so neither a carry nor a borrow
  can reach it in practice (**Likely**).
- Re-reading the flag on every pass is **Guess** an artefact of how
  the original was compiled, not a design intent; it only matters if
  the flag changes during the loop.

## Open points

- Who fills the source map `S` (init, `spec/init_defaults.md` 7.2).
  The frequency memory: answered, `spec/cal_synth_rc.md` section 3.
- Meaning of the remaining memory bytes and of channel data bytes 0..10.
- The exact behaviour of ROM-table entry 11 is assumed from its
  arguments (value, upper bound, lower bound); to be confirmed in ROM.

**Meaning (not normative), on the open points.** The first two are
answered provisionally in the tables above (**Likely**): init fills the
source map with 15, 16, 17, 0, 22, 20, 21, 1, 2, 24, 25, and the
memory with the per-frequency calibration results. Both are
now specified: the source map in `spec/init_defaults.md` 7.2, the
memory fill in `spec/cal_synth_rc.md` section 3.
The third is settled: entry 11 is a plain clamp (**Known**).
