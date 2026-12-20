# Calibration data block

Target: classic ESP32, ESP-IDF v6.1.1, library pinned in
`ref/esp32/libphy.a.sha256`. Addresses in "Observed at" are in the
reference ELF. Conventions as in `spec/channel_change.md`; register
labels `FSW`, `MRD`, `MWR` as in `spec/synthesiser.md`.

The block is the second argument of `register_chipv7_phy`, public type
`esp_phy_calibration_data_t` (`esp_phy_init.h`): 1904 bytes, written
here as `K[0..1903]`. ESP-IDF keeps it in NVS and hands a RAM copy to
the library; the library reads it, may rewrite it, and returns a value
that tells ESP-IDF whether to store it again.

All multi-byte values in the block are little-endian and are read and
written byte by byte, so the block needs no alignment.

Short names used below:

| Name | What |
|------|------|
| `K` | the block, 1904 bytes |
| `P` | the init data, 128 bytes (`spec/init_data.md`) |
| `S` | the saved calibration block, 196 bytes at 0x3ffb0058 (`spec/state.md`) |
| `flags` | `S[0..3]` as one uint32_t, the calibration-done flags |
| `RFDC` | the RF DC words, uint32_t[34] at 0x3ffb0120 |
| `BBDC` | the baseband DC words, uint32_t[4] at 0x3ffb0218 |

## 1. Layout

| `K` offset | `opaque[]` offset | Size | Content |
|-----------:|------------------:|-----:|---------|
| 0 | (version) | 4 | format version, always the bytes ff 12 00 00 (0x000012ff) |
| 4 | (mac) | 6 | station MAC address, written by the caller, never by the library |
| 10 | 0 | 2 | not read or written, but covered by the checksum |
| 12 | 2 | 1020 | frequency memory image: 85 records of 12 bytes; record `c` (0..84) is three uint32_t at `K[12 + 12c + 4k]`, `k` = 0..2 |
| 1032 | 1022 | 4 | not read or written, but covered by the checksum |
| 1036 | 1026 | 196 | image of `S`, byte for byte (section 1.1) |
| 1232 | 1222 | 136 | image of `RFDC[0..33]`, each word little-endian |
| 1368 | 1358 | 16 | image of `BBDC[0..3]`, each word little-endian |
| 1384 | 1374 | 4 | checksum, uint32_t (section 2) |
| 1388 | 1378 | 516 | never read or written by the library, not covered by the checksum |

In hexadecimal: records at 0x00c, `S` at 0x40c, `RFDC` at 0x4d0, `BBDC` at
0x558, checksum at 0x568, end of the used part 0x56c.

A block written by the original keeps, in the three unused areas,
whatever the caller's buffer held. ESP-IDF allocates the buffer with
`calloc` and then loads the NVS blob over it, so these bytes are zero
on a first calibration and are carried along unchanged afterwards.

**Meaning (not normative).**

- The version value 0x12ff is the one `phy_get_rf_cal_version` returns
  (**Known**: that function, observed at 0x400d355c..0x400d3563, loads
  the constant 0x000012ff and returns it; it reads no state).
- 1388 used bytes out of 1904: the public structure is larger than
  this library version needs (**Known** arithmetic). **Guess**: the
  size is shared with other chips or older versions.
- The frequency memory image is the content of the hardware's
  frequency memory (`spec/synthesiser.md` section 1): per 1 MHz step
  the synthesiser capacitor code, divider word and Bluetooth RX tank
  codes that init computed. Restoring it avoids the slowest part of
  calibration, the VCO calibration at 85 frequencies (**Likely**).
- The two 2- and 4-byte holes (10..11, 1032..1035) are **Guess**
  alignment left-overs of an older layout in which each part started
  on a 12-byte record boundary: 12 = "record -1", and 1036 = 12 + 1024.

### 1.1 The image of `S` (`K[1036..1231]`)

`K[1036 + i]` = `S[i]`. The whole of `S` goes both ways, including the
run-time fields. Offsets are offsets in `S`; add 1036 for `K`. Fields
already in `spec/state.md` keep the meaning given there; the others are
listed so that the table covers all 196 bytes.

