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
itself, but only those that cross from one of its object files to
another: there the caller refers to an undefined symbol, and that is
what the linker redirects. A call between two functions of the same
object file of the original is bound to the original's definition and
is not redirected, also when the two functions are placed in different
sections. "Entry points taken over in M3", part (e), lists which calls
inside the original reach a replacement. Where they do, the original's
code runs the replacement too, and a replacement can be entered before
initialisation has finished.

**Meaning (not normative).** `--wrap` is a standard GNU linker feature
(**Known**). It is used instead of removing objects from the library
because the five functions share object files with code that must
stay; wrapping replaces them one symbol at a time (**Likely**). `--wrap` acts on undefined references only (**Known**, linker
documentation; and seen in the linked hybrid test firmware, where the
original's low-level I2C routines and its `phy_close_rf` call the
original's frequency-switching, AGC and noise-check functions although
all of those names are wrapped).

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
  channel set calls them and because `librtc.a` calls them too. The
  original's I2C path (ROM-table entries 37 and 39 after the install)
  is in the same object file as the two functions and keeps calling
  the original's (**Known**, from the linked image; an earlier version
  of this file said otherwise).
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

A full calibration also writes 0x3ffb0004 and 0x3ffb002e, and the TX
power calibration the front-end register 0x3ff460f8; they belong to
the calibrations (M4, `spec/cal_tx_power.md` 7).

`phy_wakeup_init` leaves every variable as it found it (the two
flags it raises are lowered again before it returns).

## Entry points taken over in M3

`register_chipv7_phy`, `phy_wakeup_init` and `phy_close_rf` are
wrapped as well. Our entry points drive the whole sequence; the
original library supplies the ROM table install and the calibrations,
which our code reaches through the hooks of `src/cedar_hooks.h`. With
stored calibration data and mode "none" no calibration of the original
runs at all.

Everything below was run in the emulator in exactly this arrangement
(`analysis/emu/compare.py --hybrid`, see "How this was checked" at the
end of the section).

The original's routines are identified by address range in the
reference ELF. Their link names are in the shim and nowhere else.

### (a) The three wrappers

Signatures (the ESP-IDF pointer and enumeration types are given as
plain C types of the same size and calling convention):

    int  __wrap_register_chipv7_phy(const uint8_t *init_data,
                                    uint8_t *cal_data, int cal_mode);
    void __wrap_phy_wakeup_init(void);
    void __wrap_phy_close_rf(void);

All three are added to the wrap list.

Each wrapper also keeps the "in progress" byte of part (e), rule 3;
the steps below are those of a wrapper that finds it clear.

**State.** The three wrappers use one statically allocated state
structure of their own, called `I` here. It is not the structure the
M1 and M2 wrappers share. Reasons:

- every M1 and M2 wrapper that needs state begins by resetting the
  shared structure and importing into it. Initialisation runs for a
  long time outside any critical section, with interrupts and other
  tasks alive, and it hands control to the original's code at every
  hook. A run-time wrapper entered meanwhile would wipe the state of
  the init in progress if the two shared a structure;
- `I` has to keep its content across the hooks of one call: the
  generated RX gain tables, the image of the saved block and the
  reference copy belong to the call in progress and are in no variable
  of the original.

`map` is `cedar_shim_orig_map()`. "Store through the map" means a
plain one-byte store to the location a map field points to.

**`__wrap_register_chipv7_phy`**

1. `cedar_phy_reset(&I)`, then `cedar_hybrid_import(&I, map)`.
2. Store 1 through `map->initialised`, then 1 through
   `map->keep_hw_switch_off` (part (b)). This comes after the import,
   so `I` still holds the values the two bytes had.
3. `ret = cedar_register_chipv7_phy(&I, init_data, cal_data, cal_mode)`.
   Inside it, the ROM table install goes to the shim (part (c)) and
   each hook exchanges state with the original (part (d)).
4. `cedar_hybrid_export_init(&I, map)`. No other export: this one
   covers everything init writes, including the channel and TX power
   group, and it writes the three flag bytes from `I`. After a
   complete init they are: initialised 0, keep hardware switching off
   0, re-entry 1.
5. Return `ret`.

No critical section is taken by the wrapper. The original takes none
around its init either, and calibration lasts far too long for one.

On a second call (re-entry byte 1 after the import, or `init_data`
null) our entry point runs the wake path, and step 4 writes back a
state that wake has left as it found it. ESP-IDF never makes such a
call; it calls `phy_wakeup_init` directly.

**`__wrap_phy_wakeup_init`**

