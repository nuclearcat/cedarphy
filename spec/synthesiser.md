# Synthesiser: frequency memory and retune helpers

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF. Conventions as in
`spec/channel_change.md`.

Status: the four helpers used by a channel change are specified. How
the frequency memory is first filled belongs to initialisation and is
pending.

## Registers

| Label | Address | Use |
|-------|---------|-----|
| `FSW`  | 0x3ff4e0c4 | [7:0] memory address / channel code; bit 9 memory write strobe; other fields in `spec/channel_change.md` |
| `MRD`  | 0x3ff4e0c0 | frequency memory read data at address `FSW[7:0]` |
| `MWR`  | 0x3ff4e148 | frequency memory write data |
| `CHD0..CHD4` | 0x3ff4e130, +4, +8, +0xc, +0x10 | channel data bytes 0..19, little-endian, four per register |

Internal I2C (through ROM-table entry 41, masked read, arguments block,
host, register, msb, lsb): block 0x62 on host 1 is the synthesiser.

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
| 0 | [31:24] | second copy of the capacitor code; stepped together with [7:0] |
| 1 | [23:0]  | synthesiser frequency word (fractional divider); the frequency-offset correction adds to it |
| 1 | [31:24] | kept unchanged by the correction |
| 0..2 | all | twelve bytes from which the channel data bytes are taken (section 2) |

The rest is unknown until the init path that fills the memory is read.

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

## 3. RX capacitor codes from the synthesiser capacitor code

Observed at 0x400d9264..0x400d92bd.

Input: `x`, the 8-bit synthesiser capacitor code. Output: two codes.

- first (LNA): `(24*x - 340) / 227`
- second (VGA): `(23*x + 29) / 207`

Integer division truncating toward zero, then each is clamped to 0..15
by ROM-table entry 11 (`rom_get_data_sat`, called with value, 15, 0).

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

## Open points

- Who fills the source map `S` and the frequency memory (init).
- Meaning of the remaining memory bytes and of channel data bytes 0..10.
- The exact behaviour of ROM-table entry 11 is assumed from its
  arguments (value, upper bound, lower bound); to be confirmed in ROM.