| Offset | Type | Content | In `spec/state.md` |
|-------:|------|---------|:---:|
| 0 | uint32_t | calibration-done flags (section 3.2) | yes |
| 4 | int16_t[4] | target power backoff anchors | yes |
| 12 | uint16_t[5][4] | TX DC table | yes |
| 52 | uint16_t[2] | TX IQ words | yes |
| 56 | uint16_t[4] | RX IQ words | yes |
| 64 | uint8_t[12] | TX capacitor values | yes |
| 76 | uint16_t | IQ word of the loopback TX IQ calibration, in the TX IQ format | no |
| 78 | int16_t | RX noise floor | yes |
| 80 | uint8_t | RC calibration code | no |
| 81 | int8_t | current channel | yes |
| 82 | uint8_t | 40 MHz mode flag | yes |
| 83 | int8_t | current bandwidth configuration | yes |
| 84 | uint8_t[4] | filter capacitor codes | yes |
| 88 | uint8_t[2] | Bluetooth filter capacitor codes | no |
| 90 | uint8_t[6] | calibrated target power per level | yes |
| 96 | int8_t[4][6] | TX attenuation | yes |
| 120 | uint8_t[9] | Bluetooth PA gain codes: eight used (120..127, `spec/init_baseband.md` 4.3); byte 128 is storage only | no |
| 129 | int8_t[9] | Bluetooth digital attenuations: eight used (129..136); byte 137 is storage only | no |
| 138 | uint8_t | Bluetooth TX power attenuation | no |
| 139 | int8_t[5] | Bluetooth attenuation deltas: 139 the reference entry (never written), 140..142 for channels 1, 3, 11, 143 a copy of 142 | no |
| 144 | uint16_t | Bluetooth baseband gain | no |
| 146 | uint16_t[3] | Bluetooth TX IQ words | no |
| 152 | uint16_t[3][4] | Bluetooth TX DC table | no |
| 176 | uint8_t | RX gain maximum | yes |
| 177 | uint8_t | Bluetooth RX gain maximum | no |
| 178 | int16_t | smoothed noise estimate | yes |
| 180 | int16_t | tracking: error accumulator | yes |
| 182 | int16_t | accumulated attenuation correction | yes |
| 184 | int8_t | tracking: correction power | yes |
| 185 | int8_t | tracking: second running total | yes |
| 186 | uint8_t[2] | no reader or writer found | no |
| 188 | uint16_t[2] | calibrated analogue gain | yes |
| 192 | uint8_t | temperature code at calibration (`spec/cal_tx_power.md` 4.1) | no |
| 193 | int8_t | supply correction, 0.25 dB, 0 or negative | no |
| 194 | uint16_t | supply reading (mean ADC code) | no |

**Meaning (not normative).** Offsets and types of the rows marked "no"
are **Known** (layout); their contents are **Likely** for 80, 88,
177, 192 (each is written by the calibration step that the
description names) and **Guess** for 120, 129 (no specified procedure
reads them; a Wi-Fi-only reimplementation has to carry them through
unchanged, nothing more). **Known** since their calibrations were
specified: 76 is written by the loopback TX IQ calibration
(`spec/cal_tx_dc_iq.md` 8) and read by the RX IQ calibration
(`spec/cal_rx.md` 4.7 step 4); 146 and 152 are written by the
Bluetooth TX IQ and TX DC calibrations (`spec/cal_tx_dc_iq.md` 9
and 4); 138, 140..143 and 144 by the Bluetooth TX power calibration
(`spec/cal_bt_tx.md` 2.1). 138, 146 and 152 are compared in section
5 the same way as their Wi-Fi counterparts.

## 2. Checksum and stamp

Observed at 0x400db438..0x400db4fe. Arguments: `check` (only the low
8 bits are used), the block `K`, the init data `P`. No hardware access,
no library state read or written.

1. Write `K[0] <- 0xff`, `K[1] <- 0x12`, `K[2] <- 0`, `K[3] <- 0`. This
   happens in both forms, before anything is summed.
2. `sum` = the 32-bit wrapping sum of the 346 little-endian uint32_t
   words `K[0..1383]` (the version just written, the MAC, and
   everything up to the checksum field), plus the 32 little-endian
   uint32_t words `P[0..127]`.
3. `c = ~sum` (all 32 bits inverted).
4. If `check` (low 8 bits) is not zero: return 1 when `c` differs from
   the little-endian uint32_t at `K[1384..1387]`, else 0. `K[1384..1387]`
   is not written.
5. Otherwise: write `c` to `K[1384..1387]`, low byte first, and return 0.

