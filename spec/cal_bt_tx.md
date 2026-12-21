# Bluetooth TX power calibration, exported functions outside init, unspecified exports

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF; ROM addresses are
those of the revision 0 ROM ELF.

Three things are in this file:

- the calibration part of unit 10 of `spec/init_overview.md` that is
  behind the hook `cedar_hook_bt_tx_power_cal` (flags bit 15): the
  Bluetooth TX power calibration of step B10 (sections 1 and 2);
- three small exported functions that are not on the init path and
  rerun init procedures (section 3), with what they add to
  `spec/interface.md`;
- a list of every exported function of the original that has no
  specification yet (section 4).

Status: sections 2 and 3 are specified step by step and were replayed
against emulator traces of the original (section 6). Section 4 is a
plan, not a specification.

Not covered here: the Bluetooth TX DC calibration (flags bit 12,
0x400d0584) and the Bluetooth TX IQ calibration (bit 11, 0x400d0650).
They belong to `spec/cal_tx_dc_iq.md`. Section 1 only says how step
B10 sequences them and what the power calibration needs from them.

Specified elsewhere and only called here: the attenuation search
(`spec/cal_tx_power.md` 2), TX calibration mode on and off
(`spec/cal_tx_power.md` 1.1 and 1.2), the parallel bus entries 46, 47
and 55 (`spec/init_defaults.md` 3), the TX capacitor registers (entry
91, `spec/channel_change.md` 7.3), the synthesiser retune
(`spec/channel_change.md` 4), the analogue gain selection
(`spec/tx_power.md` 9), the RX gain driver (`spec/init_baseband.md`
6.2) and the temperature sensor set-up (`spec/init_baseband.md` 5).

## Contents

0. Conventions
1. How step B10 sequences the Bluetooth calibrations
2. Bluetooth TX power calibration
3. Three exported functions outside the init path
4. Exported functions without a specification
5. State
6. How this was checked
7. Open points
8. Corrections to other specifications

## 0. Conventions

As in `spec/cal_tx_power.md` 0: `S` is the saved calibration block at
0x3ffb0058, `S[i]` its byte `i`, `S16[i]` the little-endian 16-bit
value at offset `i`; "flags" is the 32-bit word `S[0..3]`; `BP` is
the board parameter block at 0x3ffb01a8; "entry n" is a call through
the ROM function table; `int8(v)`, `int16(v)`, `u8(v)`, `u16(v)` are
the low bits of `v` taken as a signed or unsigned number; `O` is the
detector offset, the uint16_t at 0x3ffb0252, loaded where it is used.

"Bluetooth PA code" is the uint16_t at 0x3ffb0004 (initial value
0x7a). "Current pair" is the Wi-Fi PA code (uint16_t at 0x3ffb0008)
and the Wi-Fi baseband gain (uint16_t at 0x3ffb000a).

## 1. How step B10 sequences the Bluetooth calibrations

The driver of step B10 (observed at 0x400d1954..0x400d1986, exported;
`spec/init_baseband.md` 4.1 is its specification) does, in this order:

1. Bluetooth TX DC calibration, unless flags bit 12 is set.
2. Bluetooth TX IQ calibration, unless flags bit 11 is set (the
   flags are loaded again after step 1 if it ran).
3. Bluetooth TX power calibration (section 2), called always; it
   tests flags bit 15 itself.
4. The apply part (`spec/init_baseband.md` 4.2), unless the byte at
   0x3ffb0038 is not zero.

What follows from the order, for whoever replaces one of the three:

- The power calibration forces row 1 of the Bluetooth TX DC table,
  `S16[160..167]` (section 2.2 step 5). That row is a result of step
  1, so step 1 must have run in this boot or the row must have come
  from stored data.
- The power calibration reads nothing of the Bluetooth TX IQ result
  (`S[146..151]`).
- The apply part reads `S[138]`, `S16[144]` and the Bluetooth PA
  code, all three written by the power calibration.
- With stored data and `cal_mode` none, bits 12, 11 and 15 are set
  and only step 4 runs. With `cal_mode` partial the three bits are
  clear after the restore (`spec/cal_data.md` 6) and all three
  calibrations run again (emulator: flags 0x00ffff38 at the end,
  2092 to 2404 accesses in section 2).

The original has global companions for the three file-local parts:
0x400d1638..0x400d164a (tests bit 12, calls the DC calibration),
0x400d1654..0x400d1666 (tests bit 11, calls the IQ calibration), and
0x40080844..0x40080853 (loads the byte at 0x3ffb0038 and calls the
apply part 0x40080818 when it is zero; its only caller is the
Bluetooth power tracking at 0x40083bf0, outside init). The power
calibration itself is global.

## 2. Bluetooth TX power calibration

### 2.1 The routine

Observed at 0x400d87e0..0x400d89d5. `void (void)`: no argument is
used, nothing is returned.

`CH[0..3]` = 7, 1, 3, 11 (Wi-Fi channel numbers). The original has the
first as a constant in the code and takes the other three from a
4-byte table at 0x3f4008d8 (file-local, bytes 7, 1, 3, 11, the first
never read).

1. Load the flags. If bit 15 (0x8000) is set: return. Nothing else
   happens.
2. For `i` = 0, 1, 2, 3, with `c = CH[i]`:
   1. A local target byte `T <- 46` (stored anew in every round).
   2. Synthesiser retune (`spec/channel_change.md` 4) with (`c` as
      int8_t, crystal select `BP[1]`, frequency offset 0).
   3. Entry 91 (TX capacitor registers) with (address of `S[64]`,
      `c`).
   4. If `i` is 0 (the reference channel):
      1. `pass <- 0`.
      2. `g` = baseband gain for index 1 (section 2.3): 0x20. The
         original calls the routine here every time.
      3. Transmit set-up (section 2.2) with `g`.
      4. Attenuation search (`spec/cal_tx_power.md` 2) with
         (`tone` = 32, `T` = the one byte `T`, `n` = 1, `base` = 11,
         `out` = a local byte, `off` = `O`, `start` = 35, `print` =
         0). `O` is loaded after the set-up, just before the call.
         `r` = the result byte.
      5. If `pass` is 1, or `16 <= int8(r) <= 24` (the original
         tests `u8(r - 16) <= 8`): go to step 7.
      6. `x = int16(20 - int8(r))`. Analogue gain selection
         (`spec/tx_power.md` 9) in Bluetooth mode with requested gain
         `x`, the Bluetooth PA code variable itself (not a copy) and
         the off-table reference 8 (section 2.4). It stores the
         selected code in the Bluetooth PA code (0x3ffb0004). The
         adjusted gain it returns is not used, and no baseband gain
         is written in this mode. `pass <- 1`; go back to step 2.
         So the set-up and the search run a second time with the new
         code, and whatever the second search returns is kept: there
         is no third pass.
      7. `S16[144] <- g`; `S[138] <- r` (in this order).
   5. Otherwise (`i` = 1, 2, 3):
      1. `g` = baseband gain for index 1 (section 2.3).
      2. Transmit set-up (section 2.2) with `g`.
      3. Attenuation search with the arguments of step 4.4 except
         `start` = 25. `r` = the result byte.
      4. `S[139 + i] <- u8(r - S[138])` (`S[138]` is loaded after
         the search): `S[140]` for channel 1, `S[141]` for channel 3,
         `S[142]` for channel 11.
   6. Entry 73 (calibration mode off, `spec/cal_tx_power.md` 1.2).
3. Load the flags, OR 0x8000 in; load `S[142]`; store the flags;
   `S[143] <- S[142]`.

`S[139]` is not written, by this routine or by any other in the
library (it has one more reader, see the meaning note). `g` is not
changed between the two passes of step 4: the second pass obtains it
again from section 2.3.

Size of a run: 2078 accesses with the emulator's stock detector model
(seed 0, simple I2C model, PA code changed once).

