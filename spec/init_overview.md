# Initialisation: overview and map

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`. Conventions and register labels as in
`spec/channel_change.md`, `spec/synthesiser.md` and `spec/state.md`.

This file is a **map**, not a step-exact specification. It covers

- `int register_chipv7_phy(const esp_phy_init_data_t *init_data, esp_phy_calibration_data_t *cal_data, esp_phy_calibration_mode_t cal_mode)`,
  observed at 0x400d3f24..0x400d41d6;
- `void phy_wakeup_init(void)`, observed at 0x40081ccc..0x40081d91;
- `void phy_close_rf(void)`, observed at 0x40080948..0x400809c9;

and everything they reach. It says what the parts are, in which order
they run, what decides whether each runs, and how the whole is divided
into units that later sessions specify one at a time. Section 1 (the
top-level sequence and its return value) is exact enough to implement
the control flow; inside the units only the outline is given.

How the numbers were obtained: `analysis/closure.py` for the
static reachable set (153 functions, 36891 bytes for the three entry
points), and runs of the original in the project emulator in which
every register access, I2C access and called function was attributed
to a unit (section 7). The static closure does not see calls that ROM
code makes back into replaced table entries; the emulator runs add
those (two more library functions, at 0x400d6744 and 0x400d6a00).

## Contents

1. Top-level sequence of `register_chipv7_phy`
2. The calibration-done flags
3. The two halves of phase 7 in order
4. Units
5. What runs with valid stored calibration data
6. `phy_wakeup_init` and `phy_close_rf`
7. Emulator notes
8. State
9. Open points

## 1. Top-level sequence of `register_chipv7_phy`

Inputs: `init` (pointer to 128 bytes), `cal` (pointer to the 1904-byte
calibration structure, treated as a plain byte array from its first
byte, i.e. including the version and MAC fields), `mode` (low 8 bits
used: 0 partial, 1 none, 2 or more full).

Local values used below:

- `chk`: 1 when the stored data failed the container check, else 0;
- `use_stored`: 1 when stored results are to be used;
- `calibrate`: 1 when results are to be exported afterwards;
- `ref`: a 196-byte local copy of the stored saved block.

| Phase | Observed at | What it does | Runs when |
|------:|-------------|--------------|-----------|
| 0 | 0x400d3f24..0x400d3f45 | One plain load of 0x60033c00 (value unused). If `init` is NULL or the re-entry flag is 1: call `phy_wakeup_init()` and return 0. | always |
| 1 | 0x400d3f48..0x400d3f64 | "Initialised" flag (0x3ffb0044) and "keep hardware switching off" flag (0x3ffb0043) set to 1. If the re-entry flag is 0: install the ROM table replacements (0x400d309c, `spec/rom_table.md`), then reset the RF digital part (unit 2, 0x400d3e04). | always; the two calls only while the re-entry flag is 0 |
| 2 | 0x400d3f67..0x400d3f87 | `phy_dis_hw_set_freq()`; `FSW` bit 8 <- 0 (one read-modify-write); reset of the internal I2C masters (unit 2, 0x40081ba0). | always |
| 3 | 0x400d3f8a..0x400d3fde, 0x400d418c..0x400d41a1 | Container check and mode decision, below. | re-entry flag 0 |
| 4 | 0x400d3fe0..0x400d4026 | Parse the init data (`spec/init_data.md`). Power-detector offset constant (0x3ffb0252) <- 0x138 if board parameter offset 51 is 1, else 0x120. `Pmax` (0x3ffb0002) <- board parameter offset 14. | re-entry flag 0 |
| 5 | 0x400d4029..0x400d403d | Restore from `cal`: saved block (49 words from byte 0x40c), RF DC table (34 words from 0x4d0), baseband DC table (4 words from 0x558). Words are assembled from bytes, least significant first. | `use_stored` |
| 6 | 0x400d4040..0x400d4067, 0x400d41a4..0x400d41aa, 0x400d41d1 | Adjust the calibration-done flags and, in mode 1, reload the frequency memory, below. | re-entry flag 0 |
| 7 | 0x400d406a..0x400d4073 | RF half (0x400daa94), then baseband half (0x400d2b40). Section 3. | always |
| 8 | 0x400d4076..0x400d40ad | If `chk` is 0: compare `ref` with the new saved block (0x400d37d0 with its third argument 1); result `ret` = 1 if any item differs by more than 4, else 0. If `chk` is 1: `ret` = 1. Then export to `cal` (0x400d33e0) and write the checksum (0x400db438 with first argument 0). | `calibrate` |
| 9 | 0x400d40e6..0x400d410b | If `use_stored`: `chip_v7_set_chan_nomac(current channel, 10)` (saved block offset 81, sign-extended; 10 means "keep the bandwidth", `spec/channel_change.md` 1 step 5). Then, if the forced frequency offset is enabled (board parameter offset 78 non-zero): apply the frequency offset (0x400db160, unit 14) with argument 0. | re-entry flag not 1 |
| 10 | 0x400d410e..0x400d411a | One read of internal I2C block 0x63, host 0, register 0 through ROM-table entry 38; the value is discarded. | always |
| 11 | 0x400d411d..0x400d413f | Read the temperature code (`spec/tx_tracking.md` 6) and store it in 0x3ffb02a1 and 0x3ffb02a0. | re-entry flag 0 |
| 12 | 0x400d4142..0x400d418a | 0x3ffb0044 <- 0, 0x3ffb0043 <- 0, re-entry flag <- 1. `phy_en_hw_set_freq()`. `enable_wifi_agc()`. If the Wi-Fi-disabled option (0x3ffb0039, `spec/runtime.md` 7.2) is non-zero: 0x3ff5c080 <- value OR 0xc0 (one read-modify-write). Return `ret`. | always |

Phase 3 in detail (re-entry flag 0):

1. `chk` = container check of `cal` against `init` (0x400db438, first
   argument 1): it first writes the four bytes ff 12 00 00 to
   `cal[0..3]` (the value 4863 that `phy_get_rf_cal_version` returns),
   then sums 346 little-endian words of `cal` (bytes 0..0x567) and the
   32 words of `init`, inverts the sum, and compares it with the word
   at `cal` bytes 0x568..0x56b. `chk` = 1 on a mismatch.
2. `use_stored` = 1 if `mode < 2`, else 0.
3. If `use_stored` and `chk`: `use_stored` <- 0, `mode` <- 2,
   `calibrate` <- 1 (fall back to full calibration).
   Otherwise `calibrate` = 1 if `mode != 1`, else 0.
4. If `chk` is 0 and `calibrate` is 1: `ref` <- the 196 bytes at `cal`
   byte 0x40c (0x400d37d0 with third argument 0, a `memcpy`), and the
   calibration-done flags word (saved block offset 0) <- 0.

Phase 6 in detail (re-entry flag 0). `f` is the flags word as it is
after phase 5:

1. flags <- `f AND 0xfffeddd7` (bits 3, 5, 9, 13 and 16 cleared).
2. Then by `mode`:
   - 0 (partial): flags <- 0x00200008. The whole word is replaced.
   - 2 or more (full): flags <- 0x00000008. The whole word is replaced.
   - 1 (none): if bit 4 of `f` is set, reload the frequency memory
     from `cal + 12` (0x400d9834; it acts only when bit 4 is set and
     bit 3 is clear, and sets bit 3 when done); otherwise flags <-
     `(f AND 0xfffeddd7) OR 8`.

Return value, all cases:

| `mode` given | Container check | What runs | Returns |
|--------------|-----------------|-----------|---------|
| none (1) | passes | restore, reload, no calibration, no export | 0 |
| none (1) or partial (0) | fails | full calibration, export | 1 |
| partial (0) | passes | restore, then every calibration again (section 2), compare, export | 1 if a compared result moved by more than 4, else 0 |
| full (2) | passes | every calibration, compare, export | 1 if a compared result moved by more than 4, else 0 |
| full (2) | fails | every calibration, export | 1 |
| any, `init` NULL or second call | | `phy_wakeup_init()` only | 0 |

Oddities, reproduced as observed:

- The container check writes the version bytes into `cal` before
  summing, also when it only checks.
- The reference ELF has code for a re-entry flag that is neither 0
  nor 1 (0x400d41ad..0x400d41ce: phase 7, then the compare and export
  of phase 8 unless `mode` is 1) and for a re-entry flag equal to 1
  at phase 9 (0x400d40b3..0x400d40e1: I2C write of 99 to block 0x65,
  host 4, register 0; `chip_v7_set_chan_nomac(current channel, 10)`;
  TX/RX force released). Only this function writes the flag, and only
  the value 1 at phase 12, so neither can be reached.
- In phases 1 and 2 the test of the re-entry flag for 0 can never
  fail for the same reason; phases 3 to 6 and 11 always run.
- Phase 9 always tunes to channel 11: phase 7 ends by tuning to
  channel 11 with bandwidth configuration 0, which records 11 as the
  current channel, whatever the restored saved block said.
- The compare of phase 8 covers the TX DC table (20 words), the
  Bluetooth TX DC table (12 words at saved block offset 152), the TX
  IQ words (2), RX IQ words (4), Bluetooth TX IQ words (3 at offset
  146), the 24 TX attenuation bytes, the Bluetooth TX attenuation
  (offset 138) and only the first 9 of the 12 TX capacitor bytes. IQ
  words are compared as two signed sub-fields each (bits [10:6] and
  [5:0]).

**Meaning (not normative).**

- Phase 0: the same entry point serves the first enable and every
  later one; the later ones only re-initialise registers (**Known**
  from the code). The load of 0x60033c00 is a leftover time stamp
  (**Likely**, as in `spec/channel_change.md` 1).
- Phase 1: reset pulse for the baseband and front-end digital logic
  and removal of analogue supplies, so that init starts from a known
  state (**Likely**; register names in unit 2).
- Phase 2: the hardware channel sequencer shares I2C masters 0 and 1
  with software, so it is parked for the whole of init (**Likely**).
- Phase 3: the checksum ties the stored results to the exact init
  data they were made with and to the MAC address stored in the same
  structure, because bytes 4..9 are inside the summed range
  (**Known** arithmetic). ESP-IDF's `phy_init.c` stores the data again
  when 1 comes back (**Known**, open source).
- Phase 6: bits 3, 5, 9, 13 and 16 describe contents of hardware
  memories and registers that do not survive a power cycle, so they
  are cleared on every boot and the corresponding steps always run
  (**Likely**). "Partial" and "full" differ only in bit 21, which no
  code reachable from this entry point tests (section 2), so for this
  entry point **partial calibration repeats every calibration that
  full calibration does** (**Known** from the logic and from identical
  emulator traces). The differences are that partial starts from the
  restored saved block, keeps bit 21, and ends with phase 9.
- Phase 8: "moved by more than 4" is **Likely** a drift detector: the
  stored data is refreshed only when the hardware has changed
  noticeably, to save flash wear.
- Phase 10: **Guess** a dummy access that flushes or checks the I2C
  path of the synthesiser divider block before hardware switching is
  re-enabled; the same read ends `phy_wakeup_init`.
- Phase 11: reference temperature for the Bluetooth power tracking
  (**Likely**).
- Phase 12: bits 7:6 of 0x3ff5c080 are the "Wi-Fi receiver not in
  use" bits of `phy_wifi_enable_set(0)` (**Likely**, `spec/runtime.md`
  7.1); `phy_init_param_set` asks for them to be set at the end of
  init.

### Layout of the calibration structure, as far as init uses it

| Bytes of `cal` | Content | Written by | Read by |
|----------------|---------|------------|---------|
| 0..3 | version, 4863 little-endian | container check | `esp_phy` component |
| 4..9 | MAC address | `esp_phy` component | checksum only |
| 12..1031 | 85 frequency memory records of 12 bytes (three words, each stored as 4 bytes, low byte first), record `i` at byte `12 * (i + 1)` | export | frequency memory reload |
| 0x40c..0x4cf | saved block, 196 bytes | export | restore, compare |
| 0x4d0..0x557 | RF DC table, 34 words | export | restore |
| 0x558..0x567 | baseband DC table, 4 words | export | restore |
| 0x568..0x56b | checksum | container check (write form) | container check |

With the "Wi-Fi channels only" flag (0x3ffb02a7) set, export and
reload handle 14 records instead of 85: those of channel codes 12,
17, ... 72 and 84. Bytes above 0x56b are not touched. This table is
the starting point for `spec/cal_data.md`; the exact loops belong to
unit 1.

## 2. The calibration-done flags

Saved block offset 0, 32 bits. A step that finds its bit set is
skipped; a step that runs sets its bit. "Cleared at boot" are the bits
removed by phase 6 step 1.

| Bit | Mask | Step it gates | Tested / set at | Unit | Cleared at boot |
|----:|------|---------------|-----------------|-----:|:---:|
| 3 | 0x8 | frequency memory already holds valid records (reload from `cal` is skipped when set) | 0x400d9834 | 1 | yes |
| 4 | 0x10 | synthesiser calibrated at every frequency and frequency memory filled (`spec/channel_change.md` 4 reads it too) | 0x400da9c4, 0x400d9934 | 3 | |
| 5 | 0x20 | RX gain memory written (Bluetooth and Wi-Fi tables) | 0x400d25e0 | 11 | yes |
| 8 | 0x100 | Bluetooth RX DC calibration | 0x400d25e0 | 12 | |
| 9 | 0x200 | RX gain tables generated (and the synthesiser tuned for the RX calibrations) | 0x400d25e0 | 11 | yes |
| 10 | 0x400 | RX IQ calibration | 0x400d1330 | 13 | |
| 11 | 0x800 | Bluetooth TX IQ calibration | 0x400d1954, 0x400d0650 | 10 | |
| 12 | 0x1000 | Bluetooth TX DC calibration | 0x400d1954, 0x400d0584 | 10 | |
| 13 | 0x2000 | hardware channel sequencer programmed | 0x400da9c4 | 4 | yes |
| 14 | 0x4000 | TX IQ calibration | 0x400d2870 | 7 | |
| 15 | 0x8000 | Bluetooth TX power calibration | 0x400d87e0 | 10 | |
| 16 | 0x10000 | gain memory defaults written (ROM-table entry 12) | 0x400d2b40 | 2 | yes |
| 17 | 0x20000 | Wi-Fi RX DC calibration (contains the RX IQ step) | 0x400d25e0 | 12 | |
| 18 | 0x40000 | TX capacitor tuning | 0x400d7dd4 | 8 | |
| 19 | 0x80000 | TX DC calibration | 0x400d2b40 | 7 | |
| 20 | 0x100000 | TX power calibration | 0x400d86f4 | 9 | |
| 21 | 0x200000 | noise floor measured on channels 1, 6, 11 | 0x400d2274 (not reachable from the three entry points) | none | |
| 22 | 0x400000 | supply voltage and temperature reference taken | 0x400d8ce0 | 9 | |
| 23 | 0x800000 | RC filter calibration | 0x400d7908 | 6 | |

Bits 0..2, 6, 7 and 24..31 are not tested by any function in the
library (searched in the decompiler output; **Likely** unused).

After a complete first boot the word is 0x00dfff38; after a partial
calibration from stored data 0x00ffff38 (emulator, section 7).

**Meaning (not normative).** One bit per piece of work, so that the
same init code serves "do everything", "do nothing" and anything in
between; the stored word travels with the results it describes
(**Likely**). Bit 21 belongs to a noise floor routine exported for
the vendor's Wi-Fi library, which calls it after init; CedarMAC does
not import it, so with CedarMAC the noise floor starts at the default
of phase 7 step B14 (-96 dBm) and is then tracked by
`noise_check_loop` (**Known** for the missing caller, **Likely** for the
rest).

## 3. The two halves of phase 7 in order

"Gate" names the flag bit of section 2 that skips the step when set.
"G" marks steps that also require "re-entry flag is 0 or initialised
flag is 0", which is always true when phase 7 runs (the initialised
flag is 1 but the re-entry flag is 0).

### RF half (observed at 0x400daa94..0x400dab19)

| Step | Observed at | What | Gate | Unit |
|-----:|-------------|------|------|-----:|
| A1 | 0x400d9510 | two I2C writes to the bias block 0x6a | | 2 |
| A2 | 0x40081c1c (argument 0) | I2C 0x66 register 12 <- 0; analogue power-up bits in 0x3ff48030; a clock enable in 0x3ff66000; front-end register defaults (0x400d3688); sequencer register defaults (0x400d35a4) | | 2 |
| A3 | 0x400d954c | read I2C 0x62 registers 0..3 and compare with four constants; on any difference write 0x2a to I2C 0x6a register 0 and remember it | | 2 |
| A4 | 0x40084154 | internal I2C defaults for all analogue blocks, mostly written straight to the I2C master registers | | 2 |
| A5 | in 0x400daa94 | parallel bus parked: entries 48, 55 (four words of 0x100), 53, 51, 49 | G | 2 |
| A6 | 0x400da9c4 (arguments 2, 4, unused) | synthesiser calibration at every frequency and frequency memory fill | bit 4 | 3 |
| A7 | 0x400da9c4 | sequencer programming; Wi-Fi channel data for channel code 12; 0x60033d38 <- (value AND 0xffff) OR 0x0c800000 | bit 13 | 4 |
| A8 | 0x400d35a4 | sequencer register defaults again | | 2 |

### Baseband half (observed at 0x400d2b40..0x400d2c17)

| Step | Observed at | What | Gate | Unit |
|-----:|-------------|------|------|-----:|
| B1 | entry 12, 0x400d0064 | gain memory defaults and parallel bus default words | bit 16 | 2 |
| B2 | 0x400d7908 | RC filter calibration, then always: analogue filter for 20 MHz (`spec/bandwidth.md` 3) and four Bluetooth filter code writes | bit 23 (measurement only) | 6 |
| B3 | entry 69 (ROM; four arguments, the fourth 0) | TX DC calibration for the five baseband gain settings, into the TX DC table | bit 19 | 7 |
| B4 | 0x400d7dd4 | TX capacitor tuning on four channels | bit 18 | 8 |
| B5 | 0x400d8ce0 (argument 0) | supply voltage and temperature reading; calibrated target power table <- board target power table | bit 22 | 9 |
| B6 | 0x400d86f4 (argument 1) | TX power calibration on channels 6, 1, 11; when skipped: current analogue gain pair <- saved pair (saved block offset 188) | bit 20 | 9 |
| B7 | 0x400d2870 | TX IQ calibration (two baseband gain settings and one loopback setting) | bit 14 | 7 |
| B8 | `spec/tx_power.md` 8 | analogue TX gain memory for the current gain pair | G | specified |
| B9 | `spec/tx_power.md` 6 (argument 0: the "fixed" form) | per-rate slot selection registers | G | specified |
| B10 | 0x400d1954 | Bluetooth TX: DC calibration (bit 12), IQ calibration (bit 11), power calibration (bit 15), then gain table and attenuation registers unless the Bluetooth gain is forced (0x3ffb0038) | G, bits 12, 11, 15 | 10 |
| B11 | 0x400da3d0 | temperature sensor set-up | | 9 |
| B12 | 0x400d25e0 (arguments 2437, 3) | RX gain: table generation (bit 9), Bluetooth RX DC calibration (bit 8), Wi-Fi RX DC and IQ calibration (bits 17, 10), gain memory write (bit 5), then four register updates | bits 9, 8, 17, 10, 5 | 11, 12, 13 |
| B13 | 0x400d29d4 | forced analogue gain words through the parallel bus, then back to memory-driven mode | | 2 |
| B14 | 0x40083eb0 (argument 0), 0x400818a0 | release the TX/RX force; baseband, AGC and MAC-side register init | | 2, 5 |
| B15 | in 0x400d2b40 | RX noise floor (saved block offset 78) and smoothed noise estimate (offset 178) <- -384 | | 5 |
| B16 | 0x400db11c (arguments 11, 0) | MAC transmit protection on, `chip_v7_set_chan_nomac(11, 0)`, protection off | | 14, specified |

**Meaning (not normative).** The order follows dependencies between
analogue blocks (**Likely**): supplies and bias first, then the
synthesiser (everything else needs a carrier), then the filters
(RC), then the transmitter from the inside out (DC, output matching,
power, IQ), then the receiver (which uses the transmitter as its
test signal source for IQ), and the digital register defaults last so
that no receiver logic runs on a half-configured radio. -384 is
-96 dBm in 0.25 dBm units (**Known** arithmetic).

## 4. Units

Fourteen units cover everything that is not specified yet. "Size" is
the sum of the original's function sizes. Function lists give address
range and size in bytes; "local" marks functions that are file-local
in the original, "IRAM" those placed in IRAM. ROM-table entries are by
number (`spec/rom_table.md`): "ROM" entries are served by the ROM,
"replaced" ones by the library. I2C blocks are block/host. "M3" means
needed to initialise from valid stored data; "M4" means needed only to
calibrate.

Already specified functions that the units call (channel change,
bandwidth, spur, TX power tables, RX gain memory rewrite, tracking
helpers, about 10.9 KB of the 36.9 KB) are referred to by their spec.

Shared primitives are listed once, in the unit that should specify
them, and named in "depends on" elsewhere:

- parallel bus (unit 2): replaced entries 43, 46, 48, 54; ROM entries
  44, 45, 47, 49..53, 55;
- TX calibration mode on/off (unit 7): 0x400d6958, replaced entry 73;
- test tone and detector (ROM entries 17, 19, 77, 93, 94; replaced
  71, 75, 76; `spec/tx_tracking.md` 4 and 9 for 71, 75, 93);
- baseband estimator (unit 12): replaced entries 81, 82, 83;
- sample clock gates (unit 2): replaced entries 15, 16.

### Summary

| # | Unit | Size | Needed for |
|--:|------|-----:|------------|
| 1 | Entry point, mode logic, calibration data container | 2373 | M3 (check, restore, reload: about 1240); M4 (compare, export) |
| 2 | Reset, register defaults, internal I2C defaults, parallel bus and gain memory defaults | 3596 | M3 |
| 3 | Synthesiser calibration and frequency memory fill | 1113 | M4; five primitives (427 bytes) M3 |
| 4 | Hardware channel sequencer programming | 2660 | M3 |
| 5 | Baseband, AGC and MAC-side register init | 1939 | M3 |
| 6 | RC filter calibration | 666 | M4; the apply part M3 |
| 7 | TX DC and TX IQ calibration | 1899 | M4 |
| 8 | TX capacitor tuning | 876 | M4 |
| 9 | Supply and temperature reference, TX power calibration | 2680 | M4; temperature sensor set-up and the gain pair copy M3 |
| 10 | Bluetooth TX calibration and gain table | 1409 | M4; gain table and attenuation part (about 550) M3 |
| 11 | RX gain table generation and gain memory | 908 | M3 |
| 12 | RX DC calibration and baseband estimator | 3999 | M4 |
| 13 | RX IQ calibration | 835 | M4 |
| 14 | Wake, close, MAC protection, frequency offset | 1180 | M3 |

Total 26133 bytes, of which about 12.7 KB is needed for M3.

### Unit 1: entry point, mode logic, calibration data container

- Functions: 0x400d3f24..0x400d41d6 (691, the entry point);
  0x400db438..0x400db4fe (199, container check and checksum);
  0x400d37d0..0x400d3ac6 (759, copy or compare);
  0x400d3310..0x400d33b1 (162, restore); 0x400d33e0..0x400d3554 (373,
  export); 0x400d9834..0x400d98cd (154, frequency memory reload);
  0x400db414..0x400db436 (35, four bytes to a word).
- ROM-table entries: ROM 38 (phase 10), 40 (unreachable branch), 80
  (absolute value in the compare).
- Registers: `FSW`, `MRD` (export reads the frequency memory back
  through the port of `spec/synthesiser.md` 1, 3 reads per record),
  `MWR` (reload, through the write procedure at 0x400d97b4 of unit
  3), 0x3ff5c080, 0x60033c00. I2C: 0x63/0 register 0 (read).
- State produced: the saved block, the two RX DC tables and the
  frequency memory from `cal`; `cal` from them; flags bit 3; the
  re-entry, initialised and keep-switching-off flags; 0x3ffb0252;
  `Pmax`; the two temperature codes.
- Depends on: every other unit (it sequences them); `spec/init_data.md`,
  `spec/rom_table.md`, `spec/channel_change.md` 1, 2, 6,
  `spec/tx_tracking.md` 6.
- Should produce `spec/cal_data.md` as well.

**Meaning (not normative).** The frame around everything else and the
persistence format (**Known**). The reload writes 85 records of three
words: one synthesiser setting per MHz from 2400 to 2484 (**Likely**,
`spec/glossary.md` 4).

### Unit 2: reset, register defaults, internal I2C defaults, parallel bus

- Functions: 0x400d3e04..0x400d3e79 (118, reset of the RF digital
  part); 0x40083eb0..0x40083f64 (181, IRAM, TX/RX force on or off);
  0x40081ba0..0x40081bf9 (90, IRAM, I2C master reset);
  0x400daa94..0x400dab19 (134, the RF half itself);
  0x400d9510..0x400d953e (47, bias); 0x40081c1c..0x40081c77 (92, IRAM,
  power-up and clock enables); 0x400d3688..0x400d3736 (175, front-end
  defaults); 0x400d35a4..0x400d3632 (143, sequencer defaults);
  0x400d954c..0x400d95ba (111, synthesiser register probe);
  0x40084154..0x40084426 (723, IRAM, I2C defaults);
  0x40083d48..0x40083db9 (114, IRAM, burst write to the I2C masters);
  0x40084080..0x40084115 (150, IRAM, Bluetooth filter registers);
  0x40083148..0x4008318f (72, IRAM, local, baseband PLL trim for the
  26 MHz crystal); 0x400d0064..0x400d0306 (675, replaced entry 12);
  0x400d29d4..0x400d2a92 (191, analogue gain words);
  0x400d8ea8..0x400d8f71 (202, replaced entry 43);
  0x40083dd0..0x40083df6 (39, IRAM, replaced entry 48);
  0x40083e14..0x40083e74 (97, IRAM, replaced entry 46);
  0x400d8f7c..0x400d901b (160, replaced entry 54);
  0x400800e0..0x40080108 and 0x4008011c..0x40080144 (41 each, IRAM,
  replaced entries 15 and 16).
- Also belongs here, not exercised by the emulator (section 7): the
  replaced low-level I2C accessors, entries 37 and 39, at
  0x400835dc..0x400836bf (228) and 0x400836e8..0x40083795 (174), both
  IRAM. They are not counted in the size above.
- ROM-table entries: ROM 38, 40, 42, 47, 49, 51, 53, 55; replaced 12,
  15, 16, 43, 46, 48, 54 (and 37, 39).
- I2C: 0x62/1 (registers 0..3 read, several written), 0x63/0, 0x66/4
  (registers 9, 10, 11 read and written back with bits changed, 12
  written; 2 and 5 with the 26 MHz crystal), 0x67/1 (registers 5..8,
  11, 12, 15 and others), 0x68/3, 0x6a/2 (registers 0, 2), 0x6b/2.
  The defaults of 0x40084154 go out as 23 command words in eight
  batches written directly to 0x3ff4e000 + 4 * host; after each batch
  the masters used are polled in turn until bit 25 is clear.
- Registers: 0x3ff00024, 0x3ff000d0, 0x3ff48030, 0x3ff66000;
  0x3ff45034, 0x3ff45038, 0x3ff450d8, 0x3ff450dc, 0x3ff45114;
  0x3ff46030..0x3ff46044, 0x3ff4604c, 0x3ff46094, 0x3ff4609c,
  0x3ff460a0, 0x3ff460b8; 0x3ff4e000..0x3ff4e010; `FSW`; 0x3ff5c02c;
  0x60033c00 (plain loads, time-out of the master reset).
- State produced: flags bit 16; the bias value at 0x3ffb002f (38
  initially, 0x2a after a failed probe); otherwise only hardware.
- Depends on: nothing.
- M3: all of it runs on every boot.

**Meaning (not normative).**

- 0x3ff000d0 is `DPORT_CORE_RST_EN_REG`; bits 1:0 are pulsed for 1 us.
  Bit 1 is `DPORT_FE_RST` (**Known**, `soc/dport_reg.h`), bit 0
  **Likely** the baseband reset.
- 0x3ff48030 is `RTC_CNTL_ANA_CONF_REG`; 0xf8000000 sets
  `RTC_CNTL_PLL_I2C_PU`, `RTC_CNTL_CKGEN_I2C_PU`, bit 29,
  `RTC_CNTL_RFRX_PBUS_PU` and `RTC_CNTL_TXRF_I2C_PU`; the mask
  0x27ffffff clears the four named ones (**Known**,
  `soc/rtc_cntl_reg.h`). These power the internal I2C and parallel
  bus interfaces of the RF blocks.
- 0x3ff66000 is `APB_CTRL_SYSCLK_CONF_REG`, bit 10
  `APB_CTRL_CLK_320M_EN` (**Known**, `soc/apb_ctrl_reg.h`): the fast
  clock the baseband converters need (**Likely**).
- 0x3ff460a0 bit 31: busy flag of the parallel bus force strobe
  (**Likely**; the force procedure polls it without a time-out).
- The register probe of step A3: **Guess** it detects whether the
  synthesiser block still holds its power-on values, and selects a
  different regulator setting (0x2a instead of 38 in bias register 0)
  when it does not.
- Gain memory defaults: the table the hardware indexes with AGC and
  TX gain codes to get the parallel bus words (**Likely**,
  `spec/glossary.md`).

### Unit 3: synthesiser calibration and frequency memory fill

- Functions: 0x400d9934..0x400d9a6e (315, local, the loop over
  frequencies); 0x400d95c8..0x400d966a (163, one frequency);
  0x400d92cc..0x400d9365 (154, RX capacitor registers for a level);
  0x400d98d4..0x400d9909 (54, clamp of an RX capacitor register);
  0x400d97b4..0x400d9822 (111, write one frequency memory record);
  0x400d91bc..0x400d9254 (153, replaced entry 60, divider
  arithmetic in floating point); 0x400d90e0..0x400d913d (94, replaced
  entry 57); 0x400d9150..0x400d918f (64, replaced entry 59);
  0x400db534..0x400db538 (5, replaced entry 56, empty).
- ROM-table entries: ROM 11, 38, 40, 41, 42, 58; replaced 56, 57, 59,
  60. Imports `__floatunsidf`, `__divdf3`, `__truncdfsf2`,
  `__divsf3`.
- I2C: 0x62/1 (registers 0, 1, 2 written, 0 and 2 by masked writes
  that read them first; 2, 5, 6, 7 read), 0x63/0
  (registers 0, 3, 4, 5 through ROM entry 58), 0x64/0 (registers 4,
  7), 0x66/4 (register 5), 0x68/3 (register 0).
- Registers: `FSW`, `MWR`.
- Outline: 85 frequencies (channel codes 0..84), or 14 with the
  "Wi-Fi channels only" flag. Per frequency: entry 56, entry 60,
  entry 58, entry 57, entry 59 (wait up to 100 x 20 us for I2C 0x62
  register 7 bit 7), write the two RX capacitor registers from a read
  of the capacitor code of its own (0x62 register 5,
  `spec/synthesiser.md` 3), read the capacitor code found (0x62
  register 5 again) and a second value (0x62 registers 2 and 6),
  write the three-word record. Sets flags bit 4 at the end. Step by
  step in `spec/cal_synth_rc.md` section 3.
- State produced: the frequency memory; flags bit 4.
- Depends on: unit 2 (I2C defaults); `spec/synthesiser.md` 1 and 3.
- M4, except that 0x400d97b4 (reload) and entries 56, 57, 59, 60 run
  on every boot (through ROM entry 63 in unit 11).

**Meaning (not normative).** The VCO has a switched capacitor bank;
"calibration" lets the block search the capacitor code that centres
the tuning voltage for a given divider setting, once per MHz, so that
later channel changes only replay stored codes (**Likely**,
`spec/glossary.md` 4). In the emulator this is 3831 accesses, 85
waits of 20 us.

### Unit 4: hardware channel sequencer programming

- Functions: 0x400da9c4..0x400daa6f (172, the driver, also step A6's
  gate); 0x400da454..0x400da89b (1096, builds the per-step lists:
  host, block, register, data source for TX and RX, read-back
  enable); 0x400d9d04..0x400da273 (1392, packs them into the
  sequencer registers).
- ROM-table entries: ROM 11, 42.
- I2C: 0x62/1 register 0 (one bit-field write).
- Registers: `FSW` (step count, bits [14:10]),
  0x3ff4e0c8..0x3ff4e12c, 0x3ff4e164, then through
  `spec/synthesiser.md` 2 the channel data registers for channel code
  12, and 0x60033d38 in the MAC block.
- State produced: the sequencer configuration; the channel data
  source map and image of `spec/state.md` (0x3ffb02c0, 0x3ffb02ac);
  flags bit 13.
- Depends on: unit 3 or the reload of unit 1 (the frequency memory
  must be valid); `spec/synthesiser.md` 2.
- M3: runs on every boot (bit 13 is cleared at boot). 187 accesses.

**Meaning (not normative).** Tells the hardware which eleven I2C
writes make up a channel switch and where each data byte comes from
(`spec/glossary.md` 1.3, **Likely**). 0x60033d38 is **Guess** a MAC
register holding timing for the hardware-triggered switch; the field
written is 0x0c80 = 3200.

### Unit 5: baseband, AGC and MAC-side register init

- Functions: 0x400d2b40..0x400d2c17 (216, the baseband half itself);
  0x400818a0..0x40081966 (199, register init top);
  0x40081040..0x400810eb (172, TX timing and PA-on registers);
  0x400813c0..0x400814d6 (279, baseband registers);
  0x4008119c..0x40081342 (423, AGC registers);
  0x400814fc..0x4008157d (130, baseband enable pulses in
  0x3ff00024); 0x40082f14..0x40082f49 (54); 0x400817b8..0x40081841
  (138) and 0x40081630..0x40081777 (328), 802.11b receiver options.
  All but the first are in IRAM.
- ROM-table entries: ROM 30; replaced 105 (0x40082f58..0x40082f7c, 37
  bytes, which calls replaced entry 71, `spec/tx_tracking.md` 4).
- Registers: 0x3ff00024; 0x3ff450c4, 0x3ff450c8, 0x3ff450d0,
  0x3ff46048, 0x3ff4e054; 0x3ff5c004, 0x3ff5c018, 0x3ff5c01c,
  0x3ff5c024, 0x3ff5c028, 0x3ff5c02c, 0x3ff5c030, 0x3ff5c038,
  0x3ff5c044, 0x3ff5c07c, 0x3ff5c088, 0x3ff5c094, 0x3ff5c0a0,
  0x3ff5c0a4, 0x3ff5c0b8, 0x3ff5c0c4, 0x3ff5c0f0, 0x3ff5c0f8,
  0x3ff5c104, 0x3ff5c11c, 0x3ff5c120, 0x3ff5c124, 0x3ff5c400,
  0x3ff5c804, 0x3ff5c85c; 0x3ff5cc04, 0x3ff5cc08, 0x3ff5cc0c,
  0x3ff5cc48, 0x3ff5ccb8, 0x3ff5ccd8, 0x3ff5ccdc, 0x3ff5cce4,
  0x3ff5cd04, 0x3ff5cd08; 0x3ff5d000, 0x3ff5d03c, 0x3ff5d040,
  0x3ff5d044, 0x3ff5d050 (the last two inside ROM entry 30). No I2C.
- State produced: current analogue gain pair <- saved pair (first
  thing the register init does); noise floor defaults (step B15).
- Depends on: `spec/bandwidth.md` 4 (TX delay), `spec/tx_tracking.md`
  4.
- M3: runs on every boot and on every wake. 117 accesses, no waits.

**Meaning (not normative).** Fixed register settings of the receiver
front end and the OFDM and 802.11b receivers: AGC targets and
thresholds, filter and timing options, the baseband watchdog
(0x3ff5d03c <- 0x401800aa, 0x3ff5d040 bit 31), automatic noise floor
estimation switched on (ROM entry 30), background TX power tracking
armed (entry 105) (**Likely**). They are rewritten on wake because the
baseband loses its registers when its clock and reset are dropped in
`phy_close_rf` (**Likely**).

### Unit 6: RC filter calibration

- Functions: 0x400d7908..0x400d7ba1 (666).
- ROM-table entries: ROM 40, 41, 42.
- I2C: 0x6a/2 (registers 0, 4, 6 written, 5 read), 0x68/3 (register
  1), 0x67/1 (registers 5..8 written here; 1..4, 9, 10 through
  `spec/bandwidth.md` 3).
- Outline: start the measurement in the bias block (crystal-dependent
  divider 7, 11 or 6), wait 100 us, read a 6-bit code, convert it
  with integer arithmetic into the four filter codes `F[0..3]` and
  two Bluetooth codes, clamped. Then, measured or not: apply the 20
  MHz analogue filter and write the Bluetooth codes.
- State produced: saved block offsets 80 (raw code), 84..87
  (`F[0..3]`), 88, 89 (Bluetooth filter codes); flags bit 23.
- Depends on: unit 2; `spec/bandwidth.md` 3.
- M4 for the measurement (20 accesses); the apply part (10 accesses)
  is M3.

**Meaning (not normative).** On-chip resistors and capacitors vary by
tens of percent; one measured time constant scales every filter's
capacitor code to the intended corner frequency (**Likely**, standard
practice).

### Unit 7: TX DC and TX IQ calibration

- Functions: 0x400d679c..0x400d694a (431, replaced entry 70, the DC
  search); 0x400d6744..0x400d675d (26, replaced entry 68);
  0x400d2870..0x400d294b (220, TX IQ driver);
  0x400d6d60..0x400d6f45 (486, one TX IQ calibration);
  0x400d6ba4..0x400d6d2a (391, the search);
  0x400d6ad0..0x400d6b9f (208, replaced entry 78, one measurement
  pair); 0x400d6958..0x400d69b2 (91, TX calibration mode on);
  0x400d69b8..0x400d69e5 (46, replaced entry 73, mode off).
- ROM-table entries: ROM 10, 17, 19, 42 (with 38 and 40, inside
  entry 10), 47, 49, 52, 55, 69, 74, 77, 80;
  replaced 15, 16, 43, 46, 48, 54, 67, 68, 70, 71, 73, 75, 76, 78.
  Entry 47 is used only with a PA code that has bit 8 set and by the
  Bluetooth forms.
  Entry 69 (ROM, `rom_txdc_cal_init`) is the DC driver
  (`spec/cal_tx_dc_iq.md` 3). Entry 79 exists in ROM, but the
  library calls its own search directly.
- I2C: 0x67/1 register 0 (loopback switch, inside ROM entry 10).
- Registers: 0x3ff4e04c (DC comparator: start, done bit 24, results
  bits 31 and 30), 0x3ff450a8, 0x3ff450dc, 0x3ff460b8, 0x3ff460bc,
  the detector set (0x3ff4e050, 0x3ff4e05c, 0x3ff4e080..0x3ff4e09c,
  0x3ff460c0, 0x3ff4880c, 0x3ff4882c, 0x3ff48838, 0x3ff48890,
  0x3ff48894, 0x3ff66010), the parallel bus set.
- Outline, DC: for each of five baseband gain settings, two
  successive-approximation searches of 12 steps (step size 124
  halving to 1, the last four values averaged) on the forced DC
  words, driven by the comparator bits. IQ: a tone, the detector, and
  a direct estimate of the gain and phase error from four test
  signals: three estimate-and-correct rounds and an averaged fourth,
  not a minimisation of image power (`spec/cal_tx_dc_iq.md` 6).
- State produced: TX DC table (saved block offset 12, 20 words; the
  IQ step only reads rows 1 and 4: the one DC search it runs, in the
  loopback calibration, writes a stack buffer), TX IQ words (offset
  52), the IQ word of the loopback calibration (offset 76); flags
  bits 19 and 14.
- Depends on: unit 2 (parallel bus), unit 9 for the attenuation
  starting point (the IQ step reads TX attenuation byte 20, saved
  block offset 116), `spec/tx_tracking.md` 4 and 9.
- M4. 2425 accesses for DC, 4647 for IQ in the emulator.

**Meaning (not normative).** Carrier leakage (DC offsets of the I and
Q DACs and mixers) and image rejection (gain and phase mismatch
between I and Q) of the direct-conversion transmitter (**Known** as
the general technique; **Likely** for which register does what).

### Unit 8: TX capacitor tuning

- Functions: 0x400d7dd4..0x400d7f4f (380, driver);
  0x400d7bb8..0x400d7da7 (496, replaced entry 92, search on one
  channel).
- ROM-table entries: ROM 17, 19, 41, 42, 49, 52, 55, 77, 93, 94, and
  47 only when bit 8 of the PA code is set (through entry 54);
  replaced 15, 43, 46, 48, 54, 67, 71, 73, 75, 76, 92. Entry 11 is not
  called (`spec/cal_tx_power.md` 3).
- I2C: 0x6b/2 registers 1 and 2.
- Registers: detector set, parallel bus set, and a synthesiser retune
  per channel (`spec/channel_change.md` 4).
- Outline: TX calibration mode on; capacitor registers to starting
  values (0xf, 7, 3); for three channels (1, 6, 11; the last two from a
  table): retune; on the first channel find a tone attenuation that
  puts the detector reading in a window (at most 4 tries); search the
  capacitor codes for maximum detected power. The result for the fourth channel
  group is a copy of the third. Mode off.
- State produced: TX capacitor values (saved block offset 64, 12
  bytes); the calibration tone attenuation start value (0x3ffb002e);
  flags bit 18.
- Depends on: units 2, 3 or 1 (frequency memory), 7 (mode helpers);
  `spec/channel_change.md` 4 and 7.3.
- M4. 1245 accesses.

**Meaning (not normative).** Tunes the PA driver and PA output
network to resonance per part of the band, by maximising the power
detector reading of a test tone (**Likely**).

### Unit 9: supply and temperature reference, TX power calibration

- Functions: 0x400d8ce0..0x400d8d63 (132, reference);
  0x400d8b50..0x400d8cbf (368, replaced entry 102, supply voltage);
  0x400da3d0..0x400da42c (93, temperature sensor set-up);
  0x400d86f4..0x400d8797 (164, driver);
  0x400d854c..0x400d86ce (387, one channel);
  0x400d8430..0x400d850a (219, analogue gain choice, channel 6 only);
  0x400d81f8..0x400d8408 (529, backoff search);
  0x400d7f58..0x400d7fac (85, replaced entry 95);
  0x400d7fc0..0x400d81e1 (546, replaced entry 97, attenuation per
  level); 0x400d6a00..0x400d6a9c (157, replaced entry 76, one
  detector conversion).
- ROM-table entries: ROM 17, 19, 40 (through entry 91), 42, 49, 52,
  55, 93, 94, 99, and 47 only when bit 8 of the PA code is set
  (through entry 54); replaced 15, 43, 46, 48, 54, 67, 71, 73, 75, 76,
  91, 102. The replaced entries 95 and 97 are called directly, not
  through the table. Entries 11 and 41 are not called
  (`spec/cal_tx_power.md` 1, 2, 4, 5).
  Imports `temprature_sens_read`, `set_xpd_sar`.
- I2C: 0x6b/2 registers 1, 2 (through entry 91) and 9 (bit 7, supply
  measurement path).
- Registers: 0x3ff460f8, detector set, 0x3ff4884c, parallel bus set,
  retune.
- Outline: supply voltage with the SAR ADC and a correction when it
  is at or below 3378 raw units; temperature. Then on channels 6, 1,
  11: retune, TX capacitors, (channel 6: choose the analogue gain
  pair), optional backoff search run twice and averaged, six-level
  attenuation search against the power detector. Ends with the
  current channel recorded as 14.
- State produced: saved block offsets 4 (backoff anchors), 90
  (calibrated target power), 96 (TX attenuation, 4 x 6), 188
  (calibrated analogue gain pair), 192 (supply, temperature,
  correction), 81; register 0x3ff460f8; flags bits 22 and 20.
- Depends on: units 2, 7 (mode helpers, TX DC table), 8 (capacitor
  values); `spec/tx_power.md` 1, 9; `spec/tx_tracking.md` 4, 9.
- M4, except the temperature sensor set-up (8 accesses) and the copy
  of the saved gain pair, which run on every boot. 9076 accesses.

**Meaning (not normative).** Closed-loop calibration of output power:
for each power level the digital attenuation is adjusted until the
on-chip detector reads the target, on three channels across the band;
the "backoff" lowers targets the PA cannot reach linearly
(**Likely**). The supply reading exists because PA output drops with
supply voltage (**Likely**).

### Unit 10: Bluetooth TX calibration and gain table

- Functions: 0x400d1954..0x400d1986 (51, driver);
  0x400d0584..0x400d062c (169, local, DC);
  0x400d0650..0x400d06f5 (166, local, IQ);
  0x400d87e0..0x400d89d5 (502, power); 0x400d1618..0x400d162d (22);
  0x40080818..0x4008083d (38, IRAM, local, gain table apply);
  0x40080780..0x4008080a (139, IRAM); 0x400802e0..0x400803d9 (250,
  IRAM, gain memory); 0x40080280..0x400802c7 (72, IRAM, attenuation
  registers).
- ROM-table entries: ROM 11, 17, 19, 44, 45, 47, 49, 52, 55, 74, 77,
  80, 93, 94; replaced 13, 15, 43, 46, 48, 54, 67, 70, 71, 73, 75,
  76, 78, 91, 97. Of these the power step uses, itself or through
  its helpers, 15, 17, 19, 43, 46, 47, 48, 49, 52, 54, 55, 67, 71,
  73, 75, 76, 91, 93 and 94; the routine of entry 97 is called
  directly, not through the table (`spec/cal_bt_tx.md` 2).
- I2C: 0x6b/2 registers 1, 2 (through entry 91).
- Registers: 0x3ff46000, 0x3ff4600c, 0x3ff46010, gain memory port,
  detector set, parallel bus set, 0x3ff4e04c, retune.
- The power step retunes to channels 7, 1, 3, 11 in that order.
- State produced: saved block offsets 138 (Bluetooth TX attenuation),
  140..142 (differences for channels 1, 3, 11), 143 (copy of 142;
  139 is the reference entry, never written), 144 (baseband gain), 146
  (three TX IQ words), 152 (TX DC table, 12 words); the Bluetooth PA
  code (0x3ffb0004); flags bits 12, 11, 15.
- Depends on: units 7 and 9 (it reuses their procedures with
  Bluetooth settings); `spec/tx_power.md` 7 (force sequence), 8, 9.
- M4 for the three calibrations (7686 accesses); the gain table apply
  (79 accesses) is M3 and runs on every boot.

**Meaning (not normative).** The same transmitter serves Bluetooth
with other gain settings and a narrower filter, so DC, IQ and power
are calibrated again for those settings (**Likely**). Needed in a
Wi-Fi-only image only because the original always does it and stores
the results; a Wi-Fi-only replacement could leave the measurements out
at the cost of different stored data (**Guess**).

### Unit 11: RX gain table generation and gain memory

- Functions: 0x400d25e0..0x400d280c (557, driver);
  0x400d0714..0x400d0872 (351, table generation; the library's own
  version of what ROM entry 7 does, called directly).
- ROM-table entries: ROM 58, 63; replaced 13, 56, 57, 59, 60.
- I2C: 0x62/1 registers 0, 7 and 0x63/0 registers 0, 3, 4, 5 (all
  inside ROM entry 63).
- Registers: gain memory port (0x3ff45034, 0x3ff45038), 0x3ff450dc,
  0x3ff5c02c, 0x3ff5c0a4.
- Outline: `n_bb` <- 22 or 28 from the second argument (28 for the
  value 3 that init passes); if bit 9
  clear: ROM entry 63 with (crystal select, 2437, 0), generate the
  Bluetooth table and the Wi-Fi table and store their maxima; the
  calibrations of units 12 and 13 under their bits; if bit 5 clear:
  write both tables to the gain memory (`spec/rx_gain.md`, general
  form); then 0x3ff5c02c [14:8] <- Wi-Fi maximum, 0x3ff5c0a4 [21:15]
  <- Bluetooth maximum, and bits 11, 12, 27, 28 of 0x3ff450dc set one
  at a time.
- State produced: saved block offsets 176, 177; `n_bb` (0x3ffb0012),
  RF gain setting (0x3ffb001d); the RX part of the gain memory; flags
  bits 9, 5. After init `n_bb` is 28 and the RF gain setting is 0x50
  (entry 8 of the Wi-Fi RF gain list), not the initial 22 and 0x5c
  (read back in the emulator after a full run).
- Depends on: unit 3 (entries 56..60), units 12 and 13 or restored DC
  and IQ tables; `spec/rx_gain.md`.
- M3: runs on every boot. 1243 accesses, of which 1228 are gain
  memory writes.

**Meaning (not normative).** Builds the list of receiver gain steps
(RF stages, then baseband in fine steps) the AGC walks through, each
with its DC correction, and loads it into the gain memory
(**Likely**). The tune to 2437 MHz (channel 6) is there for the
calibrations that follow; it also runs when they are skipped
(**Known** from the trace).

### Unit 12: RX DC calibration and baseband estimator

- Functions: 0x400d1330..0x400d155f (560, driver for one mode);
  0x400d0d20..0x400d10e1 (962, sweep over gains and channels);
  0x400d0c34..0x400d0ce5 (178, ordering of per-channel results);
  0x400d7498..0x400d78d7 (1088, one calibration step);
  0x400d7418..0x400d747b (100); 0x400d7120..0x400d7412 (755, replaced
  entry 84, used by unit 13 only); 0x400d7078..0x400d70ed (118,
  replaced entry 83);
  0x400d6f80..0x400d7016 (151, replaced entry 81);
  0x400d7028..0x400d705b (52, replaced entry 82);
  0x400db1d8..0x400db1fa (35, retune only).
- ROM-table entries: ROM 11, 38 (the I2C read of the Bluetooth
  capacitor byte), 40, 41, 42, 44, 45, 47, 49, 50, 52, 80,
  93; replaced 15, 16, 43, 46, 48, 81, 82, 83. Entry 84 is not
  called by the RX DC sweep, which has a step routine of its own
  (`spec/cal_rx.md` 3.2); its only caller on the init path is the
  RX IQ calibration of unit 13.
- I2C: 0x64/0 registers 4, 7; 0x67/1 register 15.
- Registers: 0x3ff46060, 0x3ff4607c (estimator: length, start, done
  bit 31), 0x3ff460dc, 0x3ff460e0, 0x3ff460e4 (results), 0x3ff450dc,
  0x3ff460a0, parallel bus set and read-back (0x3ff460a8, 0x3ff460ac),
  a retune per channel.
- Retunes: channel 14 three times (at the start and at the end of
  the Bluetooth sweep, at the start of the Wi-Fi sweep), then
  channels 1..14 in order (the per-channel entries).
- State produced: RF DC table (0x3ffb0120, 34 words), baseband DC
  table (0x3ffb0218, 4 words); current channel (saved block offset
  81, left at 14); flags bits 8 and 17.
- Depends on: units 2, 11 (gain tables); `spec/channel_change.md` 4.
- M4. 4982 accesses (both modes).

**Meaning (not normative).** With the receiver input quiet, measure
the mean of I and Q at each analogue gain setting and adjust the DC
correction words until it vanishes; per channel at the highest RF
gain (**Likely**, `spec/state.md` "RX DC tables").

### Unit 13: RX IQ calibration

- Functions: 0x400d08ec..0x400d0c2e (835).
- ROM-table entries: ROM 8, 10, 17, 19, 44, 45, 47, 74, 80, 85, 86,
  87, 88, 89, 93 (85..88 are reached inside 89; 93 is not called by
  the procedure itself but through entry 83 inside entry 84);
  replaced 15, 16, 46, 81, 82, 83, 84. ROM code here uses `__divdi3`.
- I2C: 0x64/0 register 4; 0x67/1 register 0.
- Registers: estimator set, 0x3ff450dc (bits 12, 27, 28 and the RX
  correction fields; through entry 74 also the TX IQ fields),
  0x3ff46080..0x3ff4608c (as
  0x60006080.. from ROM), 0x3ff460b8, 0x3ff460bc, parallel bus.
- State read: the IQ word of the loopback TX IQ calibration (saved
  block offset 76). State produced: RX IQ words (saved block offset
  56, 4 words); flags bit 10.
- Depends on: units 2, 7 (the TX path and TX IQ register as signal
  source), 12 (estimator, entry 84).
- M4. 2998 accesses. Most of the algorithm is ROM code (entries
  85..89) that must be read in the ROM ELF.

**Meaning (not normative).** Loops the transmitter's test tone back
into the receiver and measures the image it produces, to find the
receive gain and phase mismatch correction for each baseband gain
range (**Likely**).

### Unit 14: wake, close, MAC protection, frequency offset

- Functions: 0x40081ccc..0x40081d91 (198, IRAM, `phy_wakeup_init`);
  0x400819d8..0x40081b82 (427, IRAM, channel registers restore);
  0x40083cd0..0x40083d05 (54, IRAM, channel to MHz);
  0x40080948..0x400809c9 (130, IRAM, `phy_close_rf`);
  0x400db11c..0x400db13e (35, channel change with MAC protection);
  0x400d1a84..0x400d1af5 (114, protection on);
  0x400d1b08..0x400d1b2c (37, protection off);
  0x400db160..0x400db1c9 (106, apply a frequency offset);
  0x400d9384..0x400d93d2 (79, baseband side of the offset).
- ROM-table entries: ROM 38, 49, 62; replaced 2, 3 (at
  0x40080008..0x40080022 and 0x4008002c..0x40080046, 27 bytes each,
  section 9), 25, 33, 43, 46, 48, 91.
- I2C: 0x63/0 register 0 (read); 0x6b/2 registers 1, 2 (entry 91).
- Registers: 0x3ff460a0, `FSW`, 0x3ff00024, 0x3ff48030,
  0x60033cb8, 0x3ff4e054, 0x3ff5c400, 0x3ff5c080.
- State produced: none of its own.
- Depends on: units 2 and 5; `spec/channel_change.md`,
  `spec/bandwidth.md`, `spec/spur.md`, `spec/runtime.md` 1.2.
- M3. Details in section 6.

**Meaning (not normative).** 0x60033cb8 is a MAC register; bit 15 and
then bits [26:15] are set and bits 14:13 polled every 2 us until
clear, **Likely** "stop transmitting and tell me when the transmitter
is idle", so that the channel can be changed under a running MAC.

## 5. What runs with valid stored calibration data

"Valid" means the container check passes and the stored flags word
has bits 4, 8, 10, 11, 12, 14, 15, 17, 18, 19, 20, 22 and 23 set, as
a completed calibration leaves it.

### cal_mode none (1)

Phases 0 to 7 and 9 to 12; phase 8 is skipped and 0 is returned. No
byte of `cal` is written except the four version bytes. Emulator:
4941 accesses, 83121 instructions (a full calibration: 40396 and
536402).

| What runs | Unit | Accesses |
|-----------|-----:|---------:|
| ROM table install, reset, I2C master reset | spec, 2 | 45 |
| container check, init data, restore | 1 | 0 |
| frequency memory reload, 85 records | 1 (with 0x400d97b4 of unit 3) | 1785 |
| steps A1..A5, A8, B1, B13: defaults, parking, gain memory defaults, analogue gain words | 2 | about 500 |
| step A7: sequencer programming | 4 | 187 |
| step B2, apply part only | 6 | 10 |
| step B6, copy of the saved gain pair only | 9 | 0 |
| steps B8, B9: TX gain memory, per-rate slots | specified | 74 |
| step B10, gain table apply only | 10 | 79 |
| step B11: temperature sensor set-up | 9 | 8 |
| step B12: tune to 2437 MHz through ROM entry 63, table generation, gain memory write, registers | 11 | 1243 |
| step B14: register init | 5 | 117 |
| step B16 and phase 9: two channel changes to channel 11 | 14, specified | about 850 |
| phases 10 to 12 | 1, specified | 23 |

Not run at all: units 7, 8, 12, 13; the calibration parts of units 3,
6, 9, 10; the compare and export of unit 1.

Measurements and hardware read-backs still made on every boot in this
mode:

1. Internal I2C read-backs that decide or preserve bits: 0x62/1
   registers 0..3 (step A3) and 0x66/4 registers 9, 10, 11 (step A4).
2. One VCO calibration at 2437 MHz in step B12 (ROM entry 63:
   restart, then wait for I2C 0x62 register 7 bit 7, up to 100 polls
   20 us apart). Its result is not read.
3. The synthesiser capacitor tracking of the software retune
   (`spec/channel_change.md` 5, `spec/synthesiser.md` 4) in the two
   channel changes, when the retune takes the software path.
4. The temperature code in phase 11.
5. Hardware noise floor estimation is switched on (ROM entry 30) but
   nothing is read by software.

Not made: supply voltage, RC time constant, any DC, IQ, capacitor or
power measurement, any noise floor measurement.

### cal_mode partial (0)

Phases 0 to 12. After the restore, phase 6 replaces the flags word by
0x00200008, so **every unit runs in full, exactly as in a full
calibration**: the emulator trace of phases 1 to 7 is identical to
the full-calibration trace except for four Bluetooth filter code
values in step A4, which come from the restored saved block. Then
phase 8 compares and exports, and phase 9 tunes once more. All
measurements are made. What the stored data contributes is only the
comparison reference, the return value, and bit 21.

**Meaning (not normative).** For M3 this means "initialise without
calibrating" exists only as mode none. A replacement that has units
1 (without compare and export), 2, 4, 5, 11 and 14, the M3 parts of
3, 6, 9 and 10, and the existing specs can boot from a blob captured
with the original; it must answer mode partial or full some other way
until M4 (**Known** from the logic). ESP-IDF selects mode none itself
only after deep sleep and otherwise uses the configured mode, partial
by default (**Known**, `phy_init.c`), so the test firmware has to
request mode none explicitly.

## 6. `phy_wakeup_init` and `phy_close_rf`

### `phy_wakeup_init()`

Observed at 0x40081ccc..0x40081d91. 317 accesses and 2769
instructions in the emulator; no measurement and no wait other than
the retune "done" poll of step 9.

1. `phy_enter_critical()`, value kept.
2. Initialised flag (0x3ffb0044) <- 1; keep-switching-off flag
   (0x3ffb0043) <- 1.
3. 0x3ff460a0 [11:8] <- 0xa (one read-modify-write).
4. `phy_dis_hw_set_freq()`.
5. I2C master reset (unit 2, 0x40081ba0).
6. Power-up and clock enables (unit 2, 0x40081c1c with argument 1,
   which leaves out the front-end and sequencer defaults).
7. Internal I2C defaults (unit 2, 0x40084154).
8. Baseband, AGC and MAC-side register init (unit 5, 0x400818a0).
9. Channel registers restore (0x400819d8), for the current channel
   `c` and bandwidth configuration of the saved block:
   `FSW` [28:27] <- 2; remember `FSW` [19:16] and [23:20] and zero
   them; bit 8 <- 0; [7:0] <- 2 x (MHz - 2400); bit 8 <- 1; spur
   filter (entry 25) with (`c`, MHz, bandwidth configuration); noise
   floor (entry 33) with saved block offset 78; RX gain compensation
   (`spec/channel_change.md` 7.2) with offset 0; TX capacitor
   registers (entry 91); wait until `FSW` bit 31 is set or bit 8 is
   clear; bit 8 <- 0; apply the bandwidth configuration
   (`spec/bandwidth.md` 1); put the two remembered fields back;
   [28:27] <- 0; if the forced frequency offset is enabled, the
   baseband side of the offset (0x400d9384, which calls ROM entry 62).
10. 0x3ff460a0 [11:8] <- 0.
11. Read I2C 0x63/0 register 0 through entry 38; discard.
12. `enable_wifi_agc()`.
13. Initialised flag <- 0; keep-switching-off flag <- 0;
    `phy_en_hw_set_freq()`.
14. If the Wi-Fi-disabled option is non-zero: 0x3ff5c080 <- value OR
    0xc0.
15. `phy_exit_critical()`.

Units reused: 2 (three procedures), 5 (all), and from existing specs
the spur filter, noise floor, RX compensation, TX capacitor,
bandwidth, AGC and hardware switching procedures. It does not touch
the gain memory, the frequency memory, the sequencer configuration,
the channel data registers, the per-rate slot registers or the
digital TX gains, and it makes no capacitor tracking pass.

**Meaning (not normative).** After `phy_close_rf` the analogue blocks
have lost their I2C registers and the baseband its registers, while
the memories and the front-end block kept theirs; wake rewrites
exactly the lost part and lets the sequencer replay the stored
channel (**Likely**). Step 3 holds transmitter and receiver off while
that happens (the values 8, 0xa, 2, 0 of `spec/glossary.md`).

### `phy_close_rf()`

Observed at 0x40080948..0x400809c9. 40 accesses, 261 instructions.

1. `phy_enter_critical()`, value kept.
2. `noise_check_loop(1, 1)` (`spec/runtime.md` 1.2).
3. `disable_wifi_agc()`.
4. 0x3ff00024 bit 1 <- 0 (one read-modify-write).
5. Parallel bus: entry 48 (forced mode); entry 46 with (1, 1, 0);
   entry 49 (memory-driven mode).
6. 0x3ff48030 <- value AND 0x27ffffff.
7. `set_xpd_sar(0)` (`spec/tx_tracking.md` 5).
8. `phy_exit_critical()`.

Units reused: 2 (parallel bus primitives) and existing specs.

**Meaning (not normative).** Take a last noise floor reading and
store it, stop the receiver, gate the baseband (**Likely** bit 1 of
`DPORT_WIFI_BB_CFG_REG` is its enable; unit 5 pulses the same bit),
zero one analogue control word, remove the analogue interface
supplies named in unit 2, power the SAR ADC down (**Likely**).

## 7. Emulator notes

Scratch drivers (not in the repository) built on
`analysis/emu/machine.py`'s `Machine` called the three entry points
with ESP-IDF's default init data, a zeroed or previously exported
1904-byte calibration structure, and seed 0 unless said otherwise.
`analysis/emu/trace_orig.py` cannot be used as it is, because the
first two arguments are pointers to buffers.

### How far the unmodified model gets

- No imported function and no instruction is missing. The weak
  default of `set_xpd_sar` inside the library runs. `sprintf` is not
  reached.
- The run stops at the first parallel bus force (replaced entry 46,
  step A5 of the RF half), which polls 0x3ff460a0 until bit 31 is
  clear. The seed-derived value has it set. Everything before that
  (154 accesses) runs.

### Register behaviour needed to run to completion

With the following, all of `register_chipv7_phy` in every mode,
`phy_wakeup_init` and `phy_close_rf` run to completion in under a
second (seeds 0 to 6 tried for full calibration):

| Register | Needed on read | Polled by | Bounded? |
|----------|----------------|-----------|----------|
| 0x3ff460a0 | bit 31 = 0 | parallel bus force, 0x40083e14 | no |
| 0x3ff4e000 + 4 * host | bit 25 = 0 | burst write 0x40083d48; entries 37 and 39; master reset (3 us by the 0x60033c00 counter, then it zeroes the register and polls without limit) | no |
| 0x3ff4e050 | bits [26:24] = 0 | detector conversion 0x400d6a00; supply measurement 0x400d8b50 (twice) | no |
| 0x3ff4e04c | bit 24 = 1 | TX DC search 0x400d679c | no |
| 0x3ff4607c | bit 31 = 1 | estimator start 0x400d6f80 | no |
| 0x60033cb8 | bits 14:13 = 0 | MAC protection 0x400d1a84 (twice, 2 us per poll) | no |

Already in the model and sufficient: `FST` bit 31 = 0, `FSW` bit 31
following bit 8, the frequency memory port, the microsecond counter.

Bounded waits that need nothing but cost accesses when the bit is
wrong: I2C 0x62/1 register 7 bit 7 (VCO calibration finished, 100
polls of 20 us; with all-zero I2C defaults the 85-frequency fill
takes 8500 reads in all, 8415 more than the minimum); the noise measurement time-out (not on these
paths).

### Calibration loops

Every search loop is bounded by an iteration count, so no modelled
convergence is needed for the code to finish: TX DC (12 steps x 2 x
5), TX capacitor attenuation window (4 tries), power calibration,
backoff, TX IQ and RX IQ searches, RX DC steps. With the simple model
the readings are constants or seed values, so the searches take one
arbitrary path per seed and the results are meaningless as radio
values. For a comparison of an implementation against the original
that is enough, provided several seeds are used so that both
directions of each comparison are taken; seeds 0 to 6 give between
40396 and 64028 accesses.

What a model would need for results that look like a radio, if that
is ever wanted (none of it is needed for trace equivalence):

- the parallel bus: a word forced through 0x3ff46094 should read back
  in 0x3ff460a8..0x3ff460b4 (ROM entry 47); today the read-back is a
  seed value, and code that reads a word, ORs a bit and forces it
  again uses that value;
- TX DC comparator: bits 31 and 30 of 0x3ff4e04c as the sign of
  (forced word - true offset) for the I and Q words;
- detector: the eight words at 0x3ff4e080 as a function of PA code,
  tone attenuation and TX capacitor codes;
- estimator: 0x3ff460dc, 0x3ff460e0, 0x3ff460e4 as a function of the
  DC words, gain and IQ correction;
- I2C 0x62/1 register 5 (capacitor code found, and the tracking
  comparator bits), I2C 0x6a/2 register 5 (RC code);
- the temperature code in 0x3ff48844 and the supply reading.

### Limits of the model that matter for init

- **Address aliases.** The library addresses the front-end registers
  as 0x3ff4xxxx and ROM code as 0x6000xxxx (seen: 0x600050dc,
  0x60006080..0x6000608c, 0x600060a8, 0x600060ac, 0x600060b8,
  0x600060bc, and 0x6001c018, 0x6001d044, 0x6001d050 in ROM entry
  30). The model keeps the two forms as separate cells, so a value
  written through one is not seen through the other. A comparison
  harness for init should fold 0x6000xxxx onto 0x3ff4xxxx before
  storing and before tracing. The microsecond counter is special only
  at 0x60033c00.
- **Two I2C paths.** The model answers the four ROM accessors
  (entries 38, 40, 41, 42) directly, so the replaced low-level
  entries 37 and 39 never run, and the 23 register writes that
  0x40083d48 sends straight to the master registers do not reach the
  modelled I2C registers (they appear as plain register writes). A
  variant that removes the four hooks and models the master command
  word (write when bit 24 is set; otherwise place the register's
  value in bits [23:16]; bit 25 always 0) runs the real accessors and
  entries 37 and 39, completes, and exports byte-identical
  calibration data with 49721 accesses instead of 40396. That form is
  the one to use when units 2 and 3 are compared.
- **Seed-derived branches.** Registers never written read as seed
  values, which decides real branches: `BBSEL` bit 29 (whether a
  retune takes the software path), 0x3ff00024 bit 1 (an extra
  sequence when leaving forced parallel bus mode), 0x3ff450d0 bit 30,
  I2C 0x62 registers 0..3 (step A3). A zero default for unwritten
  registers also completes (55716 accesses).
- **Environment.** `rtc_get_xtal` returns 40 and
  `temprature_sens_read` 128, so the 26 MHz path (0x40083148) and
  the supply correction were not exercised; nor were spur sources, a
  forced frequency offset, the "Wi-Fi channels only" flag, or the
  Bluetooth gain force flag.

### Checks made

- Full calibration from a zeroed structure: returns 1, flags
  0x00dfff38. The exported structure fed back with mode none returns
  0 and leaves the structure unchanged; with mode partial it returns
  0, repeats every calibration and exports the same bytes with bit 21
  added.
- Mode none with a zeroed structure behaves as full calibration and
  returns 1 (fallback of phase 3).
- A second call of `register_chipv7_phy` produces the same trace as
  `phy_wakeup_init` plus the initial load of 0x60033c00, and
  returns 0.
- ROM table after the install: entries 0 and 2 hold 0x40080008,
  entries 1 and 3 hold 0x4008002c, entry 37 0x400835dc, entry 39
  0x400836e8; entries 38 and 40 are the ROM's.

## 8. State

Variables the top level reads or writes that are not yet listed in
`spec/state.md`, and the ones listed there that it uses. All are
global in the original except where marked.

| Address | Type | Meaning | Initial | Used in |
|---------|------|---------|---------|---------|
| 0x3ffb0042 | uint8_t | re-entry (`spec/state.md`): 0 before the first init, 1 after | 0 | phases 0..12, steps marked G |
| 0x3ffb0044 | uint8_t | initialised (`spec/state.md`). Observation: it is 1 from phase 1 to phase 12 and during a wake, 0 otherwise, so it means "init in progress"; the replaced I2C entries 37 and 39 skip their sequencer pause while it is 1 | 0 | phases 1, 12; wake |
| 0x3ffb0043 | uint8_t | keep hardware switching off (`spec/state.md`) | 0 | phases 1, 12; wake |
| 0x3ffb0039 | uint8_t | Wi-Fi-disabled option (`spec/runtime.md` 7.2) | 0 | phase 12; wake |
| 0x3ffb0252 | uint16_t | power-detector offset constant, 0x120 or 0x138 | 0 | phase 4; units 8, 9, 10 |
| 0x3ffb0002 | int8_t | `Pmax` (`spec/state.md`) | 78 | phase 4 |
| 0x3ffb02a1 | uint8_t | temperature code at init | 0 | phase 11 |
| 0x3ffb02a0 | uint8_t | last temperature code | 0 | phase 11 |
| 0x3ffb02a7 | uint8_t | Wi-Fi channels only (`spec/state.md`) | 0 | units 1, 3 |
| 0x3ffb002f | uint8_t | bias register 0 value | 38 | unit 2 |
| 0x3ffb002e | int8_t | calibration tone attenuation start | 60 | units 8, 9 |
| 0x3ffb0038 | uint8_t | Bluetooth gain forced | 0 | unit 10 |
| 0x3ffb0012 | uint8_t | `n_bb` (`spec/state.md`) | 22 | unit 11 |
| 0x3ffb001d | uint8_t, file-local | RF gain setting for the top entries (`spec/state.md`) | 0x5c | unit 11 |
| 0x3ffb0058 | 196 bytes | saved block | 0 | everywhere |
| 0x3ffb0120 | uint32_t[34] | RF DC words | 0 | units 1, 11, 12 |
| 0x3ffb0218 | uint32_t[4] | baseband DC words | 0 | units 1, 11, 12 |
| 0x3ffb01a8 | 94 bytes | board parameter block | 0 | phases 4, 9 |

Saved block fields first named in this file (to be confirmed by the
unit that owns them): offset 76 (2 bytes, loopback TX IQ result), 80
(raw RC code), 88, 89 (Bluetooth filter codes), 138 (Bluetooth TX
attenuation), 139 (reference entry, never written), 140..142
(differences for channels 1, 3, 11), 143 (copy of 142), 144
(uint16_t, Bluetooth baseband gain), 146 (uint16_t[3], Bluetooth TX
IQ), 152 (uint16_t[3][4], Bluetooth TX DC), 177 (Bluetooth RX gain
maximum), 192 (uint32_t: supply reading in the high half,
temperature in the low byte, correction in bits [15:8]).

File-local functions in the original (a hybrid link cannot wrap them
by name): 0x40083148, 0x400d9934, 0x40080818, 0x400d0584, 0x400d0650.

## 9. Open points

- `spec/channel_change.md` section 2 says ROM-table entries 0..3
  receive the four-step AGC routines at 0x40080174 and 0x40080208.
  The table after the install holds 0x40080008 (entries 0 and 2) and
  0x4008002c (entries 1 and 3): two 27-byte routines that touch only
  0x3ff5c030. They are what the MAC protection of unit 14 calls. To
  be corrected there and specified with unit 14.
- Small functions on these paths that no spec cites by address:
  0x40081d9c (70), 0x40081de4 (52, entry 67), 0x40082430 (89),
  0x40082f58 (37, entry 105), 0x400d6744 (26, entry 68). The first
  three are probably covered by the text of `spec/tx_power.md` 6 to
  8; to be checked when those callers are compared.
- The replaced low-level I2C accessors (entries 37, 39) have no spec;
  placed in unit 2.
- ROM functions that carry algorithm and must be specified from the
  ROM ELF: entry 69 (unit 7); 85..89 and 8, 10 (unit 13); 17, 19, 77,
  94 (tone and detector, units 7 to 10); 63, 58 (unit 11); 30 (unit
  5); 44, 45, 47, 49..53, 55 (unit 2); 62 (unit 14).
- Whether the hardware keeps the gain memory, frequency memory and
  sequencer registers across `phy_close_rf` (section 6 assumes so
  because wake does not rewrite them) can only be confirmed on a
  board.
- The compare of phase 8 looks at 9 of the 12 TX capacitor bytes.
  Since bytes 9..11 are a copy of 6..8 this loses nothing, but it is
  an oddity to reproduce.
- Exact loops of the container functions (record order with the
  "Wi-Fi channels only" flag, the byte-wise export) are left to unit
  1.
- `spec/state.md` gives `n_bb` = 22 and RF gain setting 0x5c as
  initial values and builds a meaning note on them; after init they
  are 28 and 0x50 (unit 11). The channel-change comparison should be
  run with those values too.
- The noise floor routine at 0x400d2274..0x400d2376 (flag bit 21) is
  exported but not called from inside the library and not imported by
  CedarMAC. If a later consumer needs it, it is a small unit of its
  own on top of `chip_v7_set_chan_nomac` and entries 32 and 33.

## 10. Corrections found while the units were specified

- Section 7, the two I2C paths: the exported calibration structure is
  byte-identical between the I2C models only if the simple model also
  lets write commands stored directly into a master command word reach
  the modelled I2C registers (`analysis/emu` option `burst`). The
  plain hooked model exports different bytes.
- Unit 2: `DPORT_CORE_RST_EN_REG` bit 0 is `DPORT_WIFIBB_RST` by the
  public header (**Known**, not Likely). ROM entry 47 is not called by
  any unit 2 init step; it is reached through entries 50 and 54 from
  other units.
- Unit 4: besides the bit-field write to I2C 0x62/1 register 0 there
  is a plain read of that register whose value, as
  `(v AND 0x9f) OR 0x20`, becomes sequencer constant 2
  (`spec/init_defaults.md` 7).
- Replaced entry 71 was only partly specified before
  (`spec/init_baseband.md` 7.7).
- Two exported functions outside the init path call into these
  procedures: 0x400d2820..0x400d283d (clears
  flags bits 5, 9, 17 and reruns the RX gain driver at 2437 MHz) and
  0x400da438..0x400da44b (stores a byte at 0x3ffb02a4 and reruns the
  temperature sensor set-up). Both are specified in
  `spec/cal_bt_tx.md` 3. Neither is imported by CedarMAC
  (confirmed): the first has no importer at all and is reached
  through `rx_gain_level` (`librftest.a`); the second,
  `phy_bt_power_track`, is imported by `libbtdm_app.a`,
  `libbttestmode.a` and `librftest.a`.