These are the only validity checks the library makes on the block.
There is no magic number, no length, no flag byte, and neither the
version nor the MAC is compared with anything:

- the version bytes are overwritten before the sum, so a block with a
  different version field passes if the rest fits (ESP-IDF checks the
  version itself, from a separate NVS key, before it calls the library);
- the MAC takes part only through the sum. ESP-IDF writes the chip's
  station MAC into `K[4..9]` before the call, so a block from another
  chip fails the checksum;
- all 128 bytes of `P` take part, including the ones the library never
  uses otherwise. A block is valid only together with the init data it
  was stamped with.

The contents of `S`, `RFDC`, `BBDC` and the records are not range
checked. In particular the stored current channel is used as it is
(section 6, step 14).

**Meaning (not normative).**

- A plain complement-of-sum: any single changed byte in `K[4..1383]` or
  in `P` is detected, reordered words are not (**Known** arithmetic).
- Including `P` makes every change of board parameters (TX power
  table, country limits, crystal selection) force a full calibration
  (**Known** from the logic; **Likely** intended, since the calibrated
  target powers depend on them). One consequence in ESP-IDF: with
  `CONFIG_ESP_PHY_REDUCE_TX_POWER` the init data is altered after a
  brownout reset, so that boot calibrates in full (**Likely**).
- Step 1 running in the checking form too means the caller's version
  field is always 0x12ff after the call, whatever it held (**Known**).
- ESP-IDF side (**Known**, `phy_init.c`): NVS keys `cal_version`
  (`phy_get_rf_cal_version() & ~BIT(16)` = 0x12ff = 4863), `cal_mac`
  (station MAC) and `cal_data` (the 1904 bytes). If the version or
  MAC key does not match, or the blob has the wrong length, the load
  fails and ESP-IDF calls the library with full calibration on a
  zero-filled block.

## 3. Copy-in

### 3.1 State restore

Observed at 0x400d3310..0x400d33b1. Argument: `K`. No hardware access.
In this order:

1. `S[0..195] <- K[1036..1231]` (stored as 49 words, each assembled
   from four bytes low byte first; on the ESP32 this is a byte copy).
2. `RFDC[i] <-` little-endian uint32_t at `K[1232 + 4i]`, `i` = 0..33.
3. `BBDC[i] <-` little-endian uint32_t at `K[1368 + 4i]`, `i` = 0..3.

Nothing else is written. The frequency memory image is not touched
here.

### 3.2 Frequency memory restore

Observed at 0x400d9834..0x400d98cd. Argument: a pointer `R` to the first
record; the entry point passes `K + 12`.

1. Read `flags`. If `(flags & 0x18) != 0x10` (bit 4 clear, or bit 3
   set), return: nothing is read from the block and no register is
   touched.
2. Read the "Wi-Fi channels only" flag (0x3ffb02a7). `n` = 14 if it is
   not zero, else 85. `n` is decided once; the flag is read again in
   each pass of the loop to choose the record.
3. For `i` = 0, 1, ..., `n - 1`, the record number `c` is:
   - flag zero: `c = i`;
   - flag not zero and `i <= 12`: `c = 12 + 5i` (12, 17, ..., 72);
   - flag not zero and `i > 12`: `c = 84`.

   Take the three little-endian uint32_t `w0, w1, w2` at
   `R[12c + 0]`, `R[12c + 4]`, `R[12c + 8]` and store the record
   (3.3) with number `c`.
4. `flags <- flags | 8` (read again, OR, store).

### 3.3 Store one frequency memory record

Observed at 0x400d97b4..0x400d9822. Arguments: record number `c` (low
8 bits) and a pointer to three words. `a = (3c) & 0xff`. For `k` = 0, 1, 2:

1. Read `FSW` through `esp_dport_access_reg_read`; write
   `FSW <- (value & 0xffffff00) | a`.
2. Write `MWR <- w[k]`.
3. Read `FSW` through `esp_dport_access_reg_read`; write
   `FSW <- value | 0x200`.
4. Read `FSW` through `esp_dport_access_reg_read`; write
   `FSW <- value & 0xfffffdff`.
5. `a <- (a + 1) & 0xff`.

That is 7 accesses per word, 21 per record: 1785 for 85 records, 294
for 14. No critical section is taken here and no delay is made.

**Meaning (not normative).**