### 2.2 Transmit set-up

Part of the routine above (the original has the same instructions
twice, once for the reference channel and once for the others). Input:
`g`.

1. TX calibration mode on (`spec/cal_tx_power.md` 1.1) with `m` = 1.
   So entry 54 receives (current Wi-Fi PA code OR 0x100, current
   Wi-Fi baseband gain), and because bit 8 is set it reads bus word
   (1, 1) through entry 47 and writes it back with bit 1 set
   (`spec/init_defaults.md` 3.9); then the TX DC row of the Wi-Fi
   baseband gain is forced, the sample clock is switched on and the
   detector is switched on, exactly as 1.1 says.
2. Entry 46 with (5, 1, Bluetooth PA code), the code loaded now.
3. Entry 46 with (1, 2, `g`).
4. `v` = entry 47 with (1, 1); entry 46 with (1, 1, `u16(v OR 2)`).
5. Entry 55 with the address of `S[160]`: the four words `S16[160]`,
   `S16[162]`, `S16[164]`, `S16[166]`, row 1 of the Bluetooth TX DC
   table.

Steps 2, 3 and 5 overwrite what step 1 forced for Wi-Fi with the
Bluetooth values; step 4 repeats what entry 54 already did inside
step 1. Reproduce all of it: every one of these is bus traffic.

### 2.3 Baseband gain by index

Observed at 0x400d1618..0x400d162d. `uint16_t (uint16_t index)`; the
low 16 bits of the argument are used. No state, no hardware access.

Returns 0 for index 0, 0x20 for index 1, 0x30 for index 2 and 0x20
for every other index. (The three values are a table of uint16_t at
0x3f400850, file-local read-only data, which the Bluetooth DC and IQ
calibrations and one more routine also read.)

The only caller is section 2.1, always with 1.

### 2.4 The off-table reference on this path

The selection routine keeps its reference gain in a register that it
sets only when the PA code it is given is one of the 17 table codes
(`spec/tx_power.md` 9.1). On this path the register holds 8 when the
selection is entered: the constant of the comparison in step 4.5,
which the routine itself puts there after its last call. It is inside
the routine's own register window, so neither an interrupt nor an
earlier callee can change it. **The off-table reference is 8, always.**

The case does not arise from the entry points: the Bluetooth PA code
is 0x7a at link time, this routine is the only writer in the library,
and it stores table codes only. It arises if other code writes
0x3ffb0004 (the symbol is global).

### 2.5 Hook-level contract: `cedar_hook_bt_tx_power_cal`

- Must do nothing when flags bit 15 is set, whether or not the caller
  tests the bit first.
- Preconditions as in `spec/cal_tx_power.md` 7: ROM table installed,
  RF half done (flags bit 4), "initialised" and "keep hardware
  switching off" 1, steps B3 and B4 done, and row 1 of the Bluetooth
  TX DC table valid.
- Reads: flags; `BP[1]`; `S[64..75]` (through entry 91); the current
  Wi-Fi pair and the TX DC table row of the current Wi-Fi baseband
  gain (through calibration mode on); the Bluetooth PA code;
  `S16[160..167]`; `O`; the retune state.
- Writes: `S[138]`, `S[140]`, `S[141]`, `S[142]`, `S[143]`,
  `S16[144]`; flags bit 15; the Bluetooth PA code (only when the
  first search ends outside 16..24); the retune state (of the
  variables in 0x3ffb0000..0x3ffb02ff the channel data image and,
  transiently, 0x3ffb02a5).
- Does not touch the tone attenuation start 0x3ffb002e: the two
  search starts are constants.
- Hardware on return: tuned to channel 11 with the capacitor
  registers of channel group 8..11; tone off; calibration mode off
  (bus memory-driven, sample clock off); detector left on.
- The helpers keep no state. `cedar_hook_bt_tx_power_cal` can be
  replaced on its own; it needs the routines of
  `spec/cal_tx_power.md` 1 and 2 and the selection of
  `spec/tx_power.md` 9 with an explicit reference argument.

**Meaning (not normative).**

- What is measured: the tone attenuation at which the detector reads
  46 units (11.5 dBm in the 0.25 dBm unit of
  `spec/cal_tx_power.md` 2), with the transmitter set up as for
  Bluetooth: Bluetooth PA code, baseband gain code 0x20, the
  Bluetooth DC corrections (**Known** from the steps, on the units of
  `spec/cal_tx_power.md`). The result is relative to `base` = 11
  where Wi-Fi uses 43, 32 units (8 dB) less: **Guess** the same idea
  (the tone attenuation that corresponds to a modulated signal at
  digital gain 0) for the Bluetooth modulator, whose constant-envelope
  signal has no peaks to leave room for.
- Tone step 32 is a quarter of the 128 used for Wi-Fi: a tone 1.25
  MHz from the carrier on the reading of `spec/cal_tx_power.md` 0
  (**Known** arithmetic on that reading). **Guess**: 5 MHz would be
  outside the narrow Bluetooth transmit filter.
- `S[138]`, "Bluetooth TX attenuation": that attenuation on the
  reference channel. The slot table of `spec/init_baseband.md` 4.3
  subtracts it from the analogue gain it asks for, so a transmitter
  that is stronger than nominal gets less analogue gain (**Known**
  arithmetic there).
- The window 16..24 and `x = 20 - r`: as in the Wi-Fi calibration
  (`spec/cal_tx_power.md` 5.3), the PA code is kept when the result
  is within 4 units (1 dB) of 20; otherwise the code whose table gain
  moves the result to about 20 is selected and the measurement is
  repeated once (**Known** steps, **Likely** intent). The Wi-Fi
  window is 12..28.
- Channels: 7 is 2442 MHz, the middle of the Bluetooth band
  (2402..2480 MHz). 1, 3 and 11 are 2412, 2422 and 2462 MHz
  (**Known** arithmetic). `S[140]`, `S[141]`, `S[142]` are how much
  more (positive) or less attenuation those frequencies need than
  the reference, as int8_t in 0.25 dB.
- `S[139..143]` together are a five-point table over the Bluetooth
  channel index (0..78, 2402 MHz + index): an exported routine at
  0x400d89e4..0x400d8aa3 (not specified, section 4 group C)
  interpolates linearly between index 10 (`S[140]`), 20 (`S[141]`),
  40 (`S[139]`), 60 (`S[142]`) and 78 (`S[143]`), and uses the end
  values outside. Those indexes are exactly 2412, 2422, 2442, 2462
  and 2480 MHz. So `S[139]` is the reference channel's own
  difference, which is 0 by definition and is why nothing writes it,
  and `S[143]` (2480 MHz) is not measured but copied from 2462 MHz
  (**Known** from reading that routine; it was not traced).
- Search starts 35 and 25: **Guess** 35 is where a nominal chip is
  expected to end (result 24, the top of the window); why the other
  channels start 10 units lower is not known.
- The second pass uses `m` = 1 in "calibration mode on" like the
  first; bit 1 of bus word (1, 1) is **Guess** a Bluetooth-mode
  switch of the transmit chain (the Wi-Fi calibrations leave it
  clear).
- An oddity with a consequence (**Known** from the steps and the
  emulator, **Likely** unintended): the Bluetooth PA code is not in
  the saved block and so not in the stored calibration data. A boot
  that calibrates may change it (step 4.6) and its apply part then
  uses the new code. A later boot from stored data with `cal_mode`
  none skips this routine, starts from 0x7a again and combines it
  with an `S[138]` that was measured with the other code. The eight
  Bluetooth level entries of that boot then differ from those of the
  calibrating boot by the gain difference of the two codes. Nothing
  differs when the first search lands inside 16..24.

## 3. Three exported functions outside the init path

None of them is called from inside the library by anything on the
paths of `register_chipv7_phy`, `phy_wakeup_init` or `phy_close_rf`.