1. `key = phy_enter_critical()`.
2. `cedar_phy_reset(&I)`, then `cedar_hybrid_import(&I, map)`.
3. Store 1 through `map->initialised`, then 1 through
   `map->keep_hw_switch_off`.
4. `cedar_phy_wakeup_init(&I)`.
5. Store the two bytes back from `I`: `I`'s initialised flag (0 or 1)
   through `map->initialised`, `I`'s "keep hardware switching off"
   byte through `map->keep_hw_switch_off`. Both are 0 after a wake.
6. No export. Wake leaves every variable of the original as it found
   it.
7. `phy_exit_critical(key)`.

**`__wrap_phy_close_rf`**

1. `key = phy_enter_critical()`.
2. `cedar_phy_reset(&I)`, then `cedar_hybrid_import(&I, map)`.
3. `cedar_phy_close_rf(&I)`. The two bytes of part (b) are not
   touched: close runs with both at 0, in the original too.
4. `cedar_hybrid_export_runtime(&I, map)`: the last noise reading and
   what the noise check inside close writes are all in the run-time
   group. No other export.
5. `phy_exit_critical(key)`.

The critical section of the wake and close wrappers is a design
decision, not behaviour of the original. Our entry points take the
same critical section again inside; it nests (`phy_enter_critical` is
a FreeRTOS critical section on a spinlock, and its return value is not
used by `phy_exit_critical`). It is there so that the import, the two
byte stores and the export are atomic with the entry point, as the
original's own accesses to its variables are: both of the original's
functions do all their work inside this critical section.

**Meaning (not normative).** One structure for the three wrappers is
enough because the firmware never runs two of them at once: ESP-IDF
calls all three under its PHY access lock, and wake and close exclude
each other and every other wrapper through the critical section
(**Known** for `esp_phy_enable` and `esp_phy_disable` in ESP-IDF's
`phy_init.c`; its deep-sleep preparation calls `phy_close_rf` without
the lock, and one more caller of `phy_close_rf` is in `librtc.a`,
part (e)).

### (b) The "initialised" and "keep hardware switching off" bytes

Two bytes of the original, 0x3ffb0044 ("initialised") and 0x3ffb0043
("keep hardware switching off"), are read by code of the original that
keeps running in a hybrid build while our init is in progress:

- the low-level internal-I2C read and write routines, ROM-table
  entries 37 and 39 after the install (observed at
  0x400835dc..0x400836bf and 0x400836e8..0x40083795). Every I2C access
  of ours ends in them (through ROM entries 38, 40, 41, 42). For
  hosts 0 and 1 they test "initialised" before and after the
  transfer: when it is 0 they first call `phy_dis_hw_set_freq` and
  clear `FSW` bit 8 (one read, one write), and afterwards call
  `phy_en_hw_set_freq`. When it is 1 they do neither;
- `phy_en_hw_set_freq`, which tests "keep hardware switching off".
  The calls just named, and those the original's retune makes during
  the calibrations, reach the original's version of it, not our
  wrapper (part (e)), so they read the original's byte.

Our entry points keep these two flags in their own state. If the
original's bytes stayed 0 during our init, every I2C access to hosts
0 and 1 would be wrapped in a sequencer pause and would end by
switching hardware frequency control back on in the middle of init.

**Chosen: the wrapper writes the bytes.** Steps 2 and 3 of the init
and wake wrappers above store 1 in both before the entry point runs;
the export (init) or the stores of step 5 (wake) leave what our state
holds, 0 and 0. Entries 37 and 39 stay the original's.

Timing compared with the original:

| | Original | Hybrid |
|---|----------|--------|
| set, init | step 3 of `spec/init_entry.md` 1.2, after the load of 0x60033c00 and the re-entry test | before step 1 |
| cleared, init | step 26, before `phy_en_hw_set_freq`, `enable_wifi_agc` and the option write | after step 30, by the export |
| set, wake | first thing inside the critical section | inside the wrapper's critical section, before ours |
| cleared, wake | before `phy_en_hw_set_freq` and the option write, inside the critical section | after our entry point has returned, still inside the wrapper's critical section |

In the windows that differ our code makes no I2C access and enters no
code of the original: step 1 is one plain load; steps 27 to 29 are
`phy_en_hw_set_freq` (ours, on our state, where the flags are already
0), `enable_wifi_agc` (ours) and one register update. So the access
trace is the same. What the difference could affect is another
context doing I2C through entries 37 and 39 in a window: it would skip
the sequencer pause. For wake the wrapper's critical section rules
that out; for init nothing else uses the radio before the first init
has returned.