- 3.1 puts back everything calibration produced, and with it the
  run-time fields of `S` as they were when the block was written
  (current channel, bandwidth configuration, tracking accumulators,
  smoothed noise). **Likely** not deliberate for the run-time fields:
  the block is simply copied whole.
- 3.2 step 1: bit 4 says "the stored records are calibrated", bit 3
  says "the hardware memory already holds them" (**Likely**; see the
  flag notes in `spec/state.md`). The entry point clears bit 3
  before calling, so in practice the test is on bit 4 only.
- The 14 records of the Wi-Fi-only form are 2412, 2417, ..., 2472 and
  2484 MHz: channels 1..14 (**Known** arithmetic: record `c` is
  2400 + `c` MHz). The flag is set by firmware that never uses
  Bluetooth, to shorten calibration and restore (**Likely**).
- 3.3 is the "store" form of `spec/synthesiser.md` section 1 with a
  select in front (**Known** by comparison).

## 4. Copy-out

Observed at 0x400d33e0..0x400d3554. Argument: `K`. In this order:

1. Read the "Wi-Fi channels only" flag (0x3ffb02a7). `n` = 14 if it is
   not zero, else 85; decided once. The flag is read again before
   every pass after the first, to choose the record.
2. For `i` = 0, 1, ..., `n - 1` choose the record number `c` exactly
   as in 3.2 step 3. `a = (3c) & 0xff`. For `k` = 0, 1, 2:
   1. read `FSW` through `esp_dport_access_reg_read`; write
      `FSW <- (value & 0xffffff00) | a`;
   2. read `MRD` through `esp_dport_access_reg_read`;
   3. write that value, low byte first, to `K[12 + 12c + 4k .. + 3]`;
   4. `a <- (a + 1) & 0xff`.
3. `K[1036..1231] <- S[0..195]`.
4. `K[1232 + 4i ..] <- RFDC[i]`, low byte first, `i` = 0..33.
5. `K[1368 + 4i ..] <- BBDC[i]`, low byte first, `i` = 0..3.

Three accesses per word: 765 for 85 records, 126 for 14. No critical
section, no delay. Library state is only read.

With the Wi-Fi-only flag set, the 71 records that are not visited keep
whatever `K` held before. The version, MAC and checksum are not
written here; the entry point stamps the block afterwards (section 6,
step 12).

**Meaning (not normative).**

- The records are read back from the hardware rather than from a RAM
  copy because the hardware memory is the only place they exist; the
  capacitor tracking of `spec/tx_tracking.md` modifies them there
  (**Known** from that spec; the read-back itself is **Known**).
- Oddity: a block written with the Wi-Fi-only flag set and later
  restored with the flag clear feeds 71 unwritten records into the
  hardware (zeros on a first calibration). Nothing guards against it
  (**Known** from the logic).

## 5. Comparison of old and new calibration

Observed at 0x400d37d0..0x400d3ac6. Arguments: `K`, a 196-byte buffer
`O` laid out like `S`, and a selector (low 8 bits). No hardware
access.

Selector zero ("take a copy"): `O[0..195] <- K[1036..1231]` with
`memcpy`; return 0.

Selector not zero ("compare"): `K` is not used. Count, in a 16-bit
counter starting at 0, every item below for which
`|old - new| >= 5`, where "old" comes from `O` and "new" from `S` at
the same offset; return the count. The absolute value is taken through
ROM-table entry 80. The order does not matter for the result; the
original's order is the order of the table.

| Offsets in `S` | Items | How old and new are compared |
|----------------|------:|------------------------------|
| 12, 14, 20, 22, 28, 30, 36, 38, 44, 46 | 10 | uint16_t, as unsigned values |
| 152, 154, 160, 162, 168, 170 | 6 | uint16_t, as unsigned values |
| 52, 54 | 4 | uint16_t split in two parts (below); each part is one item |
| 56, 58, 60, 62 | 8 | the same split |
| 146, 148, 150 | 6 | the same split |
| 96..119 | 24 | int8_t, as signed values |
| 138 | 1 | uint8_t, as unsigned values |
| 64..72 | 9 | uint8_t, as unsigned values |

The split of a 16-bit word `w`: first part = bits [10:6] as a 5-bit
two's-complement number (-16..15), second part = bits [5:0] as a 6-bit
two's-complement number (-32..31). Bits [15:11] are ignored. The first
parts are compared with each other, then the second parts.

Oddities, reproduced as observed:

- of each row of four in the two DC tables only the first two entries
  are compared;
- only the first nine of the twelve TX capacitor values are compared;
- the maximum count is 68.

**Meaning (not normative).**

- This decides whether a fresh calibration is "different enough" from
  the stored one to be worth writing to flash again (**Known** from
  how ESP-IDF uses the return value, section 6). The threshold of 5
  is in each field's own unit.
- The two-part words are I/Q imbalance corrections: a 5-bit and a
  6-bit signed field, **Guess** gain and phase.
- The offsets at 138, 146 and 152 are the Bluetooth counterparts of
  the Wi-Fi fields (**Likely**), so on a Wi-Fi-only reimplementation
  that never changes them they never count.
- Comparing two of four DC entries per row and nine of twelve
  capacitor values is **Guess** a left-over from smaller tables.

## 6. The entry point: mode, decisions, return value

`int register_chipv7_phy(const esp_phy_init_data_t *init_data, esp_phy_calibration_data_t *cal_data, esp_phy_calibration_mode_t cal_mode)`

Observed at 0x400d3f24..0x400d41d6. Only what concerns the block is
specified step-exactly here. The procedures called in steps 3, 4, 9
and 14..16 belong to the init specification and are named by address.

`mode` = `cal_mode & 0xff` (a value of 0x101 behaves as 1).

1. Plain read of 0x60033c00; the value is discarded. (This comes
   first, before any test.)
2. If `init_data` is a null pointer, or the re-entry byte
   (0x3ffb0042) is 1: call `phy_wakeup_init()` and return 0. The block
   is not looked at.
3. Initialised flag (0x3ffb0044) <- 1; "keep hardware switching off"
   (0x3ffb0043) <- 1. If the re-entry byte is 0: call the ROM-table
   install (0x400d309c) and the procedure at 0x400d3e04.
4. Call `phy_dis_hw_set_freq()`. Read `FSW` through
   `esp_dport_access_reg_read`, write `FSW <- value & 0xfffffeff`. Call
   the procedure at 0x40081ba0.
5. Read the re-entry byte again. If it is not 0 (it is then neither 0
   nor 1): go to "Other re-entry values" below. Otherwise continue.
6. `F` = result of the checksum procedure (section 2) in its checking
   form on `cal_data` and `init_data`. This also rewrites `K[0..3]`.
7. Decide:

   | `mode` | `F` | restore `L` | calibrate-and-store `C` | `mode` afterwards |
   |-------:|:---:|:---:|:---:|:---:|
   | 0 | 0 | 1 | 1 | 0 |
   | 1 | 0 | 1 | 0 | 1 |
   | 2..255 | 0 | 0 | 1 | unchanged |
   | 0 or 1 | 1 | 0 | 1 | 2 |
   | 2..255 | 1 | 0 | 1 | unchanged |

8. If `F` = 0 and `C` = 1: take a copy of the stored values (section 5,
   selector zero) into a local 196-byte buffer `O`, then
   `flags <- 0` (32-bit store).
9. Parse the init data (`spec/init_data.md`, 0x400d2d8c). Then the
   uint16_t at 0x3ffb0252 <- 0x138 if board parameter byte 51 is 1,
   else 0x120; `Pmax` (0x3ffb0002) <- board parameter byte 14.
10. If `L` = 1 (and the re-entry byte is still 0): state restore
    (3.1) from `cal_data`.
11. If the re-entry byte is 0: `old` = `flags`; store
    `flags <- old & 0xfffeddd7` (clears bits 3, 5, 9, 13, 16). Then,
    by `mode` (as left by step 7):
    - 0: `flags <- 0x00200008` (the whole word);
    - 2..255: `flags <- 0x00000008` (the whole word);
    - 1 and `old` bit 4 set: frequency memory restore (3.2) with
      `cal_data + 12`, which writes all records and sets bit 3;
    - 1 and `old` bit 4 clear: `flags <- (old & 0xfffeddd7) | 8`.
12. Call RF init (0x400daa94), then baseband init (0x400d2b40). These
    calibrate whatever the flags leave undone.
13. If the re-entry byte is 0 and `C` = 1:
    1. if `F` = 0: `n` = comparison (section 5, selector 1) of `O`
       with `S`; `ret` = 1 if `n` is not 0, else 0. If `F` = 1 no
       comparison is made and `ret` = 1;
    2. copy-out (section 4) into `cal_data`;
    3. checksum procedure in its writing form on `cal_data` and
       `init_data` (stamps version and checksum).

    Otherwise `ret` = `F`, which is 0 here (`C` = 0 only when `F` = 0).