### 3.1 Rerun the RX gain set-up

Observed at 0x400d2820..0x400d283d. `void (uint8_t k)`; the low 8
bits of the argument are used.

1. Load the flags, AND with 0xfffdfddf (clears bits 5, 9 and 17),
   store.
2. RX gain driver (`spec/init_baseband.md` 6.2) with (`freq` = 2437,
   `k`).

In the terms of 6.2: bit 9 clear makes it retune the synthesiser to
2437 MHz (entry 63) and generate both gain tables again; bit 17 clear
makes it run the Wi-Fi RX DC calibration again (the RX IQ step inside
keeps its own bit 10, which is not cleared here); bit 8 is left as it
is, so the Bluetooth RX DC calibration runs only if it never ran;
bit 5 clear rewrites the gain memory; the four register updates
follow. `n_bb` (0x3ffb0012) becomes 22 for `k < 3` and 28 otherwise,
and the RF gain setting for the top entries (0x3ffb001d) becomes
`WIFI_RF[11 - k]`. Value range of `k`: 0..11, as in 6.2.

The routine takes no critical section, does not bracket the AGC and
does not go back to the channel that was tuned: all of that is left
to the caller.

It is a global symbol of the original. No library searched imports
it and no open source names it; its only caller is 3.2.

### 3.2 `rx_gain_level`

Observed at 0x400d2844..0x400d2857. `void (bool level)`; the low 8
bits of the argument are used.

Calls 3.1 with `k` = 3 if `level` is not zero, with `k` = 0 if it is
zero.

### 3.3 `phy_bt_power_track`

Observed at 0x400da438..0x400da44b. `void (bool enable)`.

1. Store the low byte of the argument, as it is (not reduced to 0 or
   1), in the byte at 0x3ffb02a4.
2. Temperature sensor set-up (`spec/init_baseband.md` 5): four
   read-modify-writes of 0x3ff4884c.

Eight accesses, whatever the argument.

### 3.4 Additions to `spec/interface.md`

Searched for importers by symbol name: ESP-IDF v6.1.1 open sources
(`components/**/*.c`, `*.h`), CedarMAC (`main`, `components`), and
the undefined symbols of `librtc.a`, `librftest.a`, `libbttestmode.a`
(esp_phy), `libcore.a`, `libespnow.a`, `libmesh.a`, `libnet80211.a`,
`libpp.a`, `libsmartconfig.a`, `libwapi.a` (esp_wifi) and
`libbtdm_app.a` (Bluetooth controller,
`components/bt/controller/lib_esp32`).

None of the three is imported by the CedarMAC image, by the `esp_phy`
component or by `librtc.a`; a Wi-Fi-only replacement does not have to
export them. For an image with the Bluetooth controller or the RF
test library:

| Symbol | Signature | Imported by | When called |
|--------|-----------|-------------|-------------|
| `phy_bt_power_track` | `void (bool enable)` | `libbtdm_app.a` (`rf_espressif.o`), `libbttestmode.a`, `librftest.a` | Bluetooth controller RF set-up (**Likely**) and test commands |
| `rx_gain_level` | `void (bool level)` | `librftest.a` | RF test command |
| `set_tx_gain_table_bt` | `void (void)` | `libbttestmode.a`, `librftest.a` | the driver of step B10 (section 1), called again by the test libraries |

The function of 3.1 needs no link name of its own: only
`rx_gain_level` reaches it.

The signatures are from the original's debug information; no open
header declares these functions for the ESP32.

Data that crosses the boundary: `librftest.a` imports the byte at
0x3ffb02a4 as a data symbol as well, together with 28 other
variables of the library (among them the saved block, the board
parameter block, the current pair, 0x3ffb002e and `g_phyFuns`); the
layout of `spec/state.md` is therefore an interface for that library
too. `libbttestmode.a` imports `g_phyFuns` and the byte at
0x3ffb004f.

One more finding of the search that belongs in `spec/interface.md`
2.2: CedarMAC's `components/cedarmac/csi.c` (built in the CSI role)
calls `phy_chan_dump_cfg` and `phy_chan_filt_set`, declared there as
`void (int manual, int shift, int legacy, int ht, int stbc)` and
`void (int filter, int merge)`. Both are exported by the original,
neither is in the list of 25 and neither has a specification
(section 4, group D). `radio_phy.c` also calls `phy_set_most_tpw`,
`phy_get_most_tpw` and `set_rx_sense`, which `spec/runtime.md`
specifies but `spec/interface.md` 2.2 does not list.

**Meaning (not normative).**

- 3.1 and 3.2: `k` is the number of top Wi-Fi RF gain settings left
  out (`spec/init_baseband.md` 6.2). "Level 1" is what init does
  (`k` = 3: RF gain up to 0x50, 28 baseband steps); "level 0"
  restores the full RF gain range (up to 0x5c, 22 baseband steps),
  the link-time values of `spec/state.md` (**Known** arithmetic).
  **Guess**: a switch between a receiver that tolerates strong
  off-channel signals (less RF gain) and one with the best
  sensitivity, offered to the RF test firmware for measuring both.
- 3.2 costs a Wi-Fi RX DC calibration (5221 accesses for level 1 and
  5563 for level 0 in the simple I2C model, 18156 and 18498 with the
  I2C master modelled, in the runs of section 6) and
  leaves the synthesiser at 2437 MHz: a test function, not something
  to call on a running link (**Likely**).
- 3.3: the byte at 0x3ffb02a4 is "Bluetooth TX power tracking
  enabled". Its readers are the periodic Bluetooth tracking entry
  `bt_track_pll_cap` (0x40083c54, imported by `libbtdm_app.a`), which
  runs the power tracking step only when the byte is not zero, and a
  Bluetooth gain forcing routine (0x400d1684) (**Known** from the
  references in the reference ELF; neither was traced). The power
  tracking uses the temperature sensor, hence the set-up
  (**Likely**).

## 4. Exported functions without a specification

