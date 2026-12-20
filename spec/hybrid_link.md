# Hybrid link on the ESP32 target

How the portable code is built into firmware beside the original
library (milestones M1 and M2). Everything named here is public: the
exported link names of `spec/interface.md`, ESP-IDF functions, and the
ROM table of `spec/rom_table.md`.

## Mechanism

The firmware is linked with the linker option `--wrap=NAME` for every
entry point taken over. A call to `NAME` then reaches `__wrap_NAME`, which the target code defines. The original
stays reachable as `__real_NAME`.

This includes the calls the original library makes to these functions
itself, wherever the call goes through the symbol (calls between its
object files, and between separately placed functions of one file). So
the original's initialisation and its other code run the replacements
too, and a replacement can be entered before initialisation has
finished.

**Meaning (not normative).** `--wrap` is a standard GNU linker feature
(**Known**). It is used instead of removing objects from the library
because the five functions share object files with code that must
stay; wrapping replaces them one symbol at a time (**Likely**). A call
that the compiler resolved inside one section without going through
the symbol would not be redirected; the statement above says where
redirection does apply.

## Entry points taken over in M1

| Link name | Signature | Does |
|-----------|-----------|------|
| `chip_v7_set_chan_nomac` | `void (uint8_t channel, uint8_t bw_cfg)` | channel set, `spec/channel_change.md` 1 |
| `disable_wifi_agc` | `void (void)` | AGC disable |
| `enable_wifi_agc` | `void (void)` | AGC enable |
| `phy_dis_hw_set_freq` | `void (void)` | hardware frequency switching off |
| `phy_en_hw_set_freq` | `void (void)` | hardware frequency switching on |

Each `__wrap_` function that needs state:

1. resets a statically allocated state structure,
2. imports the original's state (`spec/state.md`) through the map
   returned by `const struct cedar_orig_map *cedar_shim_orig_map(void)`,
3. runs the portable entry point,
4. exports the state back through the same map.

Step 4 is done only by wrappers whose portable entry point can change
state. Of the five, that is the channel set alone;
`phy_en_hw_set_freq` reads one flag and does steps 1 to 3, and the
other three use no state. An export writes back everything it covers,
so a needless one could undo a change the original made in between.

`cedar_shim_orig_map` is supplied by a separate shim file, which is the
only place that knows the original's variable names. It returns a
pointer to a map that is valid for the life of the program.

The original gives no protection against two tasks being inside these
entry points at once, and none is added.

**Meaning (not normative).**

- The two frequency-switching functions are in the set because the
  channel set calls them and because `librtc.a` and the original's
  I2C path call them too; taking them over exercises ours from many
  more call sites than CedarMAC alone would (**Likely**).
- The import/run/export pattern keeps the portable code free of the
  original's memory layout: only the shim knows addresses (**Known**
  from the design).
- No locking: the original relies on its callers (one Wi-Fi task plus
  short critical sections inside), and so does the replacement
  (**Likely**).

## Entry points taken over in M2

All of these have the signatures of `spec/runtime.md` and
`spec/tx_tracking.md`:

`read_hw_noisefloor`, `noise_check_loop`, `bb_wdt_int_enable`,
`bb_wdt_timeout_clear`, `ant_dft_cfg`, `ant_tx_cfg`, `ant_rx_cfg`,
`phy_force_wifi_chan`, `phy_unforce_wifi_chan`, `phy_get_fetx_delay`,
`phy_disable_low_rate`, `phy_wifi_enable_set`, `phy_init_param_set`,
`phy_get_rf_cal_version`, `phy_set_most_tpw`, `phy_get_most_tpw`,
`set_rx_sense`, `tx_pwctrl_background`.

`get_phy_version_str` is not taken over in a hybrid build: it returns
the address of a buffer, and callers should keep seeing the original's.

The wrappers follow the same four steps as in M1, with this rule for
step 4: a wrapper calls exactly the export or exports that cover state
its entry point can change, and none if it changes no state. The state
is exchanged in three groups, each with its own export, so that a
wrapper never writes back a group it did not need:

| Group | Written back by |
|-------|-----------------|
| channel and TX power state | channel set, `phy_set_most_tpw` |
| run-time state (noise estimate, CCA correction, long-range flag, hold flags, option bits) | the entry points of `spec/runtime.md` that change one of those |
| tracking state (detector, accumulator, correction) | `tx_pwctrl_background` |

Where an entry point changes state of two groups (for example a noise
check that ends in the RX sensitivity procedure, or tracking that
rewrites the gain table), it calls each export concerned.

`phy_wifi_enable_set` and `phy_init_param_set` can be called before
the original's initialisation has run. They use no ROM table and no
state other than their own option bits, so this is safe.

## State written by initialisation, wake and close (M3)

When `register_chipv7_phy`, `phy_wakeup_init` or `phy_close_rf` is
taken over, the export of step 4 has to cover everything those entry
points write in the original, because the original's remaining code
(calibration, Bluetooth, tracking, the copy-out of
`spec/cal_data.md` 4) reads it from its own variables. The complete
list, from comparing the original's variables before and after each
entry point in the emulator (seeds 1 to 3; init from stored data,
with and without a forced frequency offset, and full calibration):