14. If `L` = 1: call `chip_v7_set_chan_nomac(c, 10)` with `c` = the
    current channel `S[81]`, sign-extended from 8 bits. Then, whether
    or not `L` is set: if board parameter byte 78 is not 0, call the
    procedure at 0x400db160 with argument 0.
15. Call ROM-table entry 38 with (99, 0, 0): one internal-I2C read of
    block 0x63, host 0, register 0; the value is discarded.
16. If the re-entry byte is 0: call the procedure at 0x40083aec and
    store the low byte of its result at 0x3ffb02a1, then at
    0x3ffb02a0.
17. Initialised flag <- 0; "keep hardware switching off" <- 0;
    re-entry byte <- 1. Call `phy_en_hw_set_freq()`, then
    `enable_wifi_agc()`. If the byte at 0x3ffb0039 is not 0: read
    0x3ff5c080 through `esp_dport_access_reg_read` and write it back
    with bits 7:6 set (`| 0xc0`).
18. Return `ret`.

Other re-entry values (step 5 found a value other than 0 and 1; this
cannot happen unless something outside this procedure writes the
byte): `L` = 1 if `mode < 2` else 0; do step 12; `ret` = 0; nothing
of steps 6..11 and 13 is done; continue at step 14, skipping step 16.
(The code has two more branches here that need the re-entry byte to
change value during the call; they are unreachable and not specified.)

### 6.1 Summary by case

| `mode` | checksum | what happens to the block | `flags` entering RF init | return |
|-------:|----------|---------------------------|--------------------------|--------|
| 0 partial | good | restored to state; state recalibrated; compared; block rewritten and stamped | 0x00200008 | 1 if the comparison counted anything, else 0 |
| 1 none | good | restored to state; records written to the hardware if stored bit 4 is set; block not written except `K[0..3]` | stored flags with bits 3, 5, 9, 13, 16 cleared, then bit 3 set | 0 |
| 2 full (and 3..255) | good | not restored; calibrated from the state as it is; compared with the stored values; block rewritten and stamped | 0x00000008 | 1 if the comparison counted anything, else 0 |
| any | bad | not restored; calibrated; block rewritten and stamped | 0x00000008 | 1 |

"Not restored" means `S`, `RFDC` and `BBDC` keep what they held on
entry (all zero after a reset, apart from `flags`, which step 11 sets).

### 6.2 What a reimplementation must reproduce

For a block written by the original to be accepted:

- section 2 exactly, including that `K[0..3]` are forced before the
  sum and that the caller's MAC and all of `P` are summed;
- section 3.1's three areas at their offsets, and the layout of `S`
  inside the image for every field it uses;
- the records, written to the hardware as in 3.3, when stored bit 4 is
  set and the mode is 1;
- the stored `flags` word: in mode 1 each bit that is still set
  after step 11 means "this result is in the block, do not redo it".

For a block written by a reimplementation to be accepted by the
original:

- the same checksum and stamp;
- all three state images filled, and all 85 records read back from
  the hardware (14 when Wi-Fi-only);
- a flag bit set only when the data that bit vouches for is present
  and usable by the original, because in mode 1 the original skips
  the corresponding calibration. In mode 0 the original discards the
  stored flags (step 11) and keeps only what bits 3 and 21 stand for.
- the 516 bytes after the checksum and the two holes left as found.

A standalone implementation may hold the 196 bytes in any internal
form, but what it writes at `K[1036..1231]` must be this layout.

**Meaning (not normative).**

- The return value 1 is `ESP_CAL_DATA_CHECK_FAIL` (**Known**,
  `esp_private/phy.h`). ESP-IDF stores the block to NVS when the mode
  it passed was not "none" and either its own load had failed or the
  library returned 1 (**Known**, `phy_init.c`). It does not call the
  library a second time. With mode "none" and a bad checksum the
  library calibrates in full and returns 1, but ESP-IDF does not store
  the result, so every such boot calibrates again (**Known** from the
  two sources together).