Method. The export list is the 282 global function symbols of the
reference ELF (`symbols.txt`, types `T` and `W`; 52567 bytes; the
library's file-local functions are not exported and not listed). A
function counts as specified when a file under `spec/` gives its
steps: found by its start address after "Observed at", or, for 61
functions that are cited in another way, by reading the place. What
is left:

| | Functions | Bytes |
|---|---:|---:|
| exported | 282 | 52567 |
| specified before this file | 162 | 32656 |
| specified in this file (sections 2.1, 2.3, 3.1, 3.2, 3.3) | 5 | 594 |
| **without a specification** | **115** | **19317** |

"Specified before" includes three functions that no file cites by
address but whose behaviour is inside another procedure's steps:
0x40081de4..0x40081e17 (52, replaced entry 67, `spec/tx_power.md` 8
step 2), 0x40082430..0x40082488 (89, the two digital gain registers,
`spec/tx_power.md` 7 step 6.3) and 0x400db414..0x400db436 (35, four
bytes to a word, `spec/cal_data.md` 3). It was not checked that every
specification counted here is complete.

The 115 by group:

| Group | What | Functions | Bytes |
|-------|------|----------:|------:|
| A1 | TX DC and TX IQ calibration, Wi-Fi and Bluetooth forms (units 7 and 10) | 8 | 1800 |
| A2 | RX DC and RX IQ calibration (units 12 and 13) | 11 | 4834 |
| B | Replaced ROM-table entries outside the specified paths | 6 | 507 |
| C | Bluetooth run time: tracking, forcing, per-channel gain, RX spur | 22 | 4032 |
| D | Wi-Fi run time not used by the default CedarMAC image | 33 | 2676 |
| E | Test, diagnostics and prints | 20 | 3981 |
| F | Small helpers, wrappers and empty functions | 15 | 1487 |

By importer (a function can have several): `librftest.a`
33 functions (4316 bytes), `libbttestmode.a` 7 (489), `libpp.a` 4 (467),
`libbtdm_app.a` 2 (126), CedarMAC 2 (365), `libnet80211.a` 1 (19);
74 functions (14198 bytes) have no importer in anything searched.

What this means for a build without the original library:

- **Needed by every such build:** groups A1 and A2 (19 functions,
  6634 bytes, plus the file-local Bluetooth DC and IQ parts and the ROM
  functions they use). They are the calibrations still behind hooks.
  Nothing imports them by name; they are reached from
  `register_chipv7_phy`.
- **Needed by CedarMAC with CSI:** `phy_chan_dump_cfg` and
  `phy_chan_filt_set` (group D, 365 bytes, register writes only).
- **Needed only with Espressif's Wi-Fi MAC:** the `libpp.a` and
  `libnet80211.a` imports of group D.
- **Needed only with the Bluetooth controller:** in group C the two
  `libbtdm_app.a` imports and what they call (0x40083bf0, 0x40083990,
  0x40080844), about 400 bytes together; plus `phy_bt_power_track`
  of section 3.3.
- **Needed only with the RF test libraries:** the rest of groups C, D
  and E that `librftest.a` or `libbttestmode.a` import.
- **No user found:** group F, the functions without importer in C,
  D and E, and group B. The six replaced entries of group B are
  reached only through the table; the call inventory shows no caller
  among the specified procedures (entry 32 is called by the noise
  floor routine of group D). ROM functions that call through those
  entries have since been searched (`spec/standalone.md` 2.4): five
  have no ROM caller and the sixth, entry 100, only one that nothing
  calls. The six are specified in `spec/standalone.md` 2.3, and
  `phy_chan_dump_cfg`, `phy_chan_filt_set`, `phy_enable_low_rate`,
  `phy_change_channel_nomac`, `bb_wdt_get_status`, `ant_wifitx_cfg`
  and `ant_wifirx_cfg` of group D in 1.4 there.

The link name is given where an importer or an ESP-IDF or CedarMAC
source file uses it (42 of the 115); the others are identified by
address only. The last column is from the prototype, the registers
and I2C blocks the function touches and a quick reading; it was not
checked in the emulator and is **Likely** at best.

### A1. TX DC and TX IQ calibration, Wi-Fi and Bluetooth forms (units 7 and 10)

8 functions, 1800 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x400d1638..0x400d164a | 19 |  | none | tests flags bit 12, then calls the file-local Bluetooth TX DC calibration (0x400d0584) |
| 0x400d1654..0x400d1666 | 19 |  | none | tests flags bit 11, then calls the file-local Bluetooth TX IQ calibration (0x400d0650) |
| 0x400d2870..0x400d294b | 220 |  | none | TX IQ calibration driver, step B7 (flags bit 14) |
| 0x400d6744..0x400d675d | 26 |  | none | replaced entry 68: baseband gain index to gain code (inverse of entry 67) |
| 0x400d679c..0x400d694a | 431 |  | none | replaced entry 70: TX DC search for one setting (reads 0x3ff4e04c) |
| 0x400d6ad0..0x400d6b9f | 208 |  | none | replaced entry 78: one pair of tone power measurements for the TX IQ search |
| 0x400d6ba4..0x400d6d2a | 391 |  | none | TX IQ search over gain and phase mismatch (entries 78 and the IQ register write) |
| 0x400d6d60..0x400d6f45 | 486 |  | none | one TX IQ calibration (set-up, DC, search, result); used by the Wi-Fi and the Bluetooth form |

### A2. RX DC and RX IQ calibration (units 12 and 13)

11 functions, 4834 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x400d08ec..0x400d0c2e | 835 |  | none | RX IQ calibration: loopback tone, IQ estimator, RX IQ words (unit 13, flags bit 10) |
| 0x400d0c34..0x400d0ce5 | 178 |  | none | orders the per-channel RX DC results |
| 0x400d0d20..0x400d10e1 | 962 |  | none | RX DC sweep over RF gain settings and channels |
| 0x400d1330..0x400d155f | 560 |  | none | RX DC calibration driver for one mode (Bluetooth or Wi-Fi); the Wi-Fi run contains the RX IQ step |
| 0x400d6f80..0x400d7016 | 151 |  | none | replaced entry 81: IQ estimator on, with a sample count (0x3ff46060, 0x3ff4607c) |
| 0x400d7028..0x400d705b | 52 |  | none | replaced entry 82: IQ estimator off |
| 0x400d7078..0x400d70ed | 118 | `ram_dc_iq_est` | librftest.a | replaced entry 83: DC estimate from the estimator registers 0x3ff460dc..0x3ff460e4 |
| 0x400d7120..0x400d7412 | 755 |  | none | replaced entry 84: RX DC offset search through the parallel bus |
| 0x400d7418..0x400d747b | 100 |  | none | DC estimate helper of the calibration step (through entry 83) |
| 0x400d7498..0x400d78d7 | 1088 |  | none | one RX DC calibration step for one gain setting |
| 0x400db1d8..0x400db1fa | 35 |  | none | synthesiser retune only, for a channel number (used by the RX DC sweep) |

### B. Replaced ROM-table entries outside the specified paths

6 functions, 507 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x40082e44..0x40082e5a | 23 |  | none | replaced entry 100: table look-up, index 1..6 to a gain byte, 5 otherwise |
| 0x400d0318..0x400d038d | 118 |  | none | replaced entry 18: test tone given in MHz, converted to a step and passed to entry 17 |
| 0x400d039c..0x400d03bf | 36 |  | none | replaced entry 23: one option bit of the MAC-side register 0x60033c6c from its argument |
| 0x400d03d0..0x400d040d | 62 |  | none | replaced entry 31: returns a noise floor figure from 0x3ff5c050 and 0x3ff5d050 |
| 0x400d0450..0x400d0539 | 234 |  | none | replaced entry 32: waits for and returns the hardware noise measurement (0x3ff5c018, 0x3ff5c050, microsecond counter); called by the noise floor routine 0x400d2274 |
| 0x400d0544..0x400d0565 | 34 |  | none | replaced entry 20: sets a 40 MHz field to 1 when its argument is not zero (`spec/narrowband.md`) |

### C. Bluetooth run time: tracking, forcing, per-channel gain, RX spur

22 functions, 4032 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x40080844..0x40080853 | 16 |  | none | global guard of the apply part: when "Bluetooth gain forced" is 0, calls 0x40080818 (`spec/init_baseband.md` 4.2) |
| 0x40083990..0x40083a58 | 201 |  | none | Bluetooth TX power correction from the synthesiser capacitor drift (reads 0x3ff4e0c0, 0x3ff4e0c4) |
| 0x40083bf0..0x40083c2a | 59 | `bt_track_tx_power` | libbttestmode.a | Bluetooth TX power tracking step: capacitor and temperature corrections into the attenuation offset 0x3ffb029e, then the guard above |
| 0x40083c54..0x40083cbd | 106 | `bt_track_pll_cap` | libbtdm_app.a, libbttestmode.a; ESP-IDF `bt.c` | periodic Bluetooth tracking entry: synthesiser capacitor tracking with the sequencer paused, then the power tracking step when 0x3ffb02a4 is not zero |
| 0x400d1564..0x400d1613 | 176 |  | none | adjusts a Bluetooth baseband gain and digital attenuation pair; no hardware access |
| 0x400d1684..0x400d170e | 139 | `force_bttx_gain` | librftest.a | forces or releases the Bluetooth TX gain: sets 0x3ffb0038, writes the gain memory entries and attenuation registers with given PA, baseband and digital values |
| 0x400d1720..0x400d17c0 | 161 | `phy_bttx_low_power` | librftest.a | test preset: low-power Bluetooth TX by level (I2C 0x6b, TX capacitor registers, then the force routine) |
| 0x400d4c70..0x400d4cd3 | 100 | `btpwr_backoff` | librftest.a | Bluetooth TX power backoff: rewrites the attenuation registers with an offset |
| 0x400d5148..0x400d556d | 1062 |  | none | power and SNR from the estimator registers 0x3ff46080.. (64-bit division) |
| 0x400d55ac..0x400d5783 | 472 |  | none | tone correlation power measurement with the IQ estimator (64-bit result) |
| 0x400d57b8..0x400d5880 | 201 | `get_spur4m_pwr` | librftest.a | spur power at one offset through the tone correlator |
| 0x400d5898..0x400d596c | 213 | `rx_spur_cal` | librftest.a | spur measurement loop over a setting of I2C 0x66 |
| 0x400d598c..0x400d5a00 | 117 |  | none | writes a frequency memory record for a Bluetooth channel with crystal and bandwidth options (0x3ff4e0c0, 0x3ff4e0c4, 0x3ff4e148) |
| 0x400d5a40..0x400d5b8a | 331 | `bt_rx_spur_opt` | librftest.a | Bluetooth RX spur optimisation: retunes, measures spur power for settings of I2C 0x68, writes records |
| 0x400d89e4..0x400d8aa3 | 192 | `set_bt_chan_cal_interp` | librftest.a | interpolates `S[139..143]` over the Bluetooth channel index (section 2, Meaning) |
| 0x400d8ab0..0x400d8ae3 | 52 | `phy_set_bt_dig_gain` | libbttestmode.a, librftest.a | Bluetooth digital attenuation for a channel: the interpolation above, then the attenuation registers |
| 0x400d9abc..0x400d9b7c | 193 |  | none | programs one I2C read-back slot of the sequencer (0x3ff4e14c, 0x3ff4e150) |
| 0x400d9bb4..0x400d9c42 | 143 |  | none | prints the frequency memory read back from the hardware |
| 0x400da37c..0x400da389 | 14 |  | none | stores its argument at 0x3ffb0030 (nothing else) |
| 0x400da394..0x400da3a7 | 20 | `phy_bt_pll_track` | libbtdm_app.a, libbttestmode.a | stores its argument at 0x3ffb0031 and calls 0x40083a7c |
| 0x400db3c0..0x400db3d9 | 26 |  | none | inverse of section 2.3: gain code 0 gives 0, 0x30 gives 2, anything else 1 |
| 0x400db3dc..0x400db401 | 38 |  | none | converts a baseband gain code to a gain figure; no state |

### D. Wi-Fi run time not used by the default CedarMAC image

33 functions, 2676 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x400806d0..0x400806f3 | 36 | `bb_wdt_rst_enable` | librftest.a | bit 31 of 0x3ff5d040 from its argument (baseband watchdog reset enable) |
| 0x40080760..0x4008076f | 16 | `bb_wdt_get_status` | libpp.a | returns 0x3ff5d008 (baseband watchdog and ownership status) |
| 0x40080d9c..0x40080de2 | 71 |  | none | antenna register defaults (0x3ff5c030, 0x3ff5c11c, 0x3ff5c120) |
| 0x40081594..0x400815c1 | 46 |  | none | baseband watchdog configuration (0x3ff5d03c, 0x3ff5d040) |
| 0x400d1a00..0x400d1a26 | 39 |  | none | MHz to channel number (ROM entry), then the channel change with MAC handling |
| 0x400d1a30..0x400d1a56 | 39 |  | none | MHz to channel number, then `chip_v7_set_chan_nomac` |
| 0x400d1b48..0x400d1bbd | 118 | `set_cca` | librftest.a | CCA enable and threshold (0x3ff5c018, 0x3ff5c01c) |
| 0x400d1bc8..0x400d1bd8 | 17 |  | none | returns the low byte of 0x3ff5c01c |
| 0x400d1bf4..0x400d1c31 | 62 |  | none | CCA counter limit and clear (0x3ff5d058) |
| 0x400d1c50..0x400d1c87 | 56 |  | none | reads the CCA counters (0x3ff5d05c, 0x3ff5d060) |
| 0x400d1c90..0x400d1ca3 | 20 |  | none | returns 0x3ff5c050 [9:0] minus 1024 |
| 0x400d1cb8..0x400d1ce7 | 48 |  | none | returns an RSSI figure from 0x3ff5c050 and 0x3ff5c06c |
| 0x400d2274..0x400d2376 | 259 | `noise_init` | librftest.a | noise floor measured on channels 1, 6, 11, lowest kept (flags bit 21; `spec/init_overview.md` 2) |
| 0x400d2384..0x400d23ae | 43 | `target_power_backoff` | librftest.a | user backoff: adjusts `S16[182]` by the change, stores the backoff at 0x3ffb0046, reruns the per-channel digital gain (`spec/tx_power.md` 3) for the current channel |
| 0x400d23c4..0x400d249f | 220 |  | none | RX capacitor option of I2C 0x64 on or off, then the RX compensation of the current channel |
| 0x400d2968..0x400d29c8 | 97 |  | none | three long-range 802.11b receiver bits from one argument (`spec/narrowband.md`) |
| 0x400d2a9c..0x400d2ae2 | 71 |  | none | stores the two transmit filter corner parameters, one of two pairs by its argument (`spec/cal_synth_rc.md`) |
| 0x400d2c20..0x400d2c42 | 35 | `wifi_rifs_mode_en` | librftest.a | bit 0 of 0x3ff5c0f4 from its argument (RIFS reception) |
| 0x400d2c8c..0x400d2d58 | 205 | `phy_chan_filt_set` | libpp.a; CedarMAC `csi.c` | CSI options: channel filter and LTF merge (0x3ff5c074, 0x3ff5cc0c, 0x3ff5cd04, 0x3ff5cd08; `spec/narrowband.md`) |
| 0x400d2d64..0x400d2d74 | 17 | `phy_get_tx_rate` | libbttestmode.a, librftest.a | returns 0x3ff4e060 [30:24] (rate code of the last transmitted frame) |
| 0x400d3d88..0x400d3dd0 | 73 | `phy_get_rx_freq` | librftest.a | frequency offset from a rate code and a frame information word; arithmetic only |
| 0x400d46e4..0x400d4783 | 160 | `phy_chan_dump_cfg` | libpp.a; CedarMAC `csi.c` | CSI dump configuration: scale and which LTFs are captured (0x3ff5cd0c) |
| 0x400d48bc..0x400d4914 | 89 | `chan14_mic_enable` | librftest.a | channel-14 filter handling: enable and power argument, then the channel-14 configuration |
| 0x400d4ad4..0x400d4b29 | 86 | `phy_enable_low_rate` | librftest.a, libpp.a | long-range mode on; counterpart of `phy_disable_low_rate` (0x3ff5c860, 0x3ff5c87c, slot table) |
| 0x400d4bcc..0x400d4c5c | 145 | `phy_close_pa` | librftest.a | forces the PA off or releases it (0x3ff4609c, 0x3ff460a0) |
| 0x400d66fc..0x400d670c | 17 | `RFChannelSel` | libbttestmode.a, librftest.a | channel change with MAC handling, by channel number |
| 0x400d6714..0x400d6726 | 19 |  | none | channel change by frequency in MHz, with MAC handling: calls 0x400d1a00 |
| 0x400d672c..0x400d673e | 19 | `phy_change_channel_nomac` | libnet80211.a | channel change by frequency in MHz, without MAC handling: calls 0x400d1a30 |
| 0x400d8d88..0x400d8dea | 99 |  | none | frequency offset estimate of the last frame (0x3ff5c83c or 0x3ff5cc88 by rate, 0x600330a8) |
| 0x400dabe4..0x400daca1 | 190 |  | none | hardware frequency switching on or off (0x3ff4e0c4, 0x3ff4e168, 0x3ff5c07c) |
| 0x400db22c..0x400db2cf | 164 |  | none | writes the channel data of a channel code and triggers the retune (0x3ff4e0c4) |
| 0x400db2e8..0x400db325 | 62 |  | none | releases a directly forced channel code (critical section, sequencer resumed) |
| 0x400db338..0x400db35d | 38 |  | none | retunes to a channel code directly (critical section, sequencer paused; `spec/narrowband.md`) |

### E. Test, diagnostics and prints

20 functions, 3981 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x40081d9c..0x40081de1 | 70 | `get_target_power_offset` | librftest.a | rate to level look-up; its 802.11g branch is the map of `spec/tx_power.md` 6 step 1 |
| 0x4008235c..0x400823a2 | 71 | `get_rate_target_power` | librftest.a | rate code to target power from the per-class table 0x3ffb0280 |
| 0x40084428..0x40084447 | 32 |  | none | rate code to a tracking offset (-2 or 0) |
| 0x400d17f0..0x400d193a | 331 | `phy_wifitx_low_power` | librftest.a | test preset: forced low-power Wi-Fi TX gains by level (0x3ff46004, 0x3ff46008) |
| 0x400d1994..0x400d19cf | 60 | `set_tx_dig_gain` | librftest.a | forces a digital TX gain: 0x3ff46000 [9:2] value, bit 0 enable |
| 0x400d2038..0x400d20b0 | 121 | `phy_get_txpwr_param` | librftest.a | copies TX power state (backoff, gains, tracking values) to six output pointers |
| 0x400d2fb4..0x400d2fdd | 42 | `uart_wait_idle` | librftest.a | waits until a UART transmitter is idle |
| 0x400d378c..0x400d37a5 | 26 | `phy_version_print` | librftest.a; ESP-IDF `phy_init_esp32hxx.c` | prints the version string |
| 0x400d3ad0..0x400d3b55 | 134 |  | none | continuous-transmit test mode on (I2C 0x67; `spec/narrowband.md`) |
| 0x400d3b60..0x400d3ba9 | 74 |  | none | continuous-transmit test mode off |
| 0x400d3bb4..0x400d3bcc | 25 | `tx_cont_cfg` | librftest.a | selects one of the two routines above by its argument |
| 0x400d3bdc..0x400d3c28 | 77 | `phy_get_tx_pwr` | librftest.a | reads the detector results (entry 75), prints and returns a power figure |
| 0x400d3ca4..0x400d3d7d | 218 | `phy_init_pwr_print` | libbttestmode.a | prints TX power settings |
| 0x400d4608..0x400d46c8 | 193 | `esp_tx_state_out` | librftest.a | routes Wi-Fi and Bluetooth TX state signals to GPIOs (0x3ff45104..0x3ff45110) |
| 0x400d494c..0x400d4ab1 | 358 | `phy_get_adc_rand` | librftest.a | ADC noise mode for random number generation, on or off (`spec/narrowband.md`) |
| 0x400d5bc8..0x400d5c82 | 187 |  | none | prints the parallel bus words |
| 0x400d5d54..0x400d5f2c | 473 | `phy_reg_check` | librftest.a | prints or checks register ranges |
| 0x400d5f84..0x400d611c | 409 |  | none | prints the internal I2C registers |
| 0x400d62e4..0x400d66b1 | 974 |  | none | prints the calibration results |
| 0x400dab38..0x400daba1 | 106 |  | none | compares I2C registers with the sequencer data and prints |

### F. Small helpers, wrappers and empty functions

15 functions, 1487 bytes.

| Address range | Size | Link name | Imported by | What it appears to do |
|---------------|-----:|-----------|-------------|-----------------------|
| 0x40082e60..0x40082e77 | 24 |  | none | 802.11g rate index 8..15 through the map 5, 3, 1, 0, 6, 4, 2, 0; 0 otherwise |
| 0x40083194..0x400831a4 | 17 |  | none | global wrapper of the 26 MHz trim (`spec/init_defaults.md` 6.6) |
| 0x400831ac..0x400831c5 | 26 |  | none | I2C block number 0x62..0x6d to its select mask (the table of `spec/init_defaults.md` 2) |
| 0x40083d08..0x40083d37 | 48 |  | none | copies I2C write parameters to output pointers, chosen by an index |
| 0x400d19d4..0x400d19f7 | 36 |  | none | global wrapper of the spur coefficient computation |
| 0x400d4d7c..0x400d509c | 801 | `phy_dig_reg_backup` | ESP-IDF `phy.h`, `phy_init.c` | saves or restores digital registers to a buffer; ESP-IDF calls it only on targets with `SOC_PM_MODEM_RETENTION_BY_BACKUPDMA`, which the ESP32 is not |
| 0x400d9020..0x400d904b | 44 | `i2c_xtal_init` | librftest.a | I2C defaults of block 0x68 |
| 0x400d9050..0x400d90db | 140 |  | none | I2C defaults of block 0x63 |
| 0x400d93d8..0x400d9435 | 94 |  | none | six 2-bit arguments into I2C 0x66 registers 8 and 9 (`spec/narrowband.md`) |
| 0x400d943c..0x400d948f | 84 |  | none | I2C defaults of blocks 0x66 and 0x67 (`spec/narrowband.md`) |
| 0x400d9494..0x400d9507 | 116 |  | none | I2C defaults of block 0x6b |
| 0x400db404..0x400db408 | 5 |  | none | empty |
| 0x400db40c..0x400db410 | 5 |  | none | empty |
| 0x400db500..0x400db529 | 42 |  | none | unpacks a 16-bit IQ word into two signed bytes |
| 0x400db52c..0x400db530 | 5 |  | none | empty |

## 5. State

Addresses in the reference ELF. All variables are global symbols in
the original (`symbols.txt`: upper-case type letters).

Already listed in `spec/state.md`, `spec/cal_tx_power.md` 8 or
`spec/init_baseband.md` 9, with the access made here:

| Address | Type | Meaning | Access |
|---------|------|---------|--------|
| 0x3ffb0058 (`S[0]`) | uint32_t | calibration-done flags | bit 15 read and set, section 2.1; bits 5, 9, 17 cleared, section 3.1 |
| 0x3ffb0098 (`S[64]`) | uint8_t[12] | TX capacitor values | read (entry 91) |
| 0x3ffb0064 (`S[12]`) | uint16_t[5][4] | TX DC table | read (calibration mode on) |
| 0x3ffb00f0 (`S[152]`) | uint16_t[3][4] | Bluetooth TX DC table | row 1 (`S16[160..167]`) read |
| 0x3ffb0008 | uint16_t[2] | current analogue gain pair (Wi-Fi) | read |
| 0x3ffb0252 | uint16_t | detector offset `O` | read |
| 0x3ffb01a9 (`BP[1]`) | uint8_t | crystal select | read |
| 0x3ffb0034 | pointer | `g_phyFuns` | read |
| 0x3ffb0012, 0x3ffb001d | uint8_t | `n_bb`, RF gain setting for the top entries | written through section 3.1 |

New here, or described more exactly than before:

| Address | Type | Size | Meaning | Initial | Access |
|---------|------|-----:|---------|--------:|--------|
| 0x3ffb0004 | uint16_t | 2 | Bluetooth PA code. Not part of the saved block: every boot starts from the initial value | 0x7a | read; written in 2.1 step 4.6 |
| 0x3ffb00e2 (`S[138]`) | uint8_t (values -11..89 as int8_t) | 1 | Bluetooth TX attenuation on the reference channel (2442 MHz) | 0 | written, 2.1 |
| 0x3ffb00e3 (`S[139]`) | int8_t | 1 | attenuation difference at 2442 MHz; written by nothing, read by the interpolation at 0x400d89e4 | 0 | none |
| 0x3ffb00e4 (`S[140]`) | int8_t | 1 | attenuation difference at 2412 MHz (channel 1) | 0 | written, 2.1 |
| 0x3ffb00e5 (`S[141]`) | int8_t | 1 | the same at 2422 MHz (channel 3) | 0 | written, 2.1 |
| 0x3ffb00e6 (`S[142]`) | int8_t | 1 | the same at 2462 MHz (channel 11) | 0 | written and read, 2.1 |
| 0x3ffb00e7 (`S[143]`) | int8_t | 1 | the same for 2480 MHz: a copy of `S[142]` | 0 | written, 2.1 |
| 0x3ffb00e8 (`S[144]`) | uint16_t | 2 | Bluetooth baseband gain code; this routine always stores 0x20 | 0 | written, 2.1 |
| 0x3ffb02a4 | uint8_t | 1 | Bluetooth TX power tracking enabled | 0 | written, 3.3 |

`spec/init_overview.md` 8 names "139..141 (per-channel differences),
142, 143": the differences are 140..142, 139 is the unwritten
reference entry and 143 the copy.

File-local in the original: only read-only tables, whose contents are
in the steps (4 bytes at 0x3f4008d8, section 2.1; 3 uint16_t at
0x3f400850, section 2.3; the PA table of `spec/tx_power.md` 9). The
five functions specified here (0x400d87e0, 0x400d1618, 0x400d2820,
0x400d2844, 0x400da438) are global. The driver of section 1 calls
three file-local functions (0x400d0584, 0x400d0650, 0x40080818); they
are not part of this file.

## 6. How this was checked

A model of sections 2.1 to 2.4 was written in Python from the steps
above, on top of the helper models that were written for
`spec/cal_tx_power.md` (calibration mode, bus entries, tone, detector,
attenuation search, entry 91; the retune is not modelled, its
accesses are skipped by call origin). The original was run in the
emulator (`analysis/emu`, register model `--stale real`, which is
the default), the routine at 0x400d87e0 was bracketed (state before,
every access with its call chain, state after), and the model was
replayed over the bracket: reads take their value from the trace and
must have the same address and kind (through
`esp_dport_access_reg_read` or plain); writes, I2C accesses and
delays must be identical; at the end the model's image of
0x3ffb0000..0x3ffb02ff must equal the original's except for the
channel data image and 0x3ffb02a5, which the retune writes. Scratch
code, not in the repository. The detector models "seed", "rand",
"radio" and "busy" are those of `spec/cal_tx_power.md` 9; "volatile"
is the emulator option.

Whole initialisation, `register_chipv7_phy` with ESP-IDF's default
init data:

| Mode | Model | Seeds | Accesses compared | First search | Result |
|------|-------|-------|------------------:|--------------|--------|
| full | forced, fold, burst; seed detector | 0..9 | 23196 | 9 above the window, 1 below | identical |
| full | the same; rand, busy | 0..9 | 28957 | 9 above, 1 below | identical |
| full | radio, busy | 0..29 | 73514 | 3 inside, 26 above, 1 below | identical |
| full | forced, fold, **i2c**; seed detector | 10..14 | 16024 | 3 above, 2 below | identical |
| full | i2c; radio, busy | 80..84 | 14550 | 5 above | identical |
| full | "zero" defaults | 20..24 | 11030 | 5 above | identical |
| full | burst, **volatile**; radio | 40..45 | 13979 | 6 above | identical |
| full | i2c, volatile; seed | 40..42 | 8196 | 2 above, 1 below | identical |
| partial, stored data of the first row | radio | 0..2 | 6802 | 1 inside, 2 above | identical |
| none, stored data | seed | 0..2 | 0 | routine returns at once | state unchanged |

Direct calls of 0x400d87e0 on a machine that had completed a full
init, with random state (Bluetooth PA code: table codes and others,
among them 0x5e, 0x79, 0x17a, 0xff and random 16-bit values; Wi-Fi
pair with and without bit 8, baseband gains of all five rows; `O`
0x120 or 0x138; random `S[12..51]`, `S[64..75]`, `S[138..175]`; flags
bit 15 set in a tenth of the cases; tone mode bit 29 of 0x3ff460b8
set or clear; random bus read-back word), a random argument, and a
table-driven detector that follows the tone attenuation and, in half
of the cases, the gain of the Bluetooth PA code: 900 cases on six
seeds with the simple I2C model and 120 on two seeds with the I2C
master modelled, 2559496 accesses. All identical. Both directions of
every comparison were reached:

| Step | Outcome | Cases |
|------|---------|------:|
| 1 | bit 15 set (return) | 121 |
| 4.5 | first search inside 16..24 | 144 |
| 4.5 | below 16 | 491 |
| 4.5 | above 24 | 264 |
| 4.5 | second pass (`pass` = 1) | 755 |
| 4.6 | PA code not in the table (reference 8) | 153 |

The reference of section 2.4 was confirmed by running the model of
one seed (150 cases) with 0 instead of 8: 7 of its 18 off-table cases
then diverge from the original at the bus write of the new PA code.

Section 2.3 was called directly with 0..7, 0xffff, 0x10000..0x10003,
0x80000001 and 0xffffffff: results as specified.

Branch coverage on the original, from the set of executed instruction
addresses over all runs above: every instruction of
0x400d87e0..0x400d89d5 and 0x400d1618..0x400d162d was executed, and
each of the five conditional branches of the first has two distinct
successors that were both executed. In the selection
routine in Bluetooth mode both ends of the table search were reached
("the first entry is already below `x`" and "no entry below `x`",
the latter with low-gain codes as the current code). Not reached,
with the reason:

- the abandoned branch of the selection noted in `spec/tx_power.md`
  9;
- in the driver of section 1, "Bluetooth gain forced" not zero (no
  run set 0x3ffb0038).

Section 3: two machines with the same seed after the same full init;
on one the exported function was called, on the other the steps of
section 3 were done by hand (flags masked, or the byte stored, in
memory; then the procedure of `spec/init_baseband.md` called at its
address). Access traces, the image of 0x3ffb0000..0x3ffb02ff, the
register model and the I2C model had to be equal after every call.
Calls: 3.1 with 3, 0, 1, 2, 0x103, 0x100, 5, 11, 3; 3.2 with 1, 0,
0x100, 0xff, 3; 3.3 with 1, 0, 0x1ff, 0x100, 0x80000055. Seeds 0, 1,
2 (forced, fold, burst), 3 (forced, fold, i2c) and 4 (forced, fold,
i2c, volatile): all identical, 19 calls each.

Registers read without having been set (`--stale-log`, register
model "real"): no such read inside the address ranges of this file
in any run. The one read the tool lists during a full init is in ROM
entry 89 (0x40005be7, four times, value left by entry 17), which
belongs to the RX IQ calibration. The reference of section 2.4 is
not in the list because the routine writes the register itself after
its last call; that it is 8 was established by the comparison above.

Repeatable with the committed tools (the bracket and the model are
scratch; these show the traces and the stale reads):

    analysis/emu/trace_orig.py --model forced,fold,i2c,volatile --origin \
        --stale real --stale-log --cal-out full.bin \
        register_chipv7_phy @init @cal full
    analysis/emu/trace_orig.py --model forced,fold,i2c --origin \
        --stale-log --then 'phy_bt_power_track 1' --then 'rx_gain_level 1' \
        --then 'rx_gain_level 0' register_chipv7_phy @init @cal full
    analysis/emu/compare.py --hybrid --seeds 3 --stale-log init_full
    analysis/emu/compare.py --hybrid --seeds 2 \
        --model forced,fold,i2c,volatile --stale real init_full

(the last two run the routine of section 2 in the original on both
sides; they passed, 3 of 3 and 2 of 2 seeds identical).

The emulator has no radio. Nothing above says that the procedure
converges on a board, only that the steps are those of the original.
In particular the stock detector model does not react to the PA code,
so in whole-init runs the second search ends where the first did.

**The implementation compared.** `src/cedar_cal_bttx.c` (sections
2.1 to 2.4) and the three functions of section 3
(`cedar_rx_gain_rerun`, `cedar_rx_gain_level`,
`cedar_phy_bt_power_track`), written from this file, were run beside
the original with the committed tools (`analysis/README.md`, step 8).
Every access in order, the final variables, the calibration data and
the model's state must be equal; `--stale real`; models "stock"
(`forced,fold,i2c`) and "cal" (`--model-add cal`: the detector
follows the tone attenuation and the bus read-back shows the forced
words).

| What | How | Result |
|------|-----|--------|
| section 2 inside whole initialisations, every calibration ours, no hook, our table: `compare.py --seeds 8 all` (48 cases; `init_full` and its four variants, `init_partial`, `init_badsum` run it) | stock and cal, as host code and as Xtensa code (`--xt`) | 384 of 384 seed runs identical in each of the four |
| hybrid, the original's table: only this calibration ours (`--hybrid --ours bttxpower`); with our RX DC and RX IQ calibrations (`--ours rxdc,rxiq,bttxpower`); everything ours; everything ours with `--table ours` | 17 cases, 8 seeds, the same models and modes | 136 of 136 identical in each |
| section 3: cases `rx_gain_rerun` (3.1, the original called at 0x400d2820, `k` 0..11), `rx_gain_rerun_all` (the same with flags bits 8 and 10 cleared first, so that both RX DC forms and the RX IQ calibration run), `rx_gain_level` (3.2, 0 and 1), each after an initialisation from stored data; `phy_bt_power_track` (3.3; arguments 0, 1, 2, 0x55, 255) on a random state | part of `all` above | identical |
| section 2 alone: `analysis/emu/direct.py`, the original at 0x400d87e0 against ours as Xtensa code, 266 calls on 24 seeds with random state: Bluetooth PA code from table codes and others (0x5e, 0x79, 0x17a, 0xff, random 16-bit values), Wi-Fi pair with and without bit 8, both detector offsets, random TX DC rows and capacitor values, flags bit 15 set in a tenth | four models by seed | 266 of 266 identical; section 2.3 with indexes 0, 1, 2, 3, 7, 0xffff: 65 of 65 |
| one-line changes to scratch copies of the sources (`CEDAR_SRC`): eleven in section 2 (window limits 16 and 24, the aim 20, the off-table reference, the two starts, target, base, a third pass, a channel, the copy into `S[143]`) and four in section 3 | `init_full`, or the case of the function, 8 seeds, stock and cal; then `direct.py` | section 3: all four shown by both models (a `k` of 1 for level 0, bit 17 not cleared, bit 10 cleared too, the byte reduced to 0 or 1). Section 2: 6 shown by the stock model, 8 by cal; the other three by direct calls only: the upper limit 23 for 24, the lower limit 17 for 16, and the off-table reference 0 for 8, which whole initialisations cannot show because the code is 0x7a there |

So the off-table reference of section 2.4 is confirmed from the
implementation's side as well: with 0 instead of 8 direct calls with
an off-table code differ from the original on four seeds of four.

The byte of section 3.3 is in the hybrid map for import only
(`spec/hybrid_link.md` (d)), so no export carries it; the comparison
takes it from the implementation's state.

Found on the way and corrected in the emulator, not in the
implementation: started from PA code 0x00 (a table code, last
entry), our routine as Xtensa code chose another code than the
original. The interpreter of `analysis/emu` went back into a
zero-overhead loop when a taken jump landed on the loop's end
address, which the chip does not do and which compiled code relies
on to leave a search loop early (`spec/cal_rx.md` 7 has the
details). The original's traces did not change with the correction.

## 7. Open points

To be checked on hardware:

- Which way the first search goes on a real chip with PA code 0x7a:
  inside 16..24 (code kept) or not. This decides whether the oddity
  at the end of section 2's meaning note matters: Bluetooth level
  entries (gain memory 118..125 and 0x3ff4600c, 0x3ff46010) of a
  calibrating boot against those of a following boot with `cal_mode`
  none, on the same board.
- Results close to the original's between boots when the hook is
  replaced: `S[138]` within one or two units, the same Bluetooth PA
  code, `S[140..142]` within one or two units. Bit-equality is not
  expected.
- Timing: as in `spec/cal_tx_power.md` 10 (2 us settling in the
  attenuation search, no time-out on the conversion wait).
- Whether bus word (1, 1) reads back through entry 47 what entry 54
  wrote (the routine ORs bit 1 into what it reads, twice per
  set-up).

Not resolved by analysis:

- Why `base` is 11 and the starts are 35 and 25.
- What bit 1 of bus word (1, 1) switches.
- Whether anything outside the library writes the Bluetooth PA code
  (`librftest.a` does not import it; it imports 0x3ffb0038 neither,
  but reaches it through the gain forcing routine 0x400d1684).
- Section 3.1 after a full calibration reuses the RX DC words of the
  channels; whether Espressif's test firmware calls `rx_gain_level`
  on a live receiver is not known.
- Section 4: the one-line descriptions are unchecked.

## 8. Corrections to other specifications

**Applied** to the files named; the list is kept as the
record of what changed. The additions of section 3.4 are in
`spec/interface.md` 2.2 and 2.4.

- `spec/init_overview.md`, unit 10 and section 8: the power step
  retunes to channels 7, 1, 3, 11 (right) and writes `S[138]`,
  `S[140]`, `S[141]`, `S[142]`, `S[143]` and `S16[144]`. `S[139]` is
  not written; "139.. (per-channel differences), 142, 143" should
  read "140..142 (differences for channels 1, 3, 11), 143 (copy of
  142); 139 is the reference entry, never written". Of the ROM-table
  entries listed for unit 10, the power step uses, itself or through
  its helpers, 15, 17, 19, 43, 46, 47, 48, 49, 52, 54, 55, 67, 71,
  73, 75, 76, 91, 93 and 94; entry 97's routine is called directly,
  not through the table.