| Item | Written by | Note |
|------|------------|------|
| saved block, all 196 bytes | init | The restore of `spec/cal_data.md` 3.1 overwrites every byte, including those no specified procedure uses (offsets 76..77, 128, 137, 139..143, 186..187, 192..195). The export writes all 196 bytes: the bytes without a field of their own go back as they were loaded from the calibration data. |
| board parameter block: offsets 0..55, the spur fields, 78..93 | init (parse) | includes offsets 0 and 5..10 (`spec/state.md`) |
| RF DC words, baseband DC words | init (restore; RX gain procedure) | |
| 0x3ffb0008 analogue gain pair, 0x3ffb0012, 0x3ffb001d | init | |
| 0x3ffb002f bias value | init | only when the probe of `spec/init_defaults.md` 6.5 fails |
| 0x3ffb0034 `g_phyFuns` | init (install) | written by whoever installs the table, not by the export |
| 0x3ffb0042, 0x3ffb0043, 0x3ffb0044 | init, wake | |
| 0x3ffb0252 detector offset, 0x3ffb0257 | init | |
| 0x3ffb0264 (17 bytes), 0x3ffb0278 (8), 0x3ffb0280 (17) | init, through the channel changes | |
| 0x3ffb02a0, 0x3ffb02a1 | init | |
| 0x3ffb02a2 applied frequency correction, 0x3ffb02a8 frequency offset | init, when the init data forces a frequency offset (`spec/init_entry.md` 4.1) | unchanged otherwise; 0x3ffb02a5 is raised and lowered again inside a retune |
| 0x3ffb02ac channel data image (20 bytes) | init | |
| 0x3ffb02c0 channel data source map (11 bytes) | init | `spec/init_defaults.md` 7.2 step 3 |
| 0x3ffb004c last noise reading, and whatever else `noise_check_loop` writes (`spec/runtime.md` 1.2) | close | |

A full calibration also writes 0x3ffb0004 and 0x3ffb002e; they belong
to the calibrations (M4).

`phy_wakeup_init` leaves every variable as it found it (the two
flags it raises are lowered again before it returns).

## Hardware layer on the target

| HAL function | Target implementation |
|--------------|-----------------------|
| register read | `esp_dport_access_reg_read(addr)` |
| raw register read | one volatile 32-bit load |
| register write | one volatile 32-bit store |
| delay | `ets_delay_us(us)` |
| internal I2C read, write, masked read, masked write | ROM-table entries 38, 40, 41, 42 |
| kept ROM entries (11, 24, 61, 99) | the same entry of the ROM table |
| critical section enter, exit | `phy_enter_critical()`, `phy_exit_critical(level)` |
| crystal query | `rtc_get_xtal()` |
| log | `phy_printf`, printf-style: format exactly `"%s"`, the message as its argument |
| formatted print | format into a local buffer, then `phy_printf("%s", buffer)` |
| SAR ADC power | `set_xpd_sar(on)`, the ESP-IDF function |

The ROM table is reached through the exported variable `g_phyFuns`: a
pointer to an array of 106 function pointers, indexed by entry number.
It is set early in the original's initialisation, before that
initialisation first calls any of the entry points above. Each entry is called with the
signature `spec/rom_table.md` gives for it; the calls use the normal C
calling convention.

Declarations for the ESP-IDF functions above are written out in the
target file (prototypes as in the ESP-IDF sources); the target code
includes no ESP-IDF header, so it also builds outside ESP-IDF.
`rtc_get_xtal` returns an enumeration there; declare it as returning
`int`, which has the same size and calling convention on this target.

None of this code has to be in RAM: the original's versions of these
entry points call into flash-resident code themselves.

**Meaning (not normative).**

- "Register read" against "raw register read": the first is the
  erratum-safe read for the 0x3ff4xxxx..0x3ff7xxxx view; the second is
  used for the single access to 0x60033c00, the other bus view of the
  same peripheral space, where the original does a plain load
  (**Likely**; `spec/glossary.md` 1.1).
- Kept ROM entries: 11 is a clamp, 24 programs one spur notch, 61 is
  the slow tune-with-calibration used before the frequency memory is
  ready, 99 subtracts a capped backoff from six power levels
  (**Known** for 11 and 99, **Likely** for 24 and 61;
  `spec/rom_table.md`).
- Entries 38, 40, 41, 42 are thin ROM wrappers that end up in the
  replaced low-level entries 37 and 39, so in a hybrid build every I2C
  access made by our code goes through the original's sequencer-safe
  access routines (**Known** for the wrappers, read in ROM).
- "None of this code has to be in RAM": the original keeps some of
  these functions in IRAM, **Likely** for speed or for callers that
  run with the flash cache off; since those functions call flash code
  anyway, the constraint is not real for the M1 set.