- `flags` is a set of "done" bits: a calibration step runs when
  its bit is clear and sets the bit afterwards (**Likely**; seen as
  "test bit, work, set bit" at 0x400d7908 for bit 23, 0x400d2870 for
  bit 14, 0x400d86f4 for bit 20, 0x400d8ce0 for bit 22, 0x400d2b40
  for bit 16, 0x400d1330 for bit 10, and for bit 4 in the three
  frequency procedures at 0x400d9a78, 0x400da9c4, 0x400daf0c). So:
  - full: only bit 3 set, "do not load records from the block";
    everything is calibrated;
  - partial: bits 3 and 21 set. Everything is calibrated again except
    what bit 21 guards (`spec/state.md`: the noise floor
    measurement), starting from the restored values. "Partial" in
    this library version is therefore almost a full calibration
    (**Likely**);
  - none: all stored results are trusted. Bits 5, 9, 13 and 16 are
    cleared because they stand for register programming that is lost
    at power-down, not for measurements (**Likely**; bit 13 is the
    hardware channel sequencer, bit 9 the RX gain table, bit 16 a
    baseband init step). Bit 3 is cleared so that the records are
    loaded.
- Step 8's `flags <- 0` is overwritten in every path before anything
  acts on it (by the restore in mode 0, by step 11's whole-word store
  otherwise); it has no observable effect (**Known** from the logic).
- Step 14: 10 as the second argument of `chip_v7_set_chan_nomac` is the
  "keep the bandwidth" form (`spec/channel_change.md`). After a
  restore the radio is tuned to the channel the block remembers
  (**Known**). The channel in a block written by the original is the
  one calibration last tuned to, since the copy-out comes before this
  step.
- Step 9's two stores: 0x3ffb0252 is the detector offset `O` of
  `spec/tx_tracking.md` (0x120 = 72.0, 0x138 = 78.0 in 0.25 units,
  **Likely**), chosen by the power-detector option; `Pmax` becomes
  the first entry of the target power table.
- Step 16: the temperature sensor code at init, the reference of
  `spec/tx_tracking.md` (**Likely**).
- Step 17's last part is what `phy_wifi_enable_set` does
  (`spec/interface.md`), applied when Wi-Fi was declared disabled
  before init (**Likely**).

## State

All of these are global symbols in the original (upper-case type
letter in `symbols.txt`); none is file-local.

| Address | Type | Size | Meaning | Use here |
|---------|------|-----:|---------|----------|
| 0x3ffb0058 | 196 bytes | 196 | saved calibration block `S` | read 3.2, 4, 5, 6; written 3.1, 3.2, 6 |
| 0x3ffb0120 | uint32_t[34] | 136 | RF DC words | written 3.1; read 4 |
| 0x3ffb0218 | uint32_t[4] | 16 | baseband DC words | written 3.1; read 4 |
| 0x3ffb02a7 | uint8_t | 1 | Wi-Fi channels only | read 3.2, 4 |
| 0x3ffb0042 | uint8_t | 1 | re-entry | read and written 6 |
| 0x3ffb0044 | uint8_t | 1 | initialised | written 6 |
| 0x3ffb0043 | uint8_t | 1 | keep hardware switching off | written 6 |
| 0x3ffb0002 | int8_t | 1 | maximum TX power `Pmax` (initial value 78) | written 6 |
| 0x3ffb0252 | uint16_t | 2 | detector offset `O` (`spec/tx_tracking.md`) | written 6 |
| 0x3ffb02a1 | uint8_t | 1 | reference temperature code (`spec/tx_tracking.md`) | written 6 |
| 0x3ffb02a0 | uint8_t | 1 | last temperature code of the Bluetooth TX power tracking; set to the reference code at init (`spec/init_entry.md` 8) | written 6 |
| 0x3ffb0039 | uint8_t | 1 | init option (`spec/runtime.md`) | read 6 |
| 0x3ffb01a8 | 94 bytes | 94 | board parameter block, bytes 14, 51, 78 | read 6 |
| 0x3ffb0034 | pointer | 4 | `g_phyFuns` | read 5, 6 |

## Open points

- Which calibration step each flag bit guards, bit by bit, and which
  fields of `S` each step fills: belongs to the init specification
  (0x400daa94, 0x400d2b40). Until then the flag notes above are
  **Likely**, and a reimplementation that writes blocks for the
  original cannot yet know which bits it may set.
- Contents of the rows of 1.1 not covered by `spec/state.md`.
- A block produced by the original on real hardware has not been
  examined; everything here is from the code and the emulator.