- `spec/init_overview.md` 10 says of the two exported functions that
  neither is imported by CedarMAC "as far as is known": confirmed.
  The first has no importer at all; it is reached through
  `rx_gain_level` (`librftest.a`). The second, `phy_bt_power_track`,
  is imported by `libbtdm_app.a`, `libbttestmode.a` and
  `librftest.a`.
- `spec/cal_tx_power.md` 1.1: "Both callers pass 0" holds for the
  callers of that file only. The Bluetooth power calibration calls
  it with 1 (section 2.2), which is the case in which entry 54 reads
  and rewrites bus word (1, 1). The routine has a fifth caller in
  the TX IQ calibration (0x400d6d60), not looked at here.
- `spec/tx_power.md` 9.1, path D: the Bluetooth TX power calibration
  is now specified and its off-table reference is 8, as the original
  always has it (section 2.4), not "not specified yet". The row
  should be split: 0 (deliberate deviation) for the Bluetooth gain
  table, 8 (as the original) for the power calibration.
- `spec/hybrid_link.md` (d), row `cedar_hook_bt_tx_power_cal`:
  "writes `S[138]`, `S[144..145]`, flag bit 15, 0x3ffb0004, channel
  data image" is short of `S[140..143]`. They did not show as changes
  in the runs made for that table because the stock detector model
  gives the same result on every channel (differences 0).
- `spec/init_baseband.md` 4.3 and 9 describe the Bluetooth PA code as
  "initially 0x7a" and read only: on a boot that calibrates it can
  have been changed by section 2.1 step 4.6 just before the slot
  table reads it.
- `spec/interface.md` 2.2 does not list `phy_chan_dump_cfg`,
  `phy_chan_filt_set` (CedarMAC `csi.c`), `phy_set_most_tpw`,
  `phy_get_most_tpw` and `set_rx_sense` (CedarMAC `radio_phy.c`);
  see section 3.4.