On the null-`init_data` first call, which our entry point answers by
doing nothing, the export writes the two bytes back as they were
imported.

**Not chosen: taking entries 37 and 39 over.** After the install the
two table slots would be pointed at our versions. Rejected because:

- the slots serve every I2C access in the firmware from then on, not
  only ours: the original's run-time code, its Bluetooth code and
  `librtc.a`, from tasks and interrupts. Our versions need the two
  flags, so each call would have to import them or share a live
  state with whatever entry point is running;
- they would call our frequency-switching functions, where the
  original's entries call the original's;
- the original keeps both routines in IRAM; nothing of ours has had to
  be placed in RAM so far.

Writing the bytes changes two stores in two wrappers and leaves all
I2C traffic outside init exactly as it is today.

### (c) The ROM table install

    void cedar_shim_rom_table_install(void);

It calls the original's install routine (observed at
0x400d309c..0x400d3300, no arguments, no result). The routine makes no
hardware access, fetches the ROM table, stores the original's 47
replacements in it and sets `g_phyFuns`.

`cedar_hal_rom_table_install()` in the target layer already calls
this function when it is linked (a weak reference). The shim defines
it in the same object file as `cedar_shim_orig_map`, which the
wrappers refer to, so the reference is always satisfied in a hybrid
build.

Consequence: in a hybrid build every table slot holds what the
original puts there. Our code calls its own versions of replaced
entries directly, as before; ROM code that our code calls, and the
original's calibrations, reach the original's versions through the
table. That mix is what the emulator runs compare.

### (d) The hooks

The target layer defines every hook of `src/cedar_hooks.h`. Each one
does the same three things with the state pointer `phy` it is given
(which is `&I`):

1. export: `cedar_hybrid_export_init(phy, map)`,
   `cedar_hybrid_export_runtime(phy, map)`,
   `cedar_hybrid_export_tracking(phy, map)`, in this order;
2. call the shim function of the table below;
3. `cedar_hybrid_import(phy, map)`, without resetting `phy` first.

Why all of it goes across: the calibrations read and write the
original's own variables. They read the saved block (flags and
earlier results), the board parameter block, the RX DC words, the
current gain pair, the detector offset, the frequency-offset and
channel-data variables, and the three flag bytes; step 1 makes those
current, and writes the three flag bytes from our state (1, 1 and
re-entry 0 during init, the same values the wrapper stored). They
write results into the saved block and into single variables; step 3
brings every item of the map back, so later steps of ours and the
final export see them.

Shim functions, declarations for the target layer's header:

    void cedar_shim_rom_table_install(void);
    void cedar_shim_synth_calibrate_all(void);
    void cedar_shim_rc_filter(void);
    void cedar_shim_tx_dc_cal(void);
    void cedar_shim_tx_cap_tune(void);
    void cedar_shim_supply_temp_ref(int arg);
    void cedar_shim_tx_iq_cal(void);
    void cedar_shim_tx_power_cal(int arg);
    void cedar_shim_bt_tx_dc_cal(void);
    void cedar_shim_bt_tx_iq_cal(void);
    void cedar_shim_bt_tx_power_cal(void);
    void cedar_shim_rx_dc_cal(bool bt, const uint8_t *rf, uint8_t n_rf);
    void cedar_shim_rx_iq_cal(void);
    int  cedar_shim_cal_compare(const uint8_t *ref);
    void cedar_shim_cal_export(uint8_t *cal_data);

