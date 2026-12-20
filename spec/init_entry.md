# Initialisation: entry point, synthesiser primitives, wake and close

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`. This file specifies, step by step, three parts
of the map in `spec/init_overview.md` section 4:

- unit 1, the entry point `register_chipv7_phy` as a top-level
  procedure (section 1);
- the five primitives of unit 3 that run without calibrating
  (section 2);
- unit 14: MAC protection, frequency offset, `phy_wakeup_init` and
  `phy_close_rf` (sections 3 to 6).

It is complete for milestone M3: initialising from valid stored
calibration data with `cal_mode` none. Parts that only run when
something is calibrated are named with the exact condition under which
they run and marked "not specified here (M4)".

What other files already specify is referred to, not repeated:
the calibration data block and its four procedures
(`spec/cal_data.md`), the channel change (`spec/channel_change.md`),
the frequency memory and retune helpers (`spec/synthesiser.md`), and
the others named at each step. Calls into units 2, 4, 5, 6, 9, 10 and
11 are named by the step label of `spec/init_overview.md` section 3
(A1..A8, B1..B16) or by address range, with the arguments passed and
what is done with the result.

## Contents

0. Conventions, labels, calls into other units
1. `register_chipv7_phy`
2. Synthesiser primitives
3. MAC protection
4. Frequency offset
5. `phy_wakeup_init`
6. `phy_close_rf`
7. Corrections needed in other specifications
8. State
9. How this was checked
10. Open points

## 0. Conventions, labels, calls into other units

As in `spec/channel_change.md`:

- "read" of a peripheral register means one call of
  `esp_dport_access_reg_read(address)`; "plain load" means a direct
  32-bit load without that function. Writes are plain 32-bit stores.
- `R[h:l] <- v` is **one** read of `R` followed by **one** write of the
  value read with that field replaced. Two field updates of the same
  register are two read-write pairs unless a step says otherwise.
- Delays are `ets_delay_us`.
- `sext8(x)`, `sext16(x)`: the low 8 or 16 bits of `x` read as a
  two's-complement number.
- "Entry `n`" is a call through ROM-table entry `n` (`spec/rom_table.md`):
  the function pointer is fetched from the table that `g_phyFuns`
  points to at the moment of the call.
- Internal I2C: "masked write" is entry 42 with (block, host, register,
  msb, lsb, data); "masked read" is entry 41 with (block, host,
  register, msb, lsb); "I2C read" is entry 38 with (block, host,
  register). These are ROM functions and are used as they are.

Short names: `K` (the calibration data block, 1904 bytes), `P` (the
init data, 128 bytes), `S` (the saved calibration block, 196 bytes at
0x3ffb0058), `flags` (`S[0..3]` as uint32_t), as in
`spec/cal_data.md`; `BP` (the board parameter block, 94 bytes at
0x3ffb01a8, `spec/state.md`).

Registers used directly by the procedures of this file:

| Label | Address | Fields used here |
|-------|---------|------------------|
| `FSW` | 0x3ff4e0c4 | [7:0], bit 8, bit 9, [19:16], [23:20], [28:27], bit 31 (`spec/channel_change.md`, `spec/synthesiser.md`) |
| `MWR` | 0x3ff4e148 | frequency memory write data |
| `AGC_B` | 0x3ff5c030 | bit 8 (section 3.1) |
| `AGC_D` | 0x3ff5c080 | [7:6] (`spec/runtime.md` 7.1) |
| `TRXOFF` | 0x3ff460a0 | [11:8], the TX/RX force field of `spec/tx_power.md` 7 |
| `BBCFG` | 0x3ff00024 (`DPORT_WIFI_BB_CFG_REG`) | bit 1 |
| `ANACONF` | 0x3ff48030 (`RTC_CNTL_ANA_CONF_REG`) | bits 31, 30, 28, 27 |
| `MACP` | 0x60033cb8 | bits 14:13, [26:15] |
| `TXFILT` | 0x3ff5c400 | [18:16] |
| (none) | 0x3ff4e054 | [7:0] |
| (none) | 0x60033c00 | plain load, value unused |

`TRXOFF`, `ANACONF`, `MACP` and `TXFILT` are new labels of this file.
`MACP` is accessed at the address 0x60033cb8, not at its alias
0x3ff73cb8, and through `esp_dport_access_reg_read`.

Procedures of other units that this file calls, all without a result
that is used:

| Called here as | Observed at | Unit, step label | Arguments |
|----------------|-------------|------------------|-----------|
| ROM table install | 0x400d309c..0x400d3300 | `spec/rom_table.md` | none |
| reset of the RF digital part | 0x400d3e04..0x400d3e79 | unit 2 (no step label; phase 1) | none |
| I2C master reset | 0x40081ba0..0x40081bf9 | unit 2 (no step label; phase 2) | none |
| RF half | 0x400daa94..0x400dab19 | unit 2, steps A1..A8 | none |
| baseband half | 0x400d2b40..0x400d2c17 | unit 5, steps B1..B16 | none |
| power-up and clock enables | 0x40081c1c..0x40081c77 | unit 2, the procedure of step A2 | one, see section 5 |
| internal I2C defaults | 0x40084154..0x40084426 | unit 2, step A4 | none |
| register init | 0x400818a0..0x40081966 | unit 5, second procedure of step B14 | none |
| parallel bus, forced mode | entry 48, 0x40083dd0..0x40083df6 | unit 2 | none |
| parallel bus, force one word | entry 46, 0x40083e14..0x40083e74 | unit 2 | (1, 1, 0) in section 6 |
| parallel bus, memory-driven mode | entry 49 (ROM) | unit 2 | none |

## 1. `register_chipv7_phy`

`int register_chipv7_phy(const esp_phy_init_data_t *init_data, esp_phy_calibration_data_t *cal_data, esp_phy_calibration_mode_t cal_mode)`

Observed at 0x400d3f24..0x400d41d6.

`spec/cal_data.md` section 6 gives the same procedure from the point
of view of the data block. The two agree; this section is the one to
implement the control flow from, because it names every call and every
hardware access in order.

### 1.1 Inputs and local values

- `init_data`: pointer to `P`, or a null pointer.
- `cal_data`: pointer to `K`. It is used as a byte array from its
  first byte.
- `mode` = `cal_mode & 0xff`: 0 partial, 1 none, 2..255 full. (A value
  of 257 behaves as 1.)
- `chk`: result of the container check, 0 or 1.
- `use_stored`, `calibrate`: 0 or 1, decided in step 11.
- `O`: a 196-byte local buffer, used only when `calibrate` is 1.
- `ret`: the return value.

"The re-entry byte" is the uint8_t at 0x3ffb0042. It is 0 until the
first complete run of this procedure and 1 afterwards; nothing else
writes it.

### 1.2 Steps

Phase numbers are those of `spec/init_overview.md` section 1.

**Phase 0**

1. One plain load of 0x60033c00; the value is not used. This comes
   before any test.
2. If `init_data` is a null pointer, or the re-entry byte is 1: call
   `phy_wakeup_init()` (section 5) and return 0. Nothing else is done;
   `cal_data` and `cal_mode` are not looked at.

**Phase 1**

3. "Initialised" (uint8_t at 0x3ffb0044) <- 1, then "keep hardware
   switching off" (uint8_t at 0x3ffb0043) <- 1.
4. If the re-entry byte (the value read in step 2) is 0: ROM table
   install, then reset of the RF digital part (section 0, no
   arguments, in this order). After the install `g_phyFuns` is valid
   and the entries of sections 2.2 to 2.5 and 3.1 are in the table.

**Phase 2**

5. `phy_dis_hw_set_freq()` (`spec/channel_change.md` 6, "off").
6. `FSW` bit 8 <- 0: one read, one write of `value & 0xfffffeff`.
7. I2C master reset (section 0, no arguments).

**Phase 3**

8. Read the re-entry byte again. If it is not 0, continue at 1.3
   (this cannot happen, see there).
9. `chk` = container check: the procedure of `spec/cal_data.md`
   section 2 (observed at 0x400db438..0x400db4fe) with arguments
   (1, `cal_data`, `init_data`). It writes ff 12 00 00 to `K[0..3]`,
   makes no hardware access, and returns 0 when the stored checksum
   fits and 1 when it does not.
10. `use_stored` = 1 if `mode < 2`, else 0.
11. If `use_stored` is 1 and `chk` is 1 (**fallback**):
    `use_stored` <- 0, `mode` <- 2, `calibrate` <- 1.
    Otherwise `calibrate` = 1 if `mode != 1`, else 0.
12. If `chk` is 0 and `calibrate` is 1: take the reference copy,
    `spec/cal_data.md` section 5 with arguments (`cal_data`, `O`, 0),
    which is `O[0..195] <- K[1036..1231]`; then `flags <- 0` (32-bit
    store). No hardware access. This step is needed only for the
    compare of step 19 (M4); in mode none it never runs.

**Phase 4**

13. Parse the init data: the procedure of `spec/init_data.md`
    (observed at 0x400d2d8c..0x400d2f9f) with argument `init_data`.
    It fills `BP`.
14. uint16_t at 0x3ffb0252 <- 0x138 if `BP[51]` is 1, else 0x120.
    Then `Pmax` (int8_t at 0x3ffb0002) <- `BP[14]`.

**Phase 5**

15. If `use_stored` is 1 (and the re-entry byte, read again, is 0):
    state restore, `spec/cal_data.md` section 3.1 (observed at
    0x400d3310..0x400d33b1) with argument `cal_data`: `S`, the RF DC
    words and the baseband DC words are overwritten from `K`. No
    hardware access.

**Phase 6**

16. If the re-entry byte (read again) is 0: `old` = `flags`; store
    `flags <- old & 0xfffeddd7` (bits 3, 5, 9, 13, 16 cleared). Then,
    by `mode` as left by step 11:
    - 0: `flags <- 0x00200008` (whole word);
    - 2..255: `flags <- 0x00000008` (whole word);
    - 1 and bit 4 of `old` set: frequency memory reload,
      `spec/cal_data.md` section 3.2 (observed at
      0x400d9834..0x400d98cd) with argument `cal_data + 12`. Because
      bit 3 has just been cleared and bit 4 is set, its own test
      passes: it stores 85 records (14 with the "Wi-Fi channels only"
      flag) through the procedure of section 2.1 and then sets
      `flags` bit 3. 1785 accesses for 85 records, 294 for 14;
    - 1 and bit 4 of `old` clear: `flags <- (old & 0xfffeddd7) | 8`.
      No hardware access.

**Phase 7**

17. RF half (steps A1..A8), then baseband half (steps B1..B16). No
    arguments; nothing is returned. What each step does, and which
    `flags` bit skips it, is in `spec/init_overview.md` sections 2
    and 3 and in the specifications of the units. The last step, B16,
    is the procedure of section 3.4 of this file with arguments
    (11, 0).

**Phase 8** (not specified here (M4), except for its condition)

18. This phase runs only if the re-entry byte (read again) is 0 and
    `calibrate` is 1. Otherwise `ret` = `chk` (which is then 0) and
    the procedure continues at step 22.
19. If `chk` is 0: `n` = the compare of `spec/cal_data.md` section 5
    with arguments (`cal_data`, `O`, 1); `ret` = 1 if `n` is not 0,
    else 0. If `chk` is 1: no compare, `ret` = 1.
20. Copy-out, `spec/cal_data.md` section 4 (observed at
    0x400d33e0..0x400d3554) with argument `cal_data`.
21. Stamp: the procedure of step 9 with arguments (0, `cal_data`,
    `init_data`); it writes the version and the checksum into `K`.

**Phase 9**

22. If `use_stored` is 1: `chip_v7_set_chan_nomac(c, 10)` with
    `c = sext8(S[81])`, the current channel as it is now
    (`spec/channel_change.md` 1; 10 is the "keep the bandwidth"
    form). After phase 7, `S[81]` is always 11, because step B16
    tuned to channel 11; the value restored from `K` is gone.
23. If `BP[78]` is not 0 (whatever `use_stored` is): apply a
    frequency offset (section 4.1) with argument 0.

**Phase 10**

24. I2C read (entry 38) of block 0x63, host 0, register 0; the value
    is discarded.

**Phase 11**

25. If the re-entry byte (read again) is 0: `t` = temperature reading
    (`spec/tx_tracking.md` 6, observed at 0x40083aec..0x40083b5c, no
    arguments); store the low 8 bits of `t` at 0x3ffb02a1, then at
    0x3ffb02a0.

**Phase 12**

26. "Initialised" <- 0; "keep hardware switching off" <- 0; re-entry
    byte <- 1. In this order.
27. `phy_en_hw_set_freq()` (`spec/channel_change.md` 6, "on"; the
    flag it tests has just been cleared, so it clears `FSW` bit 25).
28. `enable_wifi_agc()` (`spec/channel_change.md` 2).
29. If the Wi-Fi-disabled option (uint8_t at 0x3ffb0039,
    `spec/runtime.md` 7.2) is not 0: `AGC_D[7:6] <- 3` (one read, one
    write of `value | 0xc0`).
30. Return `ret`.

The re-entry byte is read again at steps 8, 15, 16, 18 and 25 (and
between the last call of phase 8, or of phase 7 when phase 8 is
skipped, and phase 9). Nothing changes it before step 26, so every one
of these reads gives 0 and an implementation may test it once. These
reads are RAM loads and do not appear in a trace.

### 1.3 Other values of the re-entry byte

The code has a path for a re-entry byte that is neither 0 nor 1 at
step 8. Only step 26 writes the byte, and only with 1, so the path
cannot be reached without an outside write to 0x3ffb0042. It is
recorded because it was reproduced in the emulator by poking the byte:

- step 4 is skipped (no install, no reset); steps 5 to 7 run;
- `use_stored` = 1 if `mode < 2`, else 0; steps 9 to 16 are skipped;
- step 17 runs; phase 8 is skipped and `ret` = 0;
- steps 22 to 24 run; step 25 is skipped; steps 26 to 30 run.

The code has two more branches that need the byte to change during
the call (a compare and export on this path, and at phase 9 for the
value 1 an I2C write of 99 to block 0x65, host 4, register 0 followed
by a channel change and a release of the TX/RX force). They are
unreachable and not specified.

### 1.4 Decisions and return value

| `mode` given | `chk` | `use_stored` | `calibrate` | `mode` after step 11 | `flags` entering phase 7 | Returns |
|----:|:---:|:---:|:---:|:---:|---|---|
| 1 | 0 | 1 | 0 | 1 | stored word with bits 3, 5, 9, 13, 16 cleared, then bit 3 set | 0 |
| 0 | 0 | 1 | 1 | 0 | 0x00200008 | 1 if the compare counted anything, else 0 |
| 2..255 | 0 | 0 | 1 | unchanged | 0x00000008 | 1 if the compare counted anything, else 0 |
| 0 or 1 | 1 | 0 | 1 | 2 | 0x00000008 | 1 |
| 2..255 | 1 | 0 | 1 | unchanged | 0x00000008 | 1 |
| any, `init_data` null or re-entry byte 1 | | | | | not touched | 0 |

The fallback of step 11 turns a failed check in mode none or partial
into exactly the full-calibration case: nothing is restored, every
calibration runs (M4), the block is rewritten and stamped, and 1 is
returned. In that case step 22 is skipped (`use_stored` is 0) and step
23 still runs when `BP[78]` is set.

### 1.5 What executes in mode none with valid data

"Valid" as in `spec/init_overview.md` section 5: the check passes and
the stored `flags` word has bits 4, 8, 10, 11, 12, 14, 15, 17, 18,
19, 20, 22 and 23 set. Then, in order: steps 1 to 11, 13 to 18 and
22 to 30. Steps 12 and 19 to 21 do not run. With a stored word of
0x00dfff38 the word entering phase 7 is 0x00dedd18 and the word after
the call is 0x00dfff38 again. `K` is not written except `K[0..3]`.

If a stored `flags` word passes the check but lacks one of the listed
bits, phase 7 runs the calibration that bit gates (M4, not specified
here) and the call still returns 0 without writing `K`. With bit 4
clear this is the synthesiser calibration at every frequency (step
A6), and the reload of step 16 is replaced by the store of
`(old & 0xfffeddd7) | 8`.

In the emulator (seed 0, default init data, a block exported by the
original): 4941 accesses, of which phases 0 to 2 make 46, the reload
1785, phase 7 2660 and phases 9 to 12 450.

### 1.6 Oddities, reproduced as observed

- The container check writes the version bytes into `K` also when it
  only checks.
- Step 12 zeroes `flags`, and every path overwrites the whole word
  (step 15 or step 16) before anything reads it.
- Step 22 always tunes to channel 11, and it tunes a second time to
  the channel step B16 has just tuned to.
- With `init_data` null on the very first call, step 2 calls
  `phy_wakeup_init()` before the ROM table has been installed;
  `g_phyFuns` is then a null pointer and the first call through the
  table jumps to an address read from low memory. The original does
  not guard against this, and neither `phy_wakeup_init` nor
  `phy_close_rf` may be called before one complete run of this
  procedure. An implementation may do anything memory-safe there.

**Meaning (not normative).**

- Step 1: a left-over time stamp; 0x60033c00 is the free-running
  microsecond counter of the MAC block (**Likely**, as in
  `spec/channel_change.md` 1).
- Steps 3 and 26: the two flags bracket the whole of init. While
  "initialised" is 1 the low-level I2C accessors do not pause the
  channel sequencer themselves, and while "keep hardware switching
  off" is 1 nothing re-enables the sequencer (**Likely**;
  `spec/init_overview.md` section 8). The name "initialised" is the
  one `spec/state.md` uses; the variable means "init or wake in
  progress" (**Known** from these steps).
- Steps 5 to 7: the sequencer shares I2C masters 0 and 1 with
  software, so it is stopped, any pending software start is withdrawn
  and the masters are reset before the first I2C access (**Likely**).
- Step 11: stored results are either all trusted or all discarded;
  there is no partial acceptance (**Known** from the logic).
- Step 14: 0x3ffb0252 is the detector offset of
  `spec/tx_tracking.md` (0x120 = 72.0 and 0x138 = 78.0 in 0.25 units,
  **Likely**), chosen by the power-detector option of the init data
  (byte 81). `Pmax` becomes the first entry of the target power
  table (init data byte 44) (**Known** from the steps).
- Step 16: bits 3, 5, 9, 13 and 16 stand for the contents of hardware
  memories and registers that are lost at power-down, so they are
  cleared on every boot and the steps that fill them always run
  (**Likely**). Bit 3 set means "the frequency memory holds records";
  in the two calibrating modes it is set in advance because the
  calibration of step A6 fills the memory itself (**Likely**).
- Step 22: the tune of step B16 ran with whatever the gain and filter
  state was at that point of phase 7; this second tune, with "keep the
  bandwidth", is **Guess** a way to make sure the radio is left in
  the state a normal channel change produces.
- Step 23: a board whose crystal is known to be off can force a
  correction from the init data (bytes 105 and 106) (**Likely**).
- Step 24: **Guess** a dummy access to the synthesiser divider block
  before hardware switching is re-enabled; the same read ends
  `phy_wakeup_init`.
- Step 25: the reference temperature of the tracking procedures
  (**Likely**, `spec/tx_tracking.md`).
- Step 29: what `phy_wifi_enable_set(0)` does, applied when
  `phy_init_param_set` asked for it before init (**Known** by
  comparison with `spec/runtime.md` 7.1).
- Return value: 1 is `ESP_CAL_DATA_CHECK_FAIL`. ESP-IDF's
  `phy_init.c` stores the block to NVS when the mode it passed was
  not "none" and either its own load failed or 1 came back; it does
  not call the library a second time (**Known**, read in the ESP-IDF
  source next to this repository).

## 2. Synthesiser primitives

These are the five procedures of unit 3 that run on every boot. The
loop over all frequencies and the procedures that measure
(0x400d9934, 0x400d95c8, 0x400d92cc, 0x400d98d4) are not specified
here (M4).

### 2.1 Store one frequency memory record

Observed at 0x400d97b4..0x400d9822. Arguments: record number `c` (only
the low 8 bits are used) and a pointer to three consecutive uint32_t
`w[0..2]`. No return value.

The steps are those of `spec/cal_data.md` section 3.3 and are not
repeated: for each of the three words a select of address
`(3c + k) & 0xff` in `FSW[7:0]`, a write of `MWR`, and the strobe on
`FSW` bit 9 set and cleared; seven accesses per word. Each word is
loaded from memory just before its select.

Callers: the reload of step 16 (which passes the address of three
local words it has assembled from `K`), and the frequency memory fill
of unit 3 (M4).

**Meaning (not normative).** The "store" form of
`spec/synthesiser.md` section 1 with a select in front (**Known** by
comparison).

### 2.2 Entry 56 (replaced): nothing

Observed at 0x400db534..0x400db538. `void (void)`. Returns at once: no
access, no state.

**Meaning (not normative).** The ROM original (`rom_rfpll_reset`)
resets the synthesiser; on this chip revision that is not wanted
(**Known** that it is empty, **Guess** for the reason). The entry
must be in the table because ROM entry 63 calls it.

### 2.3 Entry 60 (replaced): divider bytes for a frequency

Observed at 0x400d91bc..0x400d9254. `void (uint32_t f, uint8_t xtal, int16_t offset, uint8_t *out)`.
No hardware access and no library state; it writes three bytes
`out[0..2]`.

- `f`: frequency in MHz.
- `xtal`: low 8 bits used. It selects the crystal frequency `X` in
  MHz: 1 gives 26, 2 gives 24, 3 gives 40, 4 gives 32; every other
  value, including 0, gives 40.
- `offset`: sign-extended from 16 bits; units of 1/1024 MHz.

Arithmetic, in this order and with these types:

1. `x = ((f << 10) + offset) << 2`, 32-bit unsigned, wrapping.
2. `s` = `x` converted to double, divided by 3.0 in double precision,
   then rounded to single precision (round to nearest).
3. `d = X * 1024.0` in single precision (exact: 26624, 24576, 40960
   or 32768).
4. `q = s / d`, IEEE single-precision division.
5. `r = q - 32.0`, single precision.
6. `out[0]` = `r` truncated toward zero to an unsigned integer, low
   8 bits.
7. `r1 = (r - out[0]) * 256.0`; `out[1]` = `r1` truncated, low 8
   bits.
8. `r2 = (r1 - out[1]) * 256.0`; `out[2]` = `r2` truncated, low 8
   bits.

For `32 <= q < 288` steps 5 to 8 lose nothing and are equal to: `t` =
`(q - 32.0) * 65536.0` truncated to an integer; `out[0] = (t >> 16) & 0xff`,
`out[1] = (t >> 8) & 0xff`, `out[2] = t & 0xff`. Steps 1 to 4 must be
done in the precisions given, because the last byte depends on how
`s` and `q` round. `q < 32` (a frequency below about 24 times the
crystal frequency) does not occur and is not specified.

Examples (40 MHz, offset 0): 2412 MHz gives 48, 102, 102; 2437 MHz
gives 49, 59, 187. With `xtal` 1 (26 MHz), 2484 MHz gives 95, 98,
118.

A rounding example (40 MHz, 2400 MHz, offset -1): the original gives
47, 255, 254. Here `x` = 9830396, `x / 3` = 3276798.67 becomes
`s` = 3276798.75 in single precision, `q` is exactly 80 - 2^-15 and
`t` = 3145726. Exact arithmetic would give 3145725.87 and a last
byte of 253; the steps above give 254, as the original does. More
values of the original for checking, as (f, `xtal`, offset) -> bytes:
(2400, 0, 1) -> 48, 0, 2; (2400, 0, -2) -> 47, 255, 251;
(2412, 0, -1) -> 48, 102, 100; (2437, 0, -3) -> 49, 59, 181;
(2484, 0, -1) -> 50, 204, 203; (2400, 1, -1) -> 91, 19, 174;
(2400, 2, -1) -> 101, 85, 82; (2400, 0, -1024) -> 47, 247, 119.
(Emulator runs of 0x400d91bc; the floating-point helpers are the
host's IEEE arithmetic, see section 10.)

**Meaning (not normative).**

- `q` is the synthesiser's division ratio
  `N = (4/3) * (f + offset/1024) / X`: the VCO runs at 4/3 of the
  carrier (**Likely**, `spec/synthesiser.md` 1). The bytes are the
  integer part of `N - 32` and two bytes of fraction; they go to
  registers 3, 4, 5 of block 0x63 through ROM entry 58 (**Known**
  from the ROM code and the trace).
- `xtal` here is not the crystal select of `spec/state.md`
  directly, but the values that select gives make sense in both
  readings: 0 (40 MHz) falls into the default, 1 is 26 MHz and 2 is
  24 MHz in both (**Known** arithmetic). 3 and 4 are never passed by
  the paths of this file (**Likely** left from a wider table).
- Why floating point: **Guess** inherited from the ROM version.

### 2.4 Entry 57 (replaced): restart the synthesiser calibration

Observed at 0x400d90e0..0x400d913d. `void (void)`. Four masked writes
to block 0x62, host 1, register 0, each its own call of entry 42:

1. bit 6 <- 1
2. bit 5 <- 0
3. bit 5 <- 1
4. bit 6 <- 0

**Meaning (not normative).** Bit 5 of register 0 is **Likely** the
start of the VCO's automatic capacitor search (a rising edge starts
it); bit 6 **Guess** holds the loop open or resets the search logic
while it is restarted.

### 2.5 Entry 59 (replaced): wait for the calibration to end

Observed at 0x400d9150..0x400d918f. `void (void)`; nothing is returned
to the caller. `n` is an 8-bit counter starting at 100.

1. Delay 20 us.
2. `v` = masked read of block 0x62, host 1, register 7, bit 7 (msb 7,
   lsb 7).
3. If `v` is not 0: return.
4. If `n` is 1: one call of `phy_printf` with a constant error
   text, then return.
5. `n <- n - 1`; go to step 1.

So at most 100 delays and 100 reads, and the delay always comes before
the read. A time-out changes nothing but the log line: the caller
cannot tell.

**Meaning (not normative).** Register 7 bit 7 of the synthesiser block
is "calibration finished" (**Likely**). 100 polls of 20 us are the
2 ms the error text speaks of (**Known** arithmetic). The wording of
the text is not part of this specification.

### 2.6 How they are used without calibration (informative)

ROM entry 63 (`rom_set_rf_freq_offset`, arguments crystal select,
frequency in MHz, offset) calls entry 56, entry 60 with (frequency,
crystal select, offset, a local 3-byte buffer), ROM entry 58 with that
buffer, entry 57 and entry 59, in this order. Step B12 of the baseband
half calls it once with (crystal select, 2437, 0) on every boot. ROM
entry 58 (`rom_write_rfpll_sdm`) makes five plain I2C writes
(entry 40) to block 0x63, host 0: register 0 <- 7, register 3 <-
`out[0]`, register 4 <- `out[1]`, register 5 <- `out[2]`, register
0 <- 0x17. Entries 63 and 58 belong to the specification of unit 11;
they are given here only because the traces of entries 56 to 60 were
checked through them.

## 3. MAC protection

### 3.1 ROM-table entries 0 to 3

The install puts the same routine into entries 0 and 2 and another
into entries 1 and 3. Both are `void (void)` and run from IRAM.

Entries 0 and 2, observed at 0x40080008..0x40080022:

1. `AGC_B` bit 8 <- 1 (one read, one write of `value | 0x100`).

Entries 1 and 3, observed at 0x4008002c..0x40080046:

1. `AGC_B` bit 8 <- 0 (one read, one write of `value & 0xfffffeff`).

Nothing else is touched and no state is used. These are **not**
`disable_wifi_agc` and `enable_wifi_agc` of
`spec/channel_change.md` 2: those two are never put into the table
(section 7).

Inside the library only the two procedures below call them, through
entries 2 and 3 (a search of the disassembly for calls through table
offsets 0 to 12 finds only these two). The same search over the PHY
part of the ROM finds no call of entries 0 to 3.

**Meaning (not normative).** The ROM originals set and clear bit 29 of
0x3ff5c030 (entries 0 and 1; the ROM addresses it as 0x6001c030), and
entries 2 and 3 do the same to bit 29 of 0x3ff5c038 as well
(**Known**, read in the ROM). The replacements use bit 8 of
0x3ff5c030 instead: **Likely** the same "freeze the receiver's gain
control" function at the bit position this chip revision has it.
It is a lighter hold than `disable_wifi_agc`, which also raises the
detection threshold and parks the receiver (**Likely**).

### 3.2 Protection on

Observed at 0x400d1a84..0x400d1af5. No arguments, no return value.

1. `MACP` bit 15 <- 1 (one read, one write of `value | 0x8000`).
2. Wait: read `MACP`; if `value & 0x6000` is 0 the wait is over;
   otherwise delay 2 us and repeat this step. There is always at least
   one read, the delay comes after a failed test, and there is no
   limit on the number of passes.
3. `MACP[26:15]` <- all ones (one read, one write of
   `value | 0x07ff8000`).
4. Wait exactly as in step 2.
5. Entry 2 (section 3.1).

### 3.3 Protection off

Observed at 0x400d1b08..0x400d1b2c. No arguments, no return value.

1. Entry 3 (section 3.1).
2. `MACP[26:15] <- 0` (one read, one write of `value & 0xf8007fff`).

### 3.4 Channel change with protection (step B16)

Observed at 0x400db11c..0x400db13e. Arguments: `channel` and
`bw_cfg`, the low 8 bits of each. No return value.

1. Protection on (3.2).
2. `chip_v7_set_chan_nomac(sext8(channel), sext8(bw_cfg))`
   (`spec/channel_change.md` 1).
3. Protection off (3.3).

Step B16 calls it with (11, 0). No critical section is taken here;
the channel change takes its own.

**Meaning (not normative).**

- `MACP` is a register of the MAC block. Setting bit 15 and then
  the whole field [26:15], and polling bits 14:13 until both are
  clear, is **Likely** "stop starting transmissions, then tell me
  when the transmitter is idle"; clearing [26:15] lets the MAC
  transmit again (**Likely**). Which bit blocks what is not known
  (**Guess**: one bit per transmit queue or frame class).
- The poll has no time-out; a MAC that never goes idle would hang
  here (**Known** from the steps).
- This is the "with MAC" counterpart of `chip_v7_set_chan_nomac`: the
  vendor's Wi-Fi library uses it for channel changes while the MAC
  runs; CedarMAC stops its MAC itself and calls the plain form
  (**Likely**).

## 4. Frequency offset

### 4.1 Apply a frequency offset

Observed at 0x400db160..0x400db1c9. Argument: `offset`, the low 16 bits
read as int16_t. No return value.

1. `phy_enter_critical()`, value kept.
2. Frequency offset (int16_t at 0x3ffb02a8) <- `offset`.
3. If `BP[78]` is not 0: frequency offset <-
   `offset + 8 * sext8(BP[79])`, truncated to 16 bits.
4. Baseband side (4.2).
5. Synthesiser retune (`spec/channel_change.md` 4, observed at
   0x400daf0c..0x400dafd8) with channel `sext8(S[81])`, crystal select
   `BP[1]` and the frequency offset just stored (read back as
   int16_t). The returned frequency is not used.
6. Apply the bandwidth configuration (`spec/bandwidth.md` 1, observed
   at 0x40080f0c..0x40080fed) with `sext8(S[83])`.
7. `phy_exit_critical(value of step 1)`.

It does not gate the AGC, does not reset the baseband and does not
run the per-channel settings; it is not a channel change. The
synthesiser words are corrected inside step 5, by the frequency-offset
correction of `spec/synthesiser.md` 5 on the software retune path.

Oddity, as observed: step 6 ends with the TX delay step of
`spec/bandwidth.md` 4, which writes `TXD_A` and `TXD_B` again. So
after this procedure the two delay fields hold the bandwidth values
(100 and 100 at 20 MHz), not the 250 that 4.3 wrote in step 4. In the
wake path the order is the other way round (5.2 steps 15 and 18), and
the fields are left at 250.

The entry point calls it with 0 and only when `BP[78]` is set (step
23), so there the offset is `8 * sext8(BP[79])`: -1024..1016.

### 4.2 Baseband side of the offset

Observed at 0x400d9384..0x400d93d2. No arguments, no return value.

1. Entry 62 (ROM, 4.3) with (1, frequency offset), the offset being the
   int16_t at 0x3ffb02a8.
2. `TXFILT[18:16] <- 0` (one read, one write of
   `value & 0xfff8ffff`).
3. Register 0x3ff4e054: `[7:0] <- 200` (one read, one write of
   `(value & 0xffffff00) | 0xc8`).

Callers: 4.1, and the channel registers restore of section 5.2 when
`BP[78]` is set.

### 4.3 ROM entry 62, `rom_phy_freq_correct`

A ROM function (ROM address 0x40004b44), used as it is; described so
that its accesses in a trace are explained. `void (bool en, int16_t offset)`.
It addresses the registers in their 0x6000xxxx form and uses plain
loads, not `esp_dport_access_reg_read`. Every line is one plain load
and one write.

With `en` (low 8 bits) not 0, `k = (2 * offset) / 5` with the division
truncating toward zero:

1. 0x6001d030: `[9:0] <- 250`
2. 0x600050f0: `[8:0] <- 250`
3. 0x600050d0: bit 30 <- 0
4. 0x600050c4: `[19:0] <- 1000000`
5. 0x600050c8: write `(value & 0xfff00000) | (1000000 + k)` (the sum
   is not masked; for every int16_t offset it fits in 20 bits)
6. 0x6001c850: `[14:9] <- 2` if `k > 100`, 61 if `k < -100`, else 31
7. 0x6001c850: `[8:0] <- k & 0x1ff`
8. 0x6001cc98: `[9:0] <- k & 0x3ff`

With `en` 0 (not reached from this library): 0x6001d030 `[9:0] <- 0`;
0x600050f0 `[8:0] <- 0`; 0x600050d0 bit 30 <- 1; 0x6001c850
`[14:9] <- 31`; 0x6001c850 `[8:0] <- 0`; 0x6001cc98 `[9:0] <- 0`.

**Meaning (not normative).**

- 4.1: the offset is the crystal error seen at the carrier in units
  of 1/1024 MHz (**Likely**, `spec/synthesiser.md` 5); the init data
  value is in steps of 8 units, about 7.8 kHz (**Known** arithmetic
  given the unit). The retune of step 5 rewrites the divider words and
  re-locks the synthesiser on the current channel. Step 6 is
  **Likely** there because the TX delay step of the bandwidth
  procedure reads 0x3ff450d0 bit 30, which 4.3 has just changed, to
  choose the Bluetooth inter-frame value (`spec/bandwidth.md` 4).
  That it also undoes the two 250s is **Guess** not intended; nothing
  observable in the emulator depends on it.
- 4.3: `k` is the offset in parts per million of the carrier: one
  offset unit is 977 Hz, which is 0.4 ppm of 2.44 GHz, and
  `k = 0.4 * offset` (**Known** arithmetic given the unit).
  0x3ff450c4 and 0x3ff450c8 are **Likely** the two terms of a
  sample-rate ratio in the transmit path, 1 000 000 to 1 000 000 + k:
  the baseband clock comes from the same crystal as the carrier, so
  its error is the same number of ppm and is corrected by resampling.
  0x3ff450d0 bit 30 is the bypass of that stage (**Likely**,
  `spec/bandwidth.md` 4); 0x3ff5d030 and 0x3ff450f0 are the TX delay
  registers `TXD_A` and `TXD_B` of that file, set to 250 for the
  longer path. 0x3ff5c850 and 0x3ff5cc98 give the same `k` to the
  802.11b and OFDM receivers (**Likely**); the code in [14:9] is
  **Guess** a range or loop setting chosen by the size of `k`
  (thresholds at +/-100 ppm).
- 4.2 steps 2 and 3: unknown fields; **Guess** a TX filter option and
  a settling time that go with the resampler.

## 5. `phy_wakeup_init`

`void phy_wakeup_init(void)`

Observed at 0x40081ccc..0x40081d91. Runs from IRAM. Precondition: one
complete run of `register_chipv7_phy` (section 1.6).

### 5.1 Steps

1. `phy_enter_critical()`, value kept.
2. "Initialised" (0x3ffb0044) <- 1; "keep hardware switching off"
   (0x3ffb0043) <- 1.
3. `TRXOFF[11:8] <- 0xa` (one read, one write of
   `(value & 0xfffff0ff) | 0xa00`).
4. `phy_dis_hw_set_freq()`.
5. I2C master reset (unit 2, 0x40081ba0..0x40081bf9), no arguments.
6. Power-up and clock enables (unit 2, 0x40081c1c..0x40081c77, the
   procedure of step A2) with argument 1.
7. Internal I2C defaults (unit 2, step A4, 0x40084154..0x40084426), no
   arguments.
8. Register init (unit 5, 0x400818a0..0x40081966), no arguments.
9. Channel registers restore (5.2).
10. `TRXOFF[11:8] <- 0` (one read, one write of
    `value & 0xfffff0ff`).
11. I2C read (entry 38) of block 0x63, host 0, register 0; the value is
    discarded.
12. `enable_wifi_agc()`.
13. "Initialised" <- 0; "keep hardware switching off" <- 0.
14. `phy_en_hw_set_freq()`.
15. If the Wi-Fi-disabled option (0x3ffb0039) is not 0:
    `AGC_D[7:6] <- 3` (one read, one write of `value | 0xc0`).
16. `phy_exit_critical(value of step 1)`.

Note the order of steps 12 to 14: here the AGC is enabled before
hardware switching, in `register_chipv7_phy` (steps 27, 28) after it.

A second or later call of `register_chipv7_phy` is step 1 of section
1.2 followed by exactly this procedure: 318 accesses against 317 in
the emulator.

### 5.2 Channel registers restore

Observed at 0x400819d8..0x40081b82. No arguments, no return value.
Runs from IRAM. All `FSW` accesses are read-write pairs as written.

1. `e` = `S[81]` (the current channel as an unsigned byte);
   `c = sext8(e)`; `bw` is `sext8(S[83])`, read when it is used.
2. `f` = channel to MHz (5.3) of `c`; `code = (2 * (f - 2400)) & 0xff`.
3. `FSW[28:27] <- 2` (write of `(value & 0xe7ffffff) | 0x10000000`).
4. Read `FSW`; `s1` = bits [19:16]. Read `FSW` again; `s2` = bits
   [23:20]. (Two reads, no write.)
5. `FSW[19:16] <- 0`; then `FSW[23:20] <- 0`.
6. `FSW` bit 8 <- 0.
7. `FSW[7:0] <- code`.
8. `FSW` bit 8 <- 1.
9. `f2` = channel to MHz of `c` again (a second call). Entry 25
   (replaced, spur filter, `spec/spur.md`) with (`c`, `f2`,
   `sext8(S[83])`); result unused.
10. Entry 33 (replaced, set noise floor, `spec/channel_change.md` 7.1)
    with the int16_t at `S[78]`.
11. RX gain compensation (`spec/channel_change.md` 7.2, observed at
    0x40080ce8..0x40080d79) with offset 0.
12. Entry 91 (replaced, TX capacitor registers,
    `spec/channel_change.md` 7.3) with (address of `S[64]`, `e`).
13. Wait: read `FSW`; if bit 31 is 1 the wait is over. Otherwise read
    `FSW` again; if bit 8 is 0 the wait is over; else repeat from the
    first read. No delay, no limit.
14. `FSW` bit 8 <- 0.
15. Apply the bandwidth configuration (`spec/bandwidth.md` 1) with
    `sext8(S[83])`.
16. `FSW[19:16] <- s1`; then `FSW[23:20] <- s2`.
17. `FSW[28:27] <- 0`.
18. If `BP[78]` is not 0: baseband side of the offset (4.2).

What it does not do, compared with a channel change: no AGC gating
(the caller holds the receiver off), no frequency-offset correction
of the memory, no loading of the channel data registers, no capacitor
tracking pass, no RX gain memory rewrite, no digital TX gains, no
baseband reset, no channel-14 filter handling.

### 5.3 Channel to MHz

Observed at 0x40083cd0..0x40083d05. Argument: `c`, low 8 bits read as
int8_t. Returns a frequency in MHz.

- `c` is 0, or greater than 14: one call of `phy_printf` with a
  constant error text and `c`; return 2412.
- `c` is 14: return 2484.
- otherwise: return `(2412 + 5 * (c - 1)) & 0xffff`.

A negative `c` takes the last line without a message (-2 gives
2397). As observed; such values are outside the range of
`spec/state.md`. Because 5.2 calls this twice, a bad channel logs
twice.

**Meaning (not normative).**

- After `phy_close_rf` the analogue blocks have lost their I2C
  registers and the baseband its registers, while the frequency
  memory, the gain memory, the sequencer configuration and the
  channel data registers kept theirs (**Likely**; only a board can
  confirm). Wake rewrites the lost part and then lets the sequencer
  replay the channel: 5.2 steps 3 to 8 are a single software-started
  run in "Wi-Fi channel" mode (`FSW[28:27]` = 2,
  `spec/channel_change.md` 5), using the channel data registers as
  the last channel change left them (**Likely**).
- `TRXOFF[11:8]` = 0xa holds transmitter and receiver off during
  all of this; 0 releases both at once (**Likely**, the values of
  `spec/tx_power.md` 7).
- 5.2 steps 9 to 12 run while the sequencer works, which is why the
  wait comes only at step 13 (**Likely**). Step 13's second exit
  (bit 8 found clear) covers hardware that withdraws the request
  itself, as in `spec/channel_change.md` 5 (**Likely**).
- 5.2 step 18: the baseband registers of the offset were lost with
  the rest; the synthesiser words in the frequency memory still carry
  the correction, so only the baseband side is redone (**Likely**).
- 5.3 is the frequency table of `spec/channel_change.md` 4 as a
  function of its own (**Known** by comparison).

## 6. `phy_close_rf`

`void phy_close_rf(void)`

Observed at 0x40080948..0x400809c9. Runs from IRAM. Precondition as in
section 5.

1. `phy_enter_critical()`, value kept.
2. `noise_check_loop(1, 1)` (`spec/runtime.md` 1.2).
3. `disable_wifi_agc()` (`spec/channel_change.md` 2), called
   directly, not through the table.
4. `BBCFG` bit 1 <- 0 (one read, one write of `value & 0xfffffffd`).
5. Entry 48 (parallel bus, forced mode), no arguments.
6. Entry 46 (parallel bus, force one word) with (1, 1, 0).
7. Entry 49 (parallel bus, memory-driven mode), no arguments.
8. `ANACONF`: one read, one write of `value & 0x27ffffff` (bits 31,
   30, 28 and 27 cleared).
9. `set_xpd_sar(0)` (`spec/tx_tracking.md` 5; a firmware function when
   the firmware supplies one).
10. `phy_exit_critical(value of step 1)`.

No library state is written here, apart from what `noise_check_loop`
writes. 40 accesses in the emulator.

**Meaning (not normative).**

- Step 2: one last noise floor reading is taken and stored in `S`, so
  that wake (5.2 step 10) starts from it (**Likely**).
- Step 4: bit 1 of `DPORT_WIFI_BB_CFG_REG` is **Likely** the baseband
  enable; unit 5 pulses the same bit.
- Steps 5 to 7: word 1 of parallel bus 1 is forced to 0 and the bus
  returned to memory-driven mode; **Guess** this switches an analogue
  stage off that the gain memory would otherwise leave on.
- Step 8: `RTC_CNTL_PLL_I2C_PU` (bit 31), `RTC_CNTL_CKGEN_I2C_PU`
  (30), `RTC_CNTL_RFRX_PBUS_PU` (28) and `RTC_CNTL_TXRF_I2C_PU` (27)
  (**Known** names, `soc/rtc_cntl_reg.h`): the supplies of the
  internal I2C and parallel bus interfaces of the RF blocks. Bit 29
  stays as it is.
- Step 9: the SAR ADC is no longer forced on (**Known**,
  `spec/tx_tracking.md` 5).

## 7. Corrections needed in other specifications

Found while writing this file; the other files were not edited.

### 7.1 `spec/channel_change.md` section 2

The section says, after the two step lists: "The same two functions
are installed in ROM-table entries 0 and 2 (disable) and 1 and 3
(enable)." That is wrong. The install stores 0x40080008 in entries 0
and 2 and 0x4008002c in entries 1 and 3 (read in the install code,
and read back from the table in the emulator): the two one-bit
routines of section 3.1 of this file. The four-step procedures at
0x40080174 and 0x40080208 are only ever called directly.

What should change there:

1. Replace that sentence by: "Neither function is in the ROM table.
   Entries 0 to 3 hold two other, shorter routines that set and clear
   `AGC_B` bit 8 (`spec/init_entry.md` 3.1)."
2. In the meaning note of the same section, replace the last bullet
   ("Two names per function in the ROM table ... so every caller gets
   the same behaviour") by the content of the meaning note of section
   3.1 of this file: the ROM has a short pair (bit 29 of 0x3ff5c030)
   and a long pair (also bit 29 of 0x3ff5c038), and the library
   replaces all four with one pair acting on bit 8 of 0x3ff5c030.
3. In "Registers used", the row of `AGC_B` may add "bit 8: see
   `spec/init_entry.md` 3.1" so that the label has one definition.

The step lists of `disable_wifi_agc` and `enable_wifi_agc` themselves
are right (they are replayed inside every channel change of the
traces used here).

### 7.2 Others

- `spec/rom_table.md`, "Meaning of the entries", rows 0 to 3: they
  refer to `spec/channel_change.md` 2 and say the entries stop and
  restart gain control "and block detection". They should describe
  the one-bit routines instead. The statement that entries 0 and 2,
  and 1 and 3, share a function is right.
- `spec/glossary.md`, row of 0x3ff5c030: only [5:4] is listed; bit 8
  is missing.
- `spec/interface.md` section 2.1, meaning note of
  `register_chipv7_phy`: "`phy_init.c` ... on that value, repeats
  the call with full calibration (**Known**)" is not what the ESP-IDF
  source does. It stores the block when 1 comes back (and the mode was
  not "none"); it makes no second call. `spec/cal_data.md` section 6
  has it right.
- `spec/cal_data.md` section 3.3: "Arguments: record number `c` ... and
  three words". The second argument is a pointer to three consecutive
  words (section 2.1 of this file). The steps are right.
- `spec/init_overview.md`: nothing found wrong in sections 1, 5 and 6
  for the parts specified here. Its open point about entries 0 to 3 is
  answered by section 3.1 and 7.1 of this file.

## 8. State

Variables read or written by the procedures of this file. All are
global symbols in the original; none is file-local. Meaning names
are those of `spec/state.md` and `spec/cal_data.md`.

| Address | Type | Size | Meaning | Initial | Used here |
|---------|------|-----:|---------|---------|-----------|
| 0x3ffb0042 | uint8_t | 1 | re-entry | 0 | read 1.2 steps 2, 8, 15, 16, 18, 25; written step 26 |
| 0x3ffb0044 | uint8_t | 1 | initialised (init or wake in progress) | 0 | written 1.2 steps 3, 26; 5.1 steps 2, 13 |
| 0x3ffb0043 | uint8_t | 1 | keep hardware switching off | 0 | written 1.2 steps 3, 26; 5.1 steps 2, 13 |
| 0x3ffb0039 | uint8_t | 1 | Wi-Fi-disabled option (`spec/runtime.md` 7.2) | 0 | read 1.2 step 29; 5.1 step 15 |
| 0x3ffb0252 | uint16_t | 2 | detector offset (`spec/tx_tracking.md`) | 0 | written 1.2 step 14 |
| 0x3ffb0002 | int8_t | 1 | maximum TX power `Pmax` | 78 | written 1.2 step 14 |
| 0x3ffb02a1 | uint8_t | 1 | reference temperature code | 0 | written 1.2 step 25 |
| 0x3ffb02a0 | uint8_t | 1 | last temperature code (of the Bluetooth TX power tracking, see below); equal to the reference code after init | 0 | written 1.2 step 25 |
| 0x3ffb02a7 | uint8_t | 1 | Wi-Fi channels only | 0 | read by the reload (1.2 step 16) |
| 0x3ffb02a8 | int16_t | 2 | frequency offset | 0 | written 4.1; read 4.1, 4.2 |
| 0x3ffb0058 | 196 bytes | 196 | saved calibration block `S` | 0 | `flags` read and written 1.2 steps 12, 16; whole block written step 15; `S[81]` read step 22, 4.1, 5.2; `S[83]` read 4.1, 5.2; `S[78..79]`, address of `S[64]` 5.2 |
| 0x3ffb0120 | uint32_t[34] | 136 | RF DC words | 0 | written 1.2 step 15 |
| 0x3ffb0218 | uint32_t[4] | 16 | baseband DC words | 0 | written 1.2 step 15 |
| 0x3ffb01a8 | 94 bytes | 94 | board parameter block `BP` | 0 | written 1.2 step 13; `BP[51]`, `BP[14]` read step 14; `BP[78]` step 23, 4.1, 5.2; `BP[79]`, `BP[1]` 4.1 |
| 0x3ffb0034 | pointer | 4 | `g_phyFuns` | 0 | written by the install (step 4); read at every "entry `n`" |
| 0x3ffae0c4 | pointer[106] | 424 | the ROM function table (ROM data, `spec/rom_table.md`) | ROM values | entries 0 to 3, 56, 57, 59, 60 and the others written by the install |

0x3ffb02a0 and 0x3ffb02a1 are a pair. 0x3ffb02a1 is the reference:
written only by step 25. 0x3ffb02a0 is the temperature code at which
the Bluetooth TX power correction was last recomputed: the Bluetooth
temperature tracking (observed at 0x40083b74..0x40083be0, not
specified; not on any Wi-Fi path) takes a new reading `t`, and when
`t` minus the byte at 0x3ffb02a0 is outside -5..5 it stores `t`
there and derives a new correction from the reference minus `t`.
Step 25 starts both at the same value. Nothing specified so far reads
0x3ffb02a0; a hybrid build must still write it at init, because the
original's Bluetooth code reads it.

No procedure of this file keeps state of its own. Entry 60 and 5.3
are pure functions.

The functions of this file are also all global symbols in the
original, so a hybrid build can take each of them over by name; the
names are in the hybrid shim, not here.

## 9. How this was checked

With scratch drivers outside the repository, built on
`analysis/emu/machine.py` and the register model of
`spec/init_overview.md` section 7 (0x3ff460a0 bit 31, the I2C master
busy bit, 0x3ff4e050, 0x3ff4e04c, 0x3ff4607c and 0x60033cb8 forced as
listed there; the four ROM I2C accessors answered by the model).

Method: the original was run in the emulator and every access was
recorded together with the call depth at which it was made, every
call with its arguments, whether a read went through
`esp_dport_access_reg_read`, and snapshots of `S`, `BP` and the
single variables at the calls of interest. A second program, written
from the steps of this file, replayed each procedure against that
record: it takes read values from the record, and requires every
access (kind, address, value written, order, count), every delay,
every call and its arguments to be exactly what the steps give, and
the procedure to end where the record says it returns. Calls into
other units are checked for position and arguments and their bodies
skipped.

Scenarios, all replayed without a difference:

| What | Runs |
|------|------|
| mode none, valid block; then a second call, `phy_close_rf`, `phy_wakeup_init` | seeds 0, 1, 2, 3, 5, 7; one run with unwritten registers reading 0; close and wake twice in one run |
| mode none, bad block (a changed data byte, a changed checksum byte, an all-zero block) | fallback: flags 0x00000008 entering phase 7, export, stamp, returns 1 |
| a changed byte beyond offset 1387 | still valid |
| modes 0, 2, 3 and 257 with a valid block | decisions, flags 0x00200008 or 0x00000008, compare, export; 257 behaves as 1 |
| mode none, valid block, stored bit 4 clear; stored bit 3 set | no reload and flags `| 8`; reload as usual |
| "Wi-Fi channels only" set | 14 records |
| init data byte 81 = 1 and 2, byte 44 changed | 0x138 or 0x120; `Pmax` |
| forced frequency offset (init data byte 105 set, byte 106 = 0, 5, -5, 127, -128), block restamped, with wake | 4.1, 4.2, 4.3 in phase 9 and in 5.2; all three codes of 4.3 step 6 |
| Wi-Fi-disabled option set | step 29, 5.1 step 15 |
| `init_data` null on a second call | wake only, returns 0 |
| re-entry byte poked to 2, 5, 255 before a second call (modes 1, 0, 2) | section 1.3 |
| wake with the current channel poked to 1, 7, 14, 0, 15, -2 and bandwidth configuration 1, 2, 3 | 5.2 and 5.3, including the error text calls |
| `MACP` bits 14:13 held for 1, 3 and 5 polls after each write | both waits of 3.2 with their delays |
| `FSW` bit 31 delayed by 1 and 2 reads | the loop of 5.2 step 13 |

Checked this way, with the number of distinct situations seen:
section 1.2 (all steps, about 40 runs of the entry point), 1.3; the
reload and 2.1 (85 or 14 records per run, compared word by word with
the block); 2.2, 2.4, 2.5 (success on the first poll and time-out
after 100, depending on the seed) and 2.6 (through ROM entry 63 in
step B12 of every run; entries 57 and 59 also at their 85 calls from
the frequency fill in each calibrating run); 3.1 to 3.4 (step B16 of
every run); 4.1 to 4.3; 5.1 to 5.3; 6.

Checked by direct calls of the original function instead: entry 60
(section 2.3) on 6090 combinations of frequency 2300, 2400..2484 and
2500 MHz, `xtal` 0..6 and ten offsets including the int16_t
extremes, against both forms of the arithmetic; 5.3 on all 256
argument values; ROM entry 62 with `en` 0 and 1 and twelve offsets
around the thresholds.

Not exercised: the branch of 5.2 step 13 that ends on bit 8 read as 0;
`rtc_get_xtal` other than 40 on the init path (the emulator returns
40, so ROM entry 63 always passed crystal select 0); a firmware
`set_xpd_sar` (the library's weak default ran).

## 10. Open points

- The waits of 3.2 and of 5.2 step 13 have no time-out. Whether the
  hardware can leave `MACP` bits 14:13 set when no MAC is running
  (CedarMAC is not started when init runs) can only be seen on a
  board. In the emulator the bits had to be forced to 0.
- Meaning of `MACP` bits [26:15] and 14:13, of `AGC_B` bit 8, of
  `TXFILT[18:16]` and of 0x3ff4e054 [7:0] = 200: guesses only.
- Section 5 assumes the frequency memory, gain memory, sequencer
  configuration and channel data registers survive `phy_close_rf`,
  because wake does not rewrite them. To be confirmed on a board.
- Entry 60 was checked against the emulator, whose floating-point
  support functions (`__floatunsidf`, `__divdf3`, `__truncdfsf2`,
  `__divsf3`) are host IEEE arithmetic, not the ROM's and the
  compiler runtime's own code. If those differ from IEEE
  round-to-nearest in some case, the last divider byte could differ on
  hardware; a comparison of the stored records of a real block with
  the formula of 2.3 would settle it.
- The forced frequency offset path (step 23, 4.1 to 4.3, 5.2 step 18)
  is not used by ESP-IDF's default init data; it was checked in the
  emulator only.
- A null `init_data` or a wake before the first complete init runs
  through a null table pointer (section 1.6). Whether a replacement
  should guard against it is a design decision, not something to
  reproduce.
- The texts of the two `phy_printf` messages (2.5, 5.3) are left to
  the implementation; the harness compares hardware accesses only.
- The `flags` bits a reimplementation may leave set in a block it
  writes depend on units still to be specified; see the open points
  of `spec/cal_data.md`.