| Hook | Shim call | Original routine, observed at | What it writes in the original (changes seen in the emulator, full and partial calibration) |
|------|-----------|-------------------------------|----------------------------------------|
| `cedar_hook_synth_calibrate_all(phy)` | `cedar_shim_synth_calibrate_all()` | 0x400d9a78..0x400d9a8a: tests flag bit 4 and calls 0x400d9934 | flag bit 4; frequency memory (hardware) |
| `cedar_hook_rc_filter_measure(phy)` | `cedar_shim_rc_filter()` | 0x400d7908..0x400d7ba1, the whole of step B2 | `S[80]`, `S[84..89]`, flag bit 23 |
| `cedar_hook_tx_dc_cal(phy)` | `cedar_shim_tx_dc_cal()` | ROM-table entry 69 with (address of the original's `S[12]`, the original's current PA code, its current baseband gain, 0) | `S[12..51]` |
| `cedar_hook_tx_cap_tune(phy)` | `cedar_shim_tx_cap_tune()` | 0x400d7dd4..0x400d7f4f | `S[64..75]`, flag bit 18, channel data image |
| `cedar_hook_supply_temp_ref(phy, arg)` | `cedar_shim_supply_temp_ref(arg)` | 0x400d8ce0..0x400d8d63, argument as a 16-bit value | `S[90..95]`, `S[192..195]`, flag bit 22 |
| `cedar_hook_tx_iq_cal(phy)` | `cedar_shim_tx_iq_cal()` | 0x400d2870..0x400d294b | `S[52..55]` (the TX IQ words), `S[76..77]` (the IQ word of the loopback calibration), flag bit 14 (**Known**, `spec/cal_tx_dc_iq.md` 10.2; in the emulator's stock model all three words are 0, with the detector model of `analysis/emu` they change) |
| `cedar_hook_tx_power_cal(phy, arg)` | `cedar_shim_tx_power_cal(arg)` | 0x400d86f4..0x400d8797, argument as an 8-bit value | `S[4..11]`, `S[81]` (left at 14), `S[96..119]`, `S[188..191]`, flag bit 20, current gain pair, channel data image |
| `cedar_hook_bt_tx_dc_cal(phy)` | `cedar_shim_bt_tx_dc_cal()` | 0x400d1638..0x400d164a: tests flag bit 12 and calls 0x400d0584 | `S[152..175]`, flag bit 12 |
| `cedar_hook_bt_tx_iq_cal(phy)` | `cedar_shim_bt_tx_iq_cal()` | 0x400d1654..0x400d1666: tests flag bit 11 and calls 0x400d0650 | `S[146..151]` (the Bluetooth TX IQ words), flag bit 11 (**Known**, `spec/cal_tx_dc_iq.md` 10.4) |
| `cedar_hook_bt_tx_power_cal(phy)` | `cedar_shim_bt_tx_power_cal()` | 0x400d87e0..0x400d89d5 | `S[138]`, `S[140..143]`, `S[144..145]`, flag bit 15, 0x3ffb0004, channel data image (`spec/cal_bt_tx.md` 2.5; the stock detector model gives the same result on every channel, so `S[140..143]` stay 0 there) |
| `cedar_hook_rx_dc_cal(phy, bt, rf, n_total, codes, n_rf)` | `cedar_shim_rx_dc_cal(bt, rf, n_rf)` | 0x400d1330..0x400d155f | RF DC and baseband DC words, `S[81]` (14, by its retunes; it is 14 already after step B6), channel data image; the Wi-Fi run also the RX IQ words and flag bit 10, and it reads `S16[76]` (`spec/cal_rx.md` 5) |
| `cedar_hook_rx_iq_cal(phy)` (`spec/cal_rx.md` 5.3; reached only from our RX DC driver, see "RX IQ" below) | `cedar_shim_rx_iq_cal()` | 0x400d08ec..0x400d0c2e with (0, 128, address of the original's `S[56]`, 0) | `S[56..63]` (the RX IQ words); reads `S16[76]` |
| `cedar_hook_cal_compare(phy, ref)` | `return cedar_shim_cal_compare(ref)` | 0x400d37d0..0x400d3ac6 with (null, `ref`, 1) | nothing |
| `cedar_hook_cal_export(phy, cal_data)` | `cedar_shim_cal_export(cal_data)` | 0x400d33e0..0x400d3554 with (`cal_data`) | `K` only |

Notes on single rows:

- **Guard forms.** For steps A6 and the two Bluetooth calibrations the
  routine the original's init calls is file-local (0x400d9934,
  0x400d0584, 0x400d0650). Each has a global companion that tests the
  same flag bit and then calls it. The hooks are called only while
  the flag is clear, so the companion does the same thing, and no
  further symbol of the original has to be made global.
- **RC filter.** The original has no routine for the measurement
  alone. The one there is measures when flag bit 23 is clear and then
  always sets the filters up from the codes (`spec/init_overview.md`
  3, step B2). Our code sets the filters up again after the hook, as
  it does when the measurement is skipped. So when the measurement
  runs, the hybrid repeats the set-up once: 30 accesses in the
  emulator's I2C model, the same registers in the same order with the
  same values written. This is the only place where a calibrating
  hybrid init makes accesses the original does not. It is gone when
  the measurement runs in our code (below): the hook is then not
  called, and the set-up is made once.
- **TX power.** The routine also has the "flag set" form (current
  gain pair from the saved pair); the hook is called only with the
  flag clear, so that form does not run here.
- **RX DC.** The original's routine takes six arguments: mode,
  address of the flags word, list of RF gain settings, number of
  table entries, the table, number of RF settings. It uses the first,
  third and sixth. The second, fourth and fifth are overwritten
  before any use on both paths (the flags are reached by address, the
  table is not looked at), so `n_total` and `codes` of the hook are
  not passed on; the shim gives the address of the original's flags
  word, 0 and a null pointer. `rf` is only read.
- **RX IQ.** For a build that runs our RX DC driver
  (`spec/cal_rx.md` 3.5) and leaves the RX IQ calibration inside its
  Wi-Fi form to the original: `CEDAR_USE_HOOK_RX_IQ` without
  `CEDAR_USE_HOOK_RX_DC`. The hook stands at step 5 of the driver's
  Wi-Fi form, is called only while flag bit 10 is clear, and the
  caller sets the bit afterwards: the original's routine neither
  tests nor sets it. The shim function takes no argument: mode 0
  (Wi-Fi), tone step 128, the original's own `S[56]` as the place
  for the four words and no prints are what the original's driver
  passes. The hook exports and imports like every other one; the
  routine reads `S16[76]` and writes the four words, makes no retune,
  and returns with the loopback off and both sample clocks gated
  off, which the driver's next steps do not depend on
  (`spec/cal_rx.md` 5.3). It is the fourteenth hook; the target
  layer counts its calls at index 13 of the hook statistics (the
  thirteen earlier hooks keep indexes 0 to 12). While the whole
  driver runs in the original through `cedar_hook_rx_dc_cal` this
  hook is not reached, and defining `CEDAR_USE_HOOK_RX_IQ` as well
  changes nothing: the original's driver calls its own RX IQ
  calibration. So "RX IQ ours, RX DC the original's" is not an
  arrangement that exists.
- **Compare.** The original's routine compares the reference copy it
  is given with its own saved block, which step 1 of the hook has
  just made equal to ours. Its first argument (the calibration data)
  is not used in this form and is passed as a null pointer. The
  result is the count; the hook returns it unchanged.
- **Export.** The original's routine reads its own saved block, DC
  words and "Wi-Fi channels only" flag, reads the frequency memory
  back from the hardware, and writes into the buffer it is given,
  which is the caller's `cal_data` itself. Our entry point stamps the
  buffer afterwards.

One variable is written by two calibrations and read only by them:
0x3ffb002e (calibration tone attenuation start; the TX capacitor
tuning writes it, the TX power calibration reads and writes it). While
both ran in the original it could stay there. As soon as one of the
two hooks is replaced without the other it has to cross, so it is an
item of the map (`tone_atten_start`, uint8_t, initial value 60) and
is exchanged by every hook like the rest
(`spec/cal_tx_power.md` 7.4).

For the two phase 8 hooks step 3 changes nothing; it is kept so that
all hooks are alike.

**Four hooks with a body of ours (M4).** The synthesiser calibration,
the RC measurement, the comparison and the export are specified in
`spec/cal_synth_rc.md` and implemented in `src/`. By default the
init sequence runs those and does not call the four hooks; each of the
build macros `CEDAR_USE_HOOK_SYNTH_CAL`, `CEDAR_USE_HOOK_RC_FILTER`,
`CEDAR_USE_HOOK_CAL_COMPARE`, `CEDAR_USE_HOOK_CAL_EXPORT`
(`src/cedar_hooks.h`) sends one of them back through its hook as
above. A body of ours works on `I` and exchanges nothing: what it
wrote reaches the original's variables with step 1 of the next hook
(`spec/cal_synth_rc.md` section 6 has the lists of what each reads
and writes). The RC measurement reads the two transmit corner
parameters (0x3ffb002d, 0x3ffb002c), so the map carries them and the
import reads them; nothing of ours writes them. The shim functions of
the four stay, for builds that use the macros.

The same holds for the calibrations implemented since, each with its
macro in `src/cedar_hooks.h`: TX capacitor tuning, supply and
temperature reference, TX power (`spec/cal_tx_power.md`), TX DC,
TX IQ, Bluetooth TX DC and Bluetooth TX IQ (`spec/cal_tx_dc_iq.md`).
One thing differs for the Wi-Fi TX DC calibration: its driver is ROM
entry 69, which calls the search through table entry 70, and in a
hybrid build that slot holds the original's routine (part (c)). Our
body then runs the ROM's driver around the original's search; our
own search is used where our code calls it directly (the Bluetooth
TX DC driver and the loopback TX IQ calibration). The accesses are
the same either way.

**Every calibration has a body of ours (end of M4).** The last three
are the RX DC calibration in both forms, the RX IQ calibration
(`spec/cal_rx.md`) and the Bluetooth TX power calibration
(`spec/cal_bt_tx.md` 2), with the macros `CEDAR_USE_HOOK_RX_DC`,
`CEDAR_USE_HOOK_RX_IQ` and `CEDAR_USE_HOOK_BT_TX_POWER`. With no
macro defined, which is the default, **no hook is reached** in any
mode: a hybrid init is then our code from the first step to the last,
with the original supplying only the ROM table install (part (c)),
the replaced table entries ROM code calls, and its variables, which
the wrapper's import and export keep in step. In a full calibration
in the emulator the entries of the original that are entered are 15,
16, 37, 39, 43, 46, 48, 54, 56, 57, 59, 60, 68, 70, 75, 76, 81 and
82, each from ROM code or from another entry of this list (37 and 39
under each I2C access; 43, 46, 48 and 54 under the parallel bus
entries and the ROM's TX DC driver, entry 69, which also calls 68
and 70; 56, 57, 59 and 60 under ROM entry 63; 15 and 16 under entry
10; 75 and 76 under entries 77 and 94; 81 and 82 under the ROM's RX
IQ measurement, entry 89), and no other code of the original.
Nothing is exchanged in between, so the original's variables hold
the state from before the call until the wrapper's export; part (b)
is why the two flag bytes are written first.

The arrangements a build can choose are every subset of the fourteen
macros, with the one dependence named under "RX IQ" above:

| Macros defined | What runs where |
|----------------|-----------------|
| none (default) | every calibration ours; no hook, no shim call except the table install |
| any macro other than `CEDAR_USE_HOOK_RX_IQ` | that calibration in the original between an export and an import; `CEDAR_USE_HOOK_RX_DC` takes both forms and, in the Wi-Fi form, the RX IQ calibration with them |
| `CEDAR_USE_HOOK_RX_IQ` alone | our RX DC driver, the original's RX IQ calibration inside its Wi-Fi form through `cedar_hook_rx_iq_cal` |
| `CEDAR_USE_HOOK_RX_IQ` with `CEDAR_USE_HOOK_RX_DC` | as `CEDAR_USE_HOOK_RX_DC` alone |
| all fourteen | every calibration the original's (the M3 arrangement); the RX IQ hook is not reached |

What the three new bodies need from the map, beyond what the earlier
ones use:

- the Bluetooth PA code (0x3ffb0004, `bt_pa_code`): our Bluetooth TX
  power calibration may choose another code
  (`spec/cal_bt_tx.md` 2.1 step 4.6), and the original's Bluetooth
  run-time code builds its levels from the variable. It is imported
  as before and now **written back by `cedar_hybrid_export_init`**,
  so it crosses with the wrapper's export and with step 1 of every
  hook. Without that a calibrating boot that changes the code would
  leave the original with 0x7a and an attenuation measured with
  another code;
- "Bluetooth TX power tracking enabled" (0x3ffb02a4,
  `bt_power_track_en`): import only. Its one writer is the exported
  function `phy_bt_power_track` (`spec/cal_bt_tx.md` 3.3), which is
  not wrapped, so the original's function and the original's byte
  are the ones in use and our state only follows. No export writes
  it;
- the RX DC and RX IQ results (`RFDC`, `BBDC`, `S16[56..62]`,
  flag bits 8, 10, 17) and the Bluetooth power results (`S[138]`,
  `S[140..143]`, `S16[144]`, flag bit 15) are in the saved block
  and the DC words, which the map exchanged already.

The three exported functions of `spec/cal_bt_tx.md` 3
(`rx_gain_level`, the rerun it calls, `phy_bt_power_track`) have
bodies of ours in `src/` as well, but are not in the wrap list: in a
hybrid firmware their callers (the Bluetooth controller and the RF
test libraries) reach the original's.

### (e) What `--wrap` redirects, and nested entry

Calls from outside the original:

| Caller | Calls | Redirected |
|--------|-------|:---:|
| ESP-IDF `phy_init.c`, `esp_phy_load_cal_and_init` | `register_chipv7_phy` | yes |
| ESP-IDF `phy_init.c`, `esp_phy_enable` | `phy_wakeup_init` | yes |
| ESP-IDF `phy_init.c`, `esp_phy_disable` and the deep-sleep preparation | `phy_close_rf` | yes |
| `librtc.a`, one object (its power management) | `phy_close_rf` | yes |
| `librftest.a`, `libbttestmode.a` (not linked into normal firmware) | all three / `register_chipv7_phy` | yes |

Calls from inside the original: the only one is from its own
`register_chipv7_phy` to `phy_wakeup_init`. Both are in one object
file, so it is not redirected, and it no longer matters because that
`register_chipv7_phy` is never run. Nothing in the original calls
`register_chipv7_phy` or `phy_close_rf`.

Of all wrapped names only five are referred to across object files
inside the original; calls to every other wrapped name from inside
the original run the original's function.

| Wrapped name | Redirected when called from |
|--------------|-----------------------------|
| `chip_v7_set_chan_nomac` | the original's `register_chipv7_phy` (never run now), its noise floor routine 0x400d2274 (not on any init path, `spec/init_overview.md` 2) and the channel-by-frequency routine 0x400d1a30 (not on any init path) |
| `disable_wifi_agc`, `enable_wifi_agc` | the original's `chip_v7_set_chan_nomac` (wrapped itself) |
| `phy_dis_hw_set_freq`, `phy_en_hw_set_freq` | the original's `register_chipv7_phy` and `phy_wakeup_init` (never run now) |

Calls back into a wrapped name while a calibration of part (d) runs,
from full and partial calibration in the emulator (seeds 1 to 10;
on about half of the seeds the retune takes its other path and there
is no such call at all):

| Inside the hook for | Calls | From | Runs |
|---------------------|-------|------|------|
| TX capacitor tuning, TX power calibration, Bluetooth TX power calibration, RX DC calibration | `phy_dis_hw_set_freq`, `phy_en_hw_set_freq` | the original's software retune (0x400dad14), same object file | the original's functions, on the original's variables |

No calibration calls any of the three entry points, and none reaches
a wrapper. The same holds for the original's table entries that ROM
code reaches from our own code in init from stored data, wake and
close: no call to a wrapped name at all.

So today nothing nests. The wrappers are still written so that
nesting cannot corrupt an init in progress:

1. The structure `I` of part (a) is separate from the shared one, so
   an M1 or M2 wrapper entered during a hook (or from an interrupt or
   another task during init) cannot reset it.
2. Because every hook exports before and imports after, an M1 or M2
   wrapper entered from the original's code during a hook imports
   current state, and what it exports is picked up by the hook's
   import.
3. The three M3 wrappers keep a static "in progress" byte. It is set
   after step 1 of a wrapper (after the import) and cleared before
   the wrapper returns. A wrapper that finds it set on entry is being
   entered from inside a hook: it must not reset, import, store the
   bytes of part (b) or export. It runs its portable entry point on
   `&I` as it is and returns the result. The hook's import follows
   and overwrites `I` from the original's variables, which that entry
   point has not changed, so results are not carried; the case does
   not occur with the pinned library and the rule only keeps it
   memory-safe and bounded.

### (f) Calibrating modes

ESP-IDF's default mode is partial (0); it passes full (2) when it has
no stored calibration data. In both, and in the fallback from a bad
checksum, the hybrid runs like this: our entry point makes every
decision of `spec/init_entry.md` 1.2 and runs phases 0 to 12; in
phase 7 each calibration runs in our code, or, where the build
defines its macro (part (d)), in the original through its hook, on
the original's variables; phase 8 compares and exports the same way
and our code stamps the result. When this part was written every
body was the original's; the expectations below hold for every
arrangement of part (d).

Expected result, from the emulator (`init_full`, `init_partial`,
`init_badsum` with `--hybrid`, seeds 1 to 10): the same accesses in
the same order as the original alone, except the one repeated filter
set-up of part (d) while the RC measurement is the original's; the
same return value; a byte-identical
calibration structure; every variable of the original equal at the
end; the same register, I2C, frequency memory and gain memory
contents. The flags word is 0x00dfff38 after full and 0x00ffff38
after partial calibration, as with the original.

On a board the calibration results are measurements and will not be
bit-equal between two boots; what should hold is the return value's
meaning, flags as above, and results close to those of a build that
runs the original alone (`CEDARPHY_PASSTHROUGH`).

**First board test: this configuration.** Default sdkconfig (partial).
On a board whose NVS holds no calibration data ESP-IDF passes full,
gets 1 back and stores the data; on the next boot it passes partial
with valid data, every calibration runs again, and the data is stored
again only if 1 comes back.

**Mode-none test.** Needs calibration data in NVS that passes the
check: written by an earlier boot of the same board (the checksum
covers the MAC address) with the same init data, by the hybrid or by
the original. Then either build with `CONFIG_ESP_PHY_RF_CAL_NONE=y`,
or wake from deep sleep (ESP-IDF then passes "none" whatever the
configuration). In this test no calibration of the original runs: of
the hooks only the four that are always called are reached, and their
routines return at once because their flag bits are set. If NVS has
no data ESP-IDF passes full instead; if the data fails the check our
entry point falls back to full calibration, returns 1, and ESP-IDF
does not store the result in mode "none".

### How this was checked

`analysis/emu/compare.py --hybrid CASE` runs our entry point on the
second machine as the firmware will: table installed by the
original's routine when our init asks for it, every table slot the
original's, the original's variables in the machine's memory with our
state exchanged through the map as the wrappers and hooks of parts
(a), (b) and (d) say (including which exports each wrapper calls),
and each hook routed to the original's routine of part (d). The
comparison with the original alone is the usual one: trace, result,
all of `.data` and `.bss`, output buffers, model state.

| Cases | Seeds | Result |
|-------|-------|--------|
| `init_none`, `init_none_filled`, `init_none_foff`, `init_none_x26`, `init_none_opts`, `init_again` | 1..6 | identical |
| `wakeup`, `wakeup_closed`, `wakeup_foff`, `close_rf` | 1..6 | identical |
| `init_full`, `init_partial`, `init_badsum` (run to the end), all four of the M4 hooks to the original (`--ours ''`) | 1..10 | identical after removing the repeated filter set-up (30 accesses, checked to be a repetition) |
| the thirteen cases above plus full calibration with "Wi-Fi channels only", with the 26 MHz crystal, with the corner parameters at 75 and 150, and over a stored structure with one compared item moved by 3 to 6; six arrangements each: all four M4 bodies ours, each one alone ours, none | 1..8 (the moved item: 1..16) | identical in every arrangement; nothing removed when the RC measurement is ours, the 30 accesses otherwise |
| the calibrating cases and `init_none` again in the six arrangements, with the model option `volatile` (capacitor code, second result, "search finished" and RC result read differently every time) | 1..8 | identical |
| all seventeen hybrid cases with eleven calibrations in `src/` (`--ours`: the seven before, `txdc`, `txiq`, `bttxdc`, `bttxiq`); seven arrangements: all eleven ours, the four TX DC and TX IQ bodies ours and the rest the original's, each of the four alone ours, and all ours with `--table ours` (every replaced table slot `src/` has a function for is ours; RX DC and Bluetooth TX power, still the original's, call ours through the table); each as host code and as Xtensa code (`--xt`), with the stock model and with the calibration models (`--model-add cal`), `--stale real` | 1..8 | identical in every arrangement and mode; the 30 accesses removed where the RC measurement is the original's |
| all seventeen hybrid cases with every calibration in `src/` (`--ours` adds `rxdc`, `rxiq`, `bttxpower`); eight arrangements: our RX DC driver around the original's RX IQ calibration through `cedar_hook_rx_iq_cal` (`--ours rxdc`); RX DC and RX IQ ours; Bluetooth TX power ours; the three together; everything ours but the RX IQ calibration; everything ours (no hook reached; the only code of the original entered is the 18 replaced table entries ROM code calls); everything ours with `--table ours` (none entered after the install); nothing ours; each as host code and as Xtensa code, with the stock model and with `--model-add cal`, `--stale real` | 1..8 | identical in every arrangement and mode (136 of 136 seed runs each); the 30 accesses removed where the RC measurement is the original's, nothing removed otherwise |
| the plain arrangement, which is not a hybrid: every calibration ours and our table (41 of the 47 replaced slots; 18, 20, 23, 31, 32 and 100 stay the original's and are not entered), 48 cases with the calibrating ones run to the end | 1..8 | identical, as host code and as Xtensa code, stock and `cal`; no hook reached and no code of the original entered on our side |
| `init_none`, `wakeup` with `CEDAR_HYBRID_BYTES=0` (the two bytes of part (b) not written) | 1, 2 | differ, at the first I2C access to host 0 or 1: 288 and 168 extra accesses |

Which calls are redirected was read from the hybrid test firmware
linked earlier (call targets in the image) and from the symbol tables
of the original's object files (which wrapped names are undefined in
which object). The shim was compiled with the ESP32 toolchain and
partially linked against the pinned library: every symbol it names
resolves, all functions as global symbols. Repeated with the map
field for 0x3ffb02a4 added: 71 names, all resolved as globals after
the one file-local variable is made global; the map has 56 fields and
the shim fills 56.

Not checkable without a board: the windows of part (b) against real
interrupt activity, the wrapper's critical section nesting, and the
time our flash-resident wake takes (the original keeps
`phy_wakeup_init`, `phy_close_rf` and everything wake calls in IRAM,
**Likely** for wake-up latency; ESP-IDF calls both with the flash
cache on).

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
