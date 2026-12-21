#!/usr/bin/env python3
"""Compare the reimplementation with the original, access by access.

For each seed: fill the original's state with seed-derived bytes, run an
entry point of the original in the interpreter, then run the matching
entry point of src/ (built for the host as a shared library) against an
identical register model, starting from the same state. The two traces
of peripheral accesses and the two final states must be equal.

  analysis/emu/compare.py [--seeds N] [--first-seed K] CASE [ARG...]

CASE is one of the entry points in the CASES table below, or "all"
(every case that has an implementation). Without ARGs, a case that
takes arguments gets seed-derived ones.

Needs gcc. Output is analysis material (it quotes register traffic of
the original).

--xt runs our side as Xtensa instructions in the interpreter instead
(xt.py builds src/ for the ESP32; OursXt below), and with it or --self
the time axis is available: --timing, --elapsed, --clock. Both are
described in analysis/README.md, step 8.

Options for the register model (--model, see machine.py) default to
what the case names; the run-time cases use none. --model-add LIST
adds options to that; "cal" stands for the models of the analogue
side of the calibrations (dcc, det, pbus, estloop), without which the
comparators, the detector and the estimator read constants and every
search walks one path:

  compare.py --model-add cal --seeds 8 init_badsum
  compare.py --hybrid --model-add cal --seeds 8 all

Initialisation cases
--------------------
The cases named init_*, wakeup* and close_rf describe the
initialisation entry points (spec/init_overview.md, spec/init_entry.md).
They start from the state after boot instead of a random one, pass
buffers (the Buf argument type: ESP-IDF's default init data or a
variant of it, a zeroed or a previously exported calibration
structure), and besides traces, result and variables they compare the
buffers marked as outputs and what the model holds after the run:
registers, frequency memory, gain memory, I2C registers. The variables
compared are the whole .data and .bss of the reference ELF, so a
variable init writes that the hybrid map does not carry shows up.

  init_none         valid stored structure (from a full calibration by
                    the original, same seed), mode none
  init_none_filled  the same with the unused bytes of the saved block's
                    image set to seed-derived values and the checksum redone
  init_none_foff    init data with a forced frequency offset
  init_none_x26     init data that selects the 26 MHz crystal
  init_none_opts    Wi-Fi-disabled option and "Wi-Fi channels only" set
  init_again        a second call after a complete one (the wake path)
  init_badsum       stored structure with a bad checksum: the fallback
                    to a full calibration, to the end
  wakeup, wakeup_closed, wakeup_foff
                    phy_wakeup_init after init / after phy_close_rf /
                    with a forced frequency offset
  close_rf          phy_close_rf after init
  init_full, init_partial
                    calibrate to the end (see "The plain arrangement")
  init_full_opts, init_full_x26, init_full_corner
                    full calibration with "Wi-Fi channels only" set (14
                    records), with the 26 MHz crystal, with the transmit
                    corner parameters at 75 and 150
  init_full_moved   full calibration over a valid stored structure in
                    which one item was moved by 3 to 6: the comparison
                    of phase 8 decides the result
  rx_gain_rerun, rx_gain_level
                    after an initialisation: the rerun of the RX gain
                    set-up (spec/cal_bt_tx.md 3.1, called by address in
                    the reference ELF) and the exported choice of two
                    (3.2); both cost a Wi-Fi RX DC calibration
  rx_gain_rerun_all the same with flags bits 8 and 10 cleared first, so
                    that the Bluetooth RX DC and the RX IQ calibration
                    run in it too

and, on a random state like the run-time cases, phy_bt_power_track
(spec/cal_bt_tx.md 3.3). Its byte is in the hybrid map for import
only, so the harness takes it from our state (Case.carry).

The plain arrangement
---------------------
Without --hybrid our side of an initialisation case is a build without
the original library, apart from the ROM: every calibration runs in
src/ (no CEDAR_USE_HOOK_ macro), every replaced table slot src/ has a
function for holds it (OURS_IN_TABLE: 41 of the 47), and the kept ROM
entries are the ROM's. A case fails if any hook of src/cedar_hooks.h
is reached or if any code of the original is entered on our side
(check_hooks); the six replaced slots src/ has no function for (18,
20, 23, 31, 32, 100) still hold the original's and count as such, and
nothing on these paths calls them. For init_full, its variants,
init_partial and init_badsum the run prints that it held:

  compare.py --seeds 8 init_full
  init_full : 8 of 8 seeds identical
  init_full: calibrated to the end with no hook reached and no code of
  the original entered on our side (our code and the ROM only)

What is still the original's in this arrangement is outside the
compared call: the table install that prepares the second machine
(the original's routine, after which the 41 slots are pointed at
ours), and the functions the original imports from the firmware,
which are the same Python functions on both sides.

An install of ours (spec/standalone.md 2 and 6)
-----------------------------------------------
When src/ defines

  void cedar_rom_table_install(struct cedar_phy *phy, void (**table)(void));

the plain arrangement of EVERY case, the run-time ones included, uses
it, and the run says so in its first line ("table: ..."). Our side
then starts from the table as the ROM's data image has it
(Machine.fresh_rom_table), our install is called with our state and
that table at the start of the compared call and again where our
initialisation asks its hardware layer for the install, and the
original's install routine is not run on our side. The slots it must
write are the 47 of REPLACED, no other: a slot left out or one too
many fails the case, and so does any code of the original entered
during the compared call (check_hooks), whatever the case. The host
build cannot put its functions into the machine's table; it gets an
empty table of host pointers and each slot it fills is bound in the
machine to a call of that function with the entry's signature
(OURS_IN_TABLE), so a function in a slot must have the ROM's
signature and find the state by itself, as it will in firmware. With
--xt our install writes the machine's table directly.

  compare.py --seeds 8 all
  compare.py --xt --seeds 8 all
  compare.py --install orig --seeds 8 all      (the arrangement before)
  CEDAR_INSTALL_LEAK=70 compare.py init_full   (negative control: must
                                                fail, entry 70 is the
                                                original's again)
  CEDAR_TABLE_LOG=1 compare.py wakeup          (what the install wrote)

What still runs the original on the second machine is the set-up of a
case that starts after an initialisation (after_init and the like:
the fixture that brings the register model to that point, before the
compared call) and, as before, nothing inside the call.

OURS_IN_TABLE has rows for all 47 replaced entries; the six that had
no function (18, 20, 23, 31, 32, 100) are expected under the names
given there, and have comparison cases of their own (rom18_... to
rom100_...) beside those of the link names spec/standalone.md 1.4
specifies. "all" leaves out a case whose function src/ does not have
and lists it.

--self puts the original on both sides, on two independent machines;
--perturb forces register bits on the second machine only and shows
that a difference is noticed:

  compare.py --self --seeds 3 init_full
  compare.py --self --perturb 0x3ff48844:0xff:0x40 init_full   (must differ)

Hybrid runs
-----------
--hybrid runs our side of an initialisation case the way a hybrid
firmware will run it (spec/hybrid_link.md "Entry points taken over in
M3"), and compares that with the original alone:

  compare.py --hybrid init_none        (and the other init_*, wakeup*, close_rf)
  compare.py --hybrid init_full        (also init_partial and the init_full_*
                                        cases; init_badsum runs to the end)
  compare.py --hybrid --ours synth init_full
  compare.py --hybrid --ours '' init_full

Every calibration exists in src/ and as a hook (src/cedar_hooks.h: the
synthesiser calibration, the RC measurement, the comparison and the
export of phase 8, spec/cal_synth_rc.md 6; the TX capacitor tuning,
the supply and temperature reference and the TX power calibration,
spec/cal_tx_power.md 7; the TX DC and TX IQ calibrations of Wi-Fi and
Bluetooth, spec/cal_tx_dc_iq.md 10; the RX DC calibration in both
forms and the RX IQ calibration inside its Wi-Fi form, spec/cal_rx.md
5; the Bluetooth TX power calibration, spec/cal_bt_tx.md 2.5).
--ours LIST says which of synth, rc, compare, export, txcap, supply,
txpower, txdc, txiq, bttxdc, bttxiq, bttxpower, rxdc, rxiq run in our
code: the library
is built with the CEDAR_USE_HOOK_... macro of every other one, under
a name of its own in build/host/. The default is all of them; '' sends
all to the original, which is the arrangement before they were
implemented. A
calibration of ours exchanges no state: what it wrote reaches the
original with the export of the next hook, or with the wrapper's
export at the end when no hook follows (with everything ours no hook
is reached at all, and a hybrid run is our code with the original's
table and the wrapper's state exchange).

rxdc without rxiq is our RX DC driver with the original's RX IQ
calibration behind cedar_hook_rx_iq_cal (the routine at 0x400d08ec
with the arguments of spec/cal_rx.md 5.3). The reverse does not
exist: the original's driver calls its own RX IQ calibration, so
rxiq needs rxdc.

  compare.py --hybrid --ours rxdc init_full
  compare.py --hybrid --ours rxdc,rxiq,bttxpower --model-add cal init_full

With the original's table (the default) our Wi-Fi TX DC calibration
is the ROM's driver, entry 69, around the ORIGINAL's search: entry 69
calls the search through table slot 70. Our own search then runs only
where our code calls it directly (Bluetooth TX DC, the loopback TX IQ
calibration). The plain initialisation cases and --table ours have
our search in slot 70.

--table ours puts our table under a hybrid run: after the original's
install every replaced slot src/ has a function for is pointed at ours
(OURS_IN_TABLE; CEDAR_TABLE_LOG=1 lists them and the slots that stay:
18, 20, 23, 31, 32, 100, for which src/ has no function: no
specified procedure calls them and no run made entered one). With every calibration ours it differs from the plain
arrangement only by the wrapper's state exchange; with --ours it is
the mix in which the original's calibrations behind hooks call our
entries through the table. A slot whose function takes our state (25,
33, 37, 39, 95) imports before and exports after when it is entered
from there.

  compare.py --hybrid --table ours --seeds 8 all

- the ROM table is installed by the original's routine when our init
  asks for it, and every slot stays the original's (nothing of
  OURS_IN_TABLE is routed) unless --table ours is given;
- the original's variables are the second machine's memory. The
  wrapper is played as specified: reset, import, the two bytes
  "initialised" and "keep hardware switching off" set to 1 for init
  and wake, the entry point, then the exports of HYBRID_WRAPPER (for
  wake: the two bytes cleared, no export);
- every hook exports (HYBRID_HOOK_EXPORTS), runs the original's
  routine on the second machine (HYBRID_BODIES and Ours.hybrid_body,
  by address in the reference ELF) and imports;
- the one known deviation is taken out of our trace after checking it
  (hybrid_notes): the filter set-up repeated after the RC hook. It
  only exists while the RC measurement is the original's (--ours
  without rc); with ours nothing is removed.

CEDAR_HYBRID_LOG=1 prints the hooks reached, the size of that
repetition, and every call the original's code made to a wrapped link
name with the address of the calling function. CEDAR_HYBRID_BYTES=0
leaves the two bytes alone, as a negative control: init and wake must
then differ.

How our side of an initialisation case is put together:

1. A Buf argument is passed as a pointer to a host copy of the same
   bytes. State goes in through cedar_hybrid_import and comes back
   through cedar_hybrid_export, the run-time and tracking exports and
   cedar_hybrid_export_init.
2. The HAL functions for kept ROM entries (8, 10, 11, 17, 19, 24, 30,
   47, 49, 50, 51, 52, 53, 55, 58, 61, 62, 63, 69, 74, 77, 80, 89, 94,
   99) run that
   entry of the ROM in the interpreter of
   the second machine, against the same register model. With the "i2c"
   model option the I2C functions go through ROM entries 38, 40, 41, 42.
   Entry 69 gets a copy of the TX DC table in the machine's memory,
   which is copied back afterwards.
3. Table slots. The original's install routine is run on the second
   machine before the call, because the kept ROM entries are reached
   through the table. Then EVERY replaced slot src/ has a function for
   is pointed at it (OURS_IN_TABLE: 41 of the 47; the other six have
   no function and nothing on these paths calls them), so that ROM
   code calling a replaced entry reaches ours: ROM entry 63 calls our
   56, 60, 57, 59 and the ROM's 58; the I2C accessors end in our 37
   and 39; the parallel bus helpers in our 43 and 46; ROM entry 69
   (the Wi-Fi TX DC driver) calls our 48, 54, 68, 70, 46 and the
   ROM's 47, 52, 49; ROM entry 10 our 15 and 16; ROM entries 77 and 94
   our 76; ROM entry 89 (the RX IQ measurement, through the ROM's 88
   and 87) our 81 and 82 and the ROM's 17, 19, 85, 86; ROM entries 8,
   50 and 52 our 46. This is the table of a build without the original
   library.
   If any code of the original is still entered on our side the case
   fails and says which entry it was. cedar_hal_rom_table_install()
   itself only records the table pointer in the state.
4. Run-time cases ("random" state) are left as they were: there the
   replaced entries ROM code reaches are the original's.

Hooks
-----
src/cedar_hooks.h declares a hook for every calibration; which of the
two runs is a build-time macro per calibration, and with none defined
(the plain arrangement) no hook is called. The harness defines every
hook: it records the call (name, number of accesses made so far) and,
in a hybrid run, hands over to the original. Without --hybrid any hook
that is reached fails the case ("hooks called that should not run").
CEDAR_HOOK_LOG=1 prints the calls.

A case can still be given a "stop" (Case.stop): the original is
stopped when it calls the given address or ROM-table entry, ours is
abandoned (longjmp out of the entry point) when it calls the given
hook, and traces, variables, buffers and model state at that point
must be equal. It was how init_badsum was compared while calibrations
were missing; no case uses it now.
"""

import argparse
import atexit
import collections
import ctypes as ct
import glob
import hashlib
import os
import random
import re
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402
from emu import buffers, xt  # noqa: E402
from emu.machine import (CAL_MODEL, CLOCK, INIT_MODEL, MODEL_OPTIONS, Machine, format_trace,  # noqa: E402
                         model_options, set_clock, set_stale)
from emu.xtensa import M32, STALE_MODES  # noqa: E402

SRC = os.environ.get("CEDAR_SRC") or os.path.join(env.REPO, "src")
OUT = os.path.join(env.REPO, "build", "host")
SCRATCH = 0x3FFC0000  # free RAM in the model, for ROM calls that take pointers

HAL = [  # name, result type, argument types
    ("reg_read", ct.c_uint32, [ct.c_uint32]),
    ("reg_read_raw", ct.c_uint32, [ct.c_uint32]),
    ("reg_write", None, [ct.c_uint32, ct.c_uint32]),
    ("delay_us", None, [ct.c_uint32]),
    ("i2c_read", ct.c_uint8, [ct.c_uint8] * 3),
    ("i2c_write", None, [ct.c_uint8] * 4),
    ("i2c_read_mask", ct.c_uint8, [ct.c_uint8] * 5),
    ("i2c_write_mask", None, [ct.c_uint8] * 6),
    ("rom11_get_data_sat", ct.c_int32, [ct.c_int32] * 3),
    ("rom24_spur_write_one_tone", None, [ct.c_uint8, ct.c_int]),
    ("rom61_set_channel_freq", ct.c_uint16, [ct.c_int8, ct.c_uint8, ct.c_int16]),
    ("rom99_target_power_add_backoff", None, [ct.POINTER(ct.c_uint8), ct.POINTER(ct.c_uint8), ct.c_int16]),
    ("enter_critical", ct.c_uint32, []),
    ("exit_critical", None, [ct.c_uint32]),
    ("rtc_get_xtal", ct.c_int, []),
    ("log", None, [ct.c_char_p]),
    ("set_xpd_sar", None, [ct.c_bool]),
    # kept ROM entries the initialisation uses (spec/init_defaults.md 3, spec/init_baseband.md 8)
    ("rom47_pbus_rd", ct.c_uint16, [ct.c_uint8, ct.c_uint8]),
    ("rom49_pbus_workmode", None, []),
    ("rom51_pbus_xpd_rx_off", None, []),
    ("rom53_pbus_xpd_tx_off", None, []),
    ("rom55_pbus_set_dco", None, [ct.POINTER(ct.c_uint16)]),
    ("rom30_noise_floor_auto_set", None, []),
    ("rom62_phy_freq_correct", None, [ct.c_bool, ct.c_int16]),
    ("rom63_set_rf_freq_offset", None, [ct.c_uint8, ct.c_uint16, ct.c_int16]),
    # kept ROM entry the synthesiser calibration uses (spec/cal_synth_rc.md 2.4)
    ("rom58_write_rfpll_sdm", None, [ct.POINTER(ct.c_uint8)]),
    # kept ROM entries of the transmitter calibrations (spec/cal_tx_power.md 1), and the
    # firmware's temperature sensor read
    ("rom17_start_tx_tone_step", None, [ct.c_bool, ct.c_int16, ct.c_uint8, ct.c_bool, ct.c_int16, ct.c_uint8]),
    ("rom19_stop_tx_tone", None, [ct.c_int]),
    ("rom52_pbus_xpd_rx_on", None, [ct.c_uint16]),
    ("rom77_txtone_linear_pwr", ct.c_int16, [ct.c_bool]),
    ("rom94_get_power_db", ct.c_int16, [ct.c_uint16]),
    ("temp_sens_read", ct.c_uint32, []),
    # kept ROM entries of the TX DC and TX IQ calibrations (spec/cal_tx_dc_iq.md 1 and 3)
    ("rom10_loopback_mode_en", None, [ct.c_bool]),
    ("rom69_txdc_cal_init", None, [ct.POINTER(ct.c_uint16), ct.c_uint16, ct.c_uint16, ct.c_bool]),
    ("rom74_txiq_set_reg", ct.c_int8, [ct.c_int8, ct.c_bool]),
    ("rom80_abs_temp", ct.c_int32, [ct.c_int32]),
    # kept ROM entries of the RX calibrations (spec/cal_rx.md 3.3, 4.1, 4.6)
    ("rom50_pbus_set_rxgain", None, [ct.c_uint32]),
    ("rom8_set_loopback_gain", None, [ct.c_uint16] * 3),
    ("rom89_get_rfcal_rxiq_data", ct.c_uint16, [ct.c_int16, ct.c_uint8, ct.c_bool]),
    ("rom_table_install", None, []),
]
# The replaced ROM-table entries src/ has (spec/rom_table.md, column
# "Replaced"; the function is cedar_rom<N>_...). Where our side has the
# table (module docstring, "Table slots") each of these slots leads to
# our function, as it will in a build without the original library, so
# that ROM code calling a replaced entry reaches ours: 38, 40, 41, 42
# end in 37 and 39; 47, 49, 51, 52, 53, 55 in 43 and 46; 63 in 56, 60,
# 57, 59; 69 in 48, 54, 46, 68, 70; 10 in 15 and 16; 77 and 94 in 76;
# 73 and 71 are called by ours directly and by nothing in the ROM; 89
# (through 88 and 87) ends in 81 and 82; 83 and 84 are called by ours
# directly.
# entry -> (our function, takes the state first, argument types, result).
# PTR(n): a pointer; the n bytes behind it are handed to our function
# and copied back (the host build only: as Xtensa code ours takes the
# machine's address as it is).
PTR = collections.namedtuple("PTR", "size")
_U8, _U16, _U32, _I8, _I16, _B = ct.c_uint8, ct.c_uint16, ct.c_uint32, ct.c_int8, ct.c_int16, ct.c_bool
OURS_IN_TABLE = {
    0: ("cedar_rom0_phy_disable_agc", False, [], None),
    1: ("cedar_rom1_phy_enable_agc", False, [], None),
    2: ("cedar_rom2_disable_agc", False, [], None),
    3: ("cedar_rom3_enable_agc", False, [], None),
    12: ("cedar_rom12_set_pbus_mem", False, [], None),
    13: ("cedar_rom13_write_gain_mem", False, [_U32, _U32, _U8], None),
    15: ("cedar_rom15_set_txclk_en", False, [_B], None),
    16: ("cedar_rom16_set_rxclk_en", False, [_B], None),
    25: ("cedar_rom25_spur_coef_cfg", True, [_I8, _U16, _I8], ct.c_int),
    28: ("cedar_rom28_bss_cbw40_dig", False, [ct.c_int], None),
    29: ("cedar_rom29_cbw2040_cfg", False, [_B], None),
    33: ("cedar_rom33_set_noise_floor", True, [_I16], None),
    37: ("cedar_rom37_chip_i2c_read_reg", True, [_U8] * 3, _U8),
    39: ("cedar_rom39_chip_i2c_write_reg", True, [_U8] * 4, None),
    43: ("cedar_rom43_pbus_force_mode", False, [_B], None),
    46: ("cedar_rom46_pbus_force_test", False, [_U8, _U8, _U16], None),
    48: ("cedar_rom48_pbus_debugmode", False, [], None),
    54: ("cedar_rom54_pbus_xpd_tx_on", False, [_U16, _U16], None),
    56: ("cedar_rom56_rfpll_reset", False, [], None),
    57: ("cedar_rom57_restart_cal", False, [], None),
    59: ("cedar_rom59_wait_rfpll_cal_end", False, [], None),
    60: ("cedar_rom60_rfpll_set_freq", False, [_U32, _U8, _I16, PTR(3)], None),
    67: ("cedar_rom67_txbbgain_to_index", False, [_U16], _U8),
    68: ("cedar_rom68_index_to_txbbgain", False, [_U8], _U16),
    70: ("cedar_rom70_txdc_cal_v70", False, [PTR(8)], None),
    71: ("cedar_rom71_en_pwdet", False, [], None),
    73: ("cedar_rom73_txcal_work_mode", False, [], None),
    75: ("cedar_rom75_read_sar_dout", False, [PTR(16)], None),
    76: ("cedar_rom76_get_fm_sar_dout", False, [PTR(2), PTR(2)], _I16),
    78: ("cedar_rom78_txiq_get_mis_pwr", False, [_U8, _U8, _I16, PTR(2), PTR(2), _B], None),
    # the baseband estimator: three int32_t results; a DC quadruple of int16_t
    81: ("cedar_rom81_iq_est_enable", False, [_B, _U16], None),
    82: ("cedar_rom82_iq_est_disable", False, [], None),
    83: ("cedar_rom83_dc_iq_est", False, [_B, _U16, PTR(12)], None),
    84: ("cedar_rom84_pbus_rx_dco_cal", False, [_U16, PTR(8), _U16, _B, _B], None),
    90: ("cedar_rom90_chan_interp", False, [PTR(4), _U8], _I8),
    91: ("cedar_rom91_set_txcap_reg", False, [PTR(12), _U8], None),
    92: ("cedar_rom92_rfcal_txcap", False, [_U8, _U8, _B, PTR(3)], None),
    95: ("cedar_rom95_meas_tone_pwr_db", True, [_I8], _I16),
    # eight arguments, the last two on the stack; the two buffers hold as many bytes as the third says, 6 at most
    97: ("cedar_rom97_rfcal_pwrctrl", False, [_U8, PTR(6), _U8, _U8, PTR(6), _U16, _I8, _B], None),
    102: ("cedar_rom102_phy_get_vdd33", False, [], _U16),
    105: ("cedar_rom105_tx_pwctrl_bg_init", False, [], None),
    # spec/standalone.md 2.3: the six replaced entries nothing on the paths
    # of a Wi-Fi-only image calls. The names are what the harness looks for
    # in src/; while a function is missing its slot is not ours.
    18: ("cedar_rom18_start_tx_tone", False, [ct.c_int] * 6, None),
    20: ("cedar_rom20_bb_bss_bw_40_en", False, [ct.c_int], None),
    23: ("cedar_rom23_bb_tx_ht20_cen", False, [ct.c_int], None),
    31: ("cedar_rom31_phy_get_noisefloor", False, [], _I16),
    32: ("cedar_rom32_check_noise_floor", False, [], _I16),
    100: ("cedar_rom100_get_rf_gain_qdb", False, [_U8], _U8),
}
# The entries the original's install replaces (spec/standalone.md 2.1), which
# an install of ours has to write, all of them and no other.
REPLACED = frozenset(OURS_IN_TABLE)
assert len(REPLACED) == 47
# An install of ours in src/ (spec/standalone.md 2.2 and 6):
#     void cedar_rom_table_install(struct cedar_phy *phy, void (**table)(void));
# When src/ has it, the plain arrangement of every case uses it: our side
# starts from the table as the ROM has it, our install writes its slots, and
# the original's install routine is not run on our side at all. OWN_INSTALL
# is set in main() (--install).
INSTALL = "cedar_rom_table_install"
OWN_INSTALL = False
HOOK_BASE = 0x0E000000    # fake code addresses for those table slots
LIB_TEXT = (0x40080000, 0x400E0000)   # where the reference ELF has its code

TABLE_OURS = False   # --table ours: hybrid runs with the slots of OURS_IN_TABLE ours
MODEL_ADD = ""       # --model-add: model options on top of the case's own

# --hybrid (module docstring, "Hybrid runs"). What the wrapper of each
# entry point does around the call: whether it sets the two bytes the
# original's low-level I2C routines and its hardware-switching routines
# consult ("initialised" 0x3ffb0044, "keep hardware switching off"
# 0x3ffb0043), and which exports it calls afterwards.
HYBRID_WRAPPER = {
    "cedar_register_chipv7_phy": (True, ("cedar_hybrid_export_init",)),
    "cedar_phy_wakeup_init": (True, ()),
    "cedar_phy_close_rf": (False, ("cedar_hybrid_export_runtime",)),
}
INIT_BYTES = (0x3FFB0044, 0x3FFB0043)
# Exports before a hook hands over to the original.
HYBRID_HOOK_EXPORTS = ("cedar_hybrid_export_init", "cedar_hybrid_export_runtime", "cedar_hybrid_export_tracking")
# hook -> the original's routine, by address in the reference ELF, and
# which of the hook's arguments (0 is the state) it is called with.
# Three hooks need more than that and are handled in Ours.hybrid_body.
HYBRID_BODIES = {
    "cedar_hook_synth_calibrate_all": (0x400D9A78, ()),
    "cedar_hook_rc_filter_measure": (0x400D7908, ()),
    "cedar_hook_tx_cap_tune": (0x400D7DD4, ()),
    "cedar_hook_supply_temp_ref": (0x400D8CE0, (1,)),
    "cedar_hook_tx_iq_cal": (0x400D2870, ()),
    "cedar_hook_tx_power_cal": (0x400D86F4, (1,)),
    "cedar_hook_bt_tx_dc_cal": (0x400D1638, ()),
    "cedar_hook_bt_tx_iq_cal": (0x400D1654, ()),
    "cedar_hook_bt_tx_power_cal": (0x400D87E0, ()),
}
RX_DC_CAL, CAL_COMPARE, CAL_EXPORT = 0x400D1330, 0x400D37D0, 0x400D33E0
# The RX IQ calibration alone (spec/cal_rx.md 4.7, 5.3): Wi-Fi, tone
# step 128, the four words of the original's saved block, no prints.
RX_IQ_CAL, RX_IQ_ARGS = 0x400D08EC, (0, 128, 0x3FFB0058 + 56, 0)
HYBRID_SCRATCH = SCRATCH + 0x400

CTYPE_NAMES = {ct.c_uint32: "uint32_t", ct.c_uint8: "uint8_t", ct.c_int32: "int32_t", ct.c_int: "int",
               ct.c_uint16: "uint16_t", ct.c_int8: "int8_t", ct.c_int16: "int16_t", ct.c_bool: "_Bool",
               ct.POINTER(ct.c_uint8): "uint8_t *", ct.POINTER(ct.c_uint16): "uint16_t *", ct.c_char_p: "const char *", None: "void"}


def build(defines=()):
    """Compile src/ with a glue file that forwards the HAL to callbacks.
    defines: macros of src/cedar_hooks.h to build with; each sends one
    of the calibrations src/ has back to its hook."""
    os.makedirs(OUT, exist_ok=True)
    glue = ["#include <stdint.h>"]
    for name, res, args in HAL:
        rt = CTYPE_NAMES[res]
        params = ", ".join(f"{CTYPE_NAMES[a]} a{i}" for i, a in enumerate(args)) or "void"
        call = ", ".join(f"a{i}" for i in range(len(args)))
        glue.append(f"{rt} (*glue_{name})({params});")
        glue.append(f"{rt} cedar_hal_{name}({params}) {{ {'return ' if res else ''}glue_{name}({call}); }}")
    # the diagnostic print is variadic and has no effect on the hardware
    glue.append("void cedar_hal_printf(const char *fmt, ...) { (void)fmt; }")
    # file names of this process only: several comparisons may build at once
    path = os.path.join(OUT, f"hal_glue.{os.getpid()}.c")
    with open(path, "w") as f:
        f.write("\n".join(glue) + "\n")
    extra = []
    hooks = hook_protos()
    if hooks:
        # Each hook reports its number to the harness. A non-zero answer
        # abandons the entry point: the calibration the hook stands for
        # is not implemented, so the run cannot go on meaningfully.
        # The harness also gets the hook's arguments (as integers and
        # addresses) and can give a result: the --hybrid runs hand the
        # work to the original with them.
        g = ["#include <setjmp.h>", "#include <stdint.h>", '#include "cedar_hooks.h"',
             "int (*glue_hook)(int, uintptr_t *, int *);",
             "static jmp_buf glue_jmp;", "static int glue_armed;"]
        for i, (rt, name, params) in enumerate(hooks):
            names = [p.split()[-1].lstrip("*") for p in params.split(",")]
            g.append(f"{rt} {name}({params}) {{ int r = 0; uintptr_t a[] = {{ "
                     + ", ".join(f"(uintptr_t){n}" for n in names)
                     + f" }}; if (glue_hook({i}, a, &r) && glue_armed) longjmp(glue_jmp, 1);"
                     f"{' return r;' if rt != 'void' else ''} }}")
        g.append("int glue_guarded_register(struct cedar_phy *phy, const uint8_t *init_data, uint8_t *cal_data,"
                 " int mode, int *aborted) {\n    volatile int r = -1;\n    *aborted = 0;\n    glue_armed = 1;\n"
                 "    if (setjmp(glue_jmp) == 0) r = cedar_register_chipv7_phy(phy, init_data, cal_data, mode);\n"
                 "    else *aborted = 1;\n    glue_armed = 0;\n    return r;\n}")
        # items of our state that no export writes back (Case.carry)
        for field in CARRY_FIELDS:
            g.append(f"uint32_t glue_field_{field}(const struct cedar_phy *phy) {{ return phy->{field}; }}")
        extra.append(os.path.join(OUT, f"hooks_glue.{os.getpid()}.c"))
        with open(extra[0], "w") as f:
            f.write("\n".join(g) + "\n")
    tag = "".join("-" + d[len("CEDAR_USE_HOOK_"):].lower() for d in defines)
    lib = os.path.join(OUT, f"libcedar{tag}.so")
    lib = lib[:-3] + f".{os.getpid()}.so"
    try:
        subprocess.run(["gcc", "-std=c11", "-O0", "-g", "-fPIC", "-shared", "-I", SRC, "-o", lib,
                        *(f"-D{d}" for d in defines),
                        path, *extra, *sorted(glob.glob(os.path.join(SRC, "*.c")))], check=True)
    finally:
        for name in (path, *extra):
            os.remove(name)
    atexit.register(lambda: os.path.exists(lib) and os.remove(lib))
    return lib


def hook_protos():
    """(result type, name, parameters) of each hook src/cedar_hooks.h
    declares: work the implementation leaves to somebody else."""
    path = os.path.join(SRC, "cedar_hooks.h")
    if not os.path.exists(path):
        return []
    with open(path) as f:
        text = re.sub(r"/\*.*?\*/", "", f.read(), flags=re.S)
    return [(m.group(1), m.group(2), " ".join(m.group(3).split()))
            for m in re.finditer(r"\b(void|int)\s+(cedar_hook_\w+)\s*\(([^)]*)\)\s*;", text)]


def orig_map_fields():
    """Field order and original address of each item in the hybrid map,
    read from the header the implementation provides."""
    with open(os.path.join(SRC, "cedar_hybrid.h")) as f:
        body = re.search(r"struct cedar_orig_map \{(.*?)\};", f.read(), re.S).group(1)
    return [(m.group(1), int(m.group(2), 16))
            for m in re.finditer(r"uint8_t \*(\w+);\s*/\* (0x[0-9a-f]+)", body)]


class Ours:
    """The reimplementation, driven against a Machine's peripheral model."""

    def __init__(self, lib_path, machine, table_ours=False, stop_hook=None, hybrid=False):
        """table_ours: route the table slots of OURS_IN_TABLE of this
        machine to our functions. stop_hook: name of the hook at
        which the entry point is abandoned."""
        self.lib = ct.CDLL(lib_path)
        self.m = machine
        self.table_ours = table_ours
        self.in_body = False      # the original's routine behind a hook is running
        per, cpu = machine.per, machine.cpu
        self.keep = []
        self.hook_log = []        # (hook name, accesses made before it)
        self.aborted = False
        self.orig_code_run = set()   # table entries / addresses of the original entered on our side
        self.state_ref = None     # (bytearray, base) while run() is active
        self.hybrid = hybrid      # the original's table and calibrations, as in a hybrid firmware
        self.own = OWN_INSTALL and not hybrid   # the table is installed by our cedar_rom_table_install
        self.install_problem = None
        self.push = self.pull = None   # state exchange with the machine's memory while run() is active
        self.rc_mark = None       # trace length when the original's RC filter routine returned
        self.wrapped_calls = set()     # (calling function, wrapped link name) seen in the original's code
        self.phy = ct.create_string_buffer(1 << 16)  # larger than the state struct

        def i2c_rd_mask(b, h, r, msb, lsb):
            return (per.i2c_read(b, h, r) >> lsb) & ((1 << (msb - lsb + 1)) - 1)

        def i2c_wr_mask(b, h, r, msb, lsb, d):
            mask = ((1 << (msb - lsb + 1)) - 1) << lsb
            per.i2c_write(b, h, r, (per.i2c_read(b, h, r) & ~mask) | ((d << lsb) & mask))

        def rom99(out, inp, backoff):
            machine.mem.load(SCRATCH + 16, bytes(inp[i] for i in range(6)))
            cpu.call("rom_target_power_add_backoff", SCRATCH, SCRATCH + 16, backoff)
            for i, b in enumerate(machine.mem.raw(SCRATCH, 6)):
                out[i] = b

        def set_xpd_sar(on):
            # what the library's own weak default does (spec/tx_tracking.md 5)
            v = per.read(0x3FF4880C)
            per.write(0x3FF4880C, 4, (v & ~(3 << 18)) | ((3 << 18) if on else 0))

        def rom_entry(n, *a):
            table = machine.mem.read(machine.addr["g_phyFuns"], 4)
            target = machine.mem.read(table + 4 * n, 4)
            if not self.hybrid and LIB_TEXT[0] <= target < LIB_TEXT[1] and target not in cpu.func_hooks:
                self.orig_code_run.add(f"entry {n}")     # a call from host code passes no on_call
            return cpu.call(target, *a)

        def rom58(divider):
            machine.mem.load(SCRATCH + 32, bytes(divider[i] for i in range(3)))
            rom_entry(58, SCRATCH + 32)

        def rom55(words):
            machine.mem.load(SCRATCH, b"".join(words[i].to_bytes(2, "little") for i in range(4)))
            rom_entry(55, SCRATCH)

        def rom69(table, pa, bb, flag):
            # the ROM's driver writes through the pointer (itself, or in the
            # search it calls through the table): a copy in the machine
            at = SCRATCH + 64
            machine.mem.load(at, struct.pack("<20H", *(table[i] for i in range(20))))
            rom_entry(69, at, pa, bb, flag)
            for i, w in enumerate(struct.unpack("<20H", machine.mem.raw(at, 40))):
                table[i] = w

        def table_install():
            if self.hybrid:
                # cedar_shim_rom_table_install(): the original's routine
                machine.install_rom_table()
                if self.table_ours:
                    self.route_table()
                return
            # The table of this machine was installed before the call
            # (module docstring, 4), by the original's routine or, when
            # src/ has an install, by ours, which is run again here as
            # the firmware's hardware layer will. What the install
            # leaves in the state is the table pointer.
            if self.own:
                self.own_install()
            if self.state_ref:
                state, base = self.state_ref
                at = machine.addr["g_phyFuns"] - base
                state[at:at + 4] = machine.mem.raw(machine.addr["g_phyFuns"], 4)

        if per.i2c_master:
            # as on the target: ROM-table entries 38, 40, 41, 42, which
            # end in the original's low-level routines (spec/hybrid_link.md)
            i2c_rd = lambda b, h, r: rom_entry(38, b, h, r) & 0xFF
            i2c_wr = lambda b, h, r, d: rom_entry(40, b, h, r, d) and None
            i2c_rd_mask = lambda b, h, r, msb, lsb: rom_entry(41, b, h, r, msb, lsb) & 0xFF
            i2c_wr_mask = lambda b, h, r, msb, lsb, d: rom_entry(42, b, h, r, msb, lsb, d) and None
        else:
            i2c_rd = lambda b, h, r: per.i2c_read(b, h, r)
            i2c_wr = lambda b, h, r, d: per.i2c_write(b, h, r, d)

        impl = {
            "reg_read": lambda a: per.read(a),
            "reg_read_raw": lambda a: per.read(a),
            "reg_write": lambda a, v: per.write(a, 4, v),
            "delay_us": lambda us: per.delay(us),
            "i2c_read": i2c_rd,
            "i2c_write": i2c_wr,
            "i2c_read_mask": i2c_rd_mask,
            "i2c_write_mask": i2c_wr_mask,
            "rom11_get_data_sat": lambda v, hi, lo: ct.c_int32(cpu.call("rom_get_data_sat", v, hi, lo)).value,
            "rom24_spur_write_one_tone": lambda k, c: cpu.call("rom_spur_reg_write_one_tone", k, c) and None,
            "rom61_set_channel_freq": lambda ch, xtal, off: rom_entry(61, ch, xtal, off) & 0xFFFF,
            "rom99_target_power_add_backoff": rom99,
            "enter_critical": lambda: 0,
            "exit_critical": lambda level: None,
            "rtc_get_xtal": lambda: 40,
            "log": lambda msg: None,
            "set_xpd_sar": set_xpd_sar,
            "rom47_pbus_rd": lambda bus, word: rom_entry(47, bus, word) & 0xFFFF,
            "rom49_pbus_workmode": lambda: rom_entry(49) and None,
            "rom51_pbus_xpd_rx_off": lambda: rom_entry(51) and None,
            "rom53_pbus_xpd_tx_off": lambda: rom_entry(53) and None,
            "rom55_pbus_set_dco": rom55,
            "rom30_noise_floor_auto_set": lambda: rom_entry(30) and None,
            "rom62_phy_freq_correct": lambda en, off: rom_entry(62, en, off) and None,
            "rom63_set_rf_freq_offset": lambda xtal, mhz, off: rom_entry(63, xtal, mhz, off) and None,
            "rom58_write_rfpll_sdm": rom58,
            "rom17_start_tx_tone_step": lambda *a: rom_entry(17, *a) and None,
            "rom19_stop_tx_tone": lambda which: rom_entry(19, which) and None,
            "rom52_pbus_xpd_rx_on": lambda bb: rom_entry(52, bb) and None,
            "rom77_txtone_linear_pwr": lambda mean: ct.c_int16(rom_entry(77, mean)).value,
            "rom94_get_power_db": lambda offset: ct.c_int16(rom_entry(94, offset)).value,
            # the same answer as the hook of the original's import (machine.py)
            "temp_sens_read": lambda: Machine.temperature,
            "rom10_loopback_mode_en": lambda en: rom_entry(10, en) and None,
            "rom69_txdc_cal_init": rom69,
            "rom74_txiq_set_reg": lambda v, gain: ct.c_int8(rom_entry(74, v & 0xFF, gain)).value,
            "rom80_abs_temp": lambda v: ct.c_int32(rom_entry(80, v & M32)).value,
            "rom50_pbus_set_rxgain": lambda code: rom_entry(50, code) and None,
            "rom8_set_loopback_gain": lambda pa, chain, bb: rom_entry(8, pa, chain, bb) and None,
            "rom89_get_rfcal_rxiq_data": lambda tone, att, pr: rom_entry(89, tone & M32, att, pr) & 0xFFFF,
            "rom_table_install": table_install,
        }
        for name, res, args in HAL:
            cb = ct.CFUNCTYPE(res, *args)(impl[name])
            self.keep.append(cb)
            ct.c_void_p.in_dll(self.lib, f"glue_{name}").value = ct.cast(cb, ct.c_void_p).value

        hooks = hook_protos()
        if hooks:
            def on_hook(i, a, result):
                name = hooks[i][1]
                self.hook_log.append((name, len(per.trace)))
                if self.hybrid:
                    self.push(HYBRID_HOOK_EXPORTS)
                    self.in_body = True
                    try:
                        result[0] = self.hybrid_body(name, a) or 0
                    finally:
                        self.in_body = False
                    self.pull()
                    return 0
                return 1 if name == stop_hook else 0
            cb = ct.CFUNCTYPE(ct.c_int, ct.c_int, ct.POINTER(ct.c_size_t), ct.POINTER(ct.c_int))(on_hook)
            self.keep.append(cb)
            ct.c_void_p.in_dll(self.lib, "glue_hook").value = ct.cast(cb, ct.c_void_p).value
        if hybrid:
            self.watch_wrapped()
        if table_ours and not self.own and machine.mem.read(machine.addr["g_phyFuns"], 4):
            self.route_table()

    def watch_original(self):
        """From now on, note any code of the original that is entered on
        this machine (check_hooks fails the case for it)."""
        cpu = self.m.cpu

        def on_call(target, depth):
            if LIB_TEXT[0] <= target < LIB_TEXT[1] and target not in cpu.func_hooks:
                self.orig_code_run.add(f"{target:#x}")
        cpu.on_call = on_call

    def install_check(self, written):
        """What an install of ours wrote, against spec/standalone.md 2.1."""
        missing, extra = sorted(REPLACED - written), sorted(written - REPLACED)
        if missing or extra:
            self.install_problem = (f"{INSTALL} wrote {len(written)} slots"
                                    + (f"; replaced entries it left to the ROM: {', '.join(map(str, missing))}"
                                       if missing else "")
                                    + (f"; entries it wrote that keep their ROM routine: {', '.join(map(str, extra))}"
                                       if extra else ""))
        if os.environ.get("CEDAR_TABLE_LOG") and not getattr(self.m, "table_logged", False):
            self.m.table_logged = True
            print(f"table: installed by {INSTALL}: {len(written)} slots, " + (self.install_problem or "the 47 replaced ones"))

    def own_install(self):
        """Our side without the original's install routine: the table as
        the ROM has it, then cedar_rom_table_install(state, table). The
        host build cannot store its functions in the machine's table, so
        it is given an empty table of its own, and every slot it fills
        is bound in the machine's table to a call of that function with
        the entry's signature (OURS_IN_TABLE; the function is whatever
        our install stored, a function that finds the state by itself)."""
        m, L = self.m, self.lib
        table = m.fresh_rom_table()
        host = (ct.c_void_p * 106)()
        fn = getattr(L, INSTALL)
        fn.restype, fn.argtypes = None, [ct.c_void_p, ct.c_void_p]
        fn(self.phy, host)
        written = {k for k in range(106) if host[k]}
        for k in sorted(written & REPLACED):
            _, _, argtypes, restype = OURS_IN_TABLE[k]
            f = ct.CFUNCTYPE(restype, *[ct.c_void_p if isinstance(t, PTR) else t for t in argtypes])(host[k])
            self.keep.append(f)
            m.cpu.func_hooks[HOOK_BASE + 4 * k] = self.slot_call(f, False, argtypes, restype)
            m.mem.write(table + 4 * k, 4, HOOK_BASE + 4 * k)
        self.install_check(written)
        self.watch_original()
        self.leak(table)

    def leak(self, table):
        """CEDAR_INSTALL_LEAK=N, a negative control: after our install
        slot N gets the original's routine back. A case that reaches the
        entry must then fail with "code of the original ran"."""
        n = os.environ.get("CEDAR_INSTALL_LEAK")
        if n:
            m, keep = self.m, self.m.mem.raw(table, 4 * 106)
            m.install_rom_table()
            theirs = m.mem.read(table + 4 * int(n), 4)
            m.mem.load(table, keep)
            m.mem.write(table + 4 * int(n), 4, theirs)

    def slot_call(self, f, takes_phy, argtypes, restype):
        """A function for Cpu.func_hooks that calls host function f as
        the table entry with these argument types: arguments from the
        machine, buffers behind pointers copied in and out."""
        m = self.m

        def call(cpu_, a):
            # arguments beyond the sixth are in the caller's frame
            a = list(a) + [m.mem.read(cpu_.r[1] + 4 * k, 4) for k in range(len(argtypes) - 6)]
            args, copies = [], []
            for t, v in zip(argtypes, a):
                if isinstance(t, PTR) and v:
                    buf = ct.create_string_buffer(m.mem.raw(v, t.size), t.size)
                    copies.append((v, buf))
                    args.append(ct.addressof(buf))
                else:
                    args.append(None if isinstance(t, PTR) else t(v).value)
            exchange = takes_phy and self.in_body
            if exchange:
                self.pull()
            res = f(*(([ct.addressof(self.phy)] if takes_phy else []) + args))
            if exchange:
                self.push(HYBRID_HOOK_EXPORTS)
            for v, buf in copies:
                m.mem.load(v, buf.raw)
            return None if restype is None else int(res) & M32
        return call

    def field(self, name):
        """An item of our state that no export writes back (Case.carry)."""
        f = getattr(self.lib, f"glue_field_{name}")
        f.restype, f.argtypes = ct.c_uint32, [ct.c_void_p]
        return f(self.phy)

    def hybrid_body(self, name, a):
        """Run the original's routine a hook stands for, on this machine.
        a: the hook's arguments (a[0] is our state). The original works
        on its own variables, which push() has just brought up to date."""
        m, cpu, mem = self.m, self.m.cpu, self.m.mem
        if name in HYBRID_BODIES:
            addr, picks = HYBRID_BODIES[name]
            cpu.call(addr, *(a[i] & M32 for i in picks))
            if name == "cedar_hook_rc_filter_measure":
                self.rc_mark = len(m.per.trace)
        elif name == "cedar_hook_tx_dc_cal":
            # ROM-table entry 69 with the TX DC table of the original's
            # saved block, its current PA code and baseband gain, and 0
            table = mem.read(m.addr["g_phyFuns"], 4)
            cpu.call(mem.read(table + 4 * 69, 4), CAL + 12, mem.read(0x3FFB0008, 2), mem.read(0x3FFB000A, 2), 0)
        elif name == "cedar_hook_rx_dc_cal":
            # (bt, rf list, n_total, codes, n_rf): the original uses the
            # mode, the RF list and its length; its second, fourth and
            # fifth arguments are overwritten before any use
            mem.load(HYBRID_SCRATCH, ct.string_at(a[2], a[5] & 0xFF))
            cpu.call(RX_DC_CAL, a[1] & 1, CAL, HYBRID_SCRATCH, 0, 0, a[5] & 0xFF)
        elif name == "cedar_hook_rx_iq_cal":
            cpu.call(RX_IQ_CAL, *RX_IQ_ARGS)
        elif name == "cedar_hook_cal_compare":
            mem.load(HYBRID_SCRATCH, ct.string_at(a[1], 196))
            return cpu.call(CAL_COMPARE, 0, HYBRID_SCRATCH, 1) & 0xFFFF
        elif name == "cedar_hook_cal_export":
            mem.load(buffers.CAL_ADDR, ct.string_at(a[1], buffers.CAL_DATA_SIZE))
            cpu.call(CAL_EXPORT, buffers.CAL_ADDR)
            ct.memmove(a[1], mem.raw(buffers.CAL_ADDR, buffers.CAL_DATA_SIZE), buffers.CAL_DATA_SIZE)
        else:
            raise RuntimeError(f"no original routine known for {name}")
        return 0

    def watch_wrapped(self):
        """Hybrid runs: note every call the original's code makes to a
        link name the firmware wraps (target/esp32/cedar_wrap_list.h and
        the three entry points), with the function it comes from. In the
        firmware such a call reaches our wrapper when caller and callee
        are in different object files of the original, and the original
        otherwise."""
        m, cpu = self.m, self.m.cpu
        with open(os.path.join(env.REPO, "target", "esp32", "cedar_wrap_list.h")) as f:
            names = re.findall(r"^CEDAR_WRAP\((\w+)\)", f.read(), re.M)
        names += ["register_chipv7_phy", "phy_wakeup_init", "phy_close_rf"]
        wrapped = {m.addr[n]: n for n in names if n in m.addr}

        def on_call(target, depth):
            if target in wrapped:
                rng = m.function_range(cpu.pc)
                self.wrapped_calls.add((rng[0] if rng else 0, wrapped[target]))
            if LIB_TEXT[0] <= target < LIB_TEXT[1] and target not in cpu.func_hooks:
                self.orig_code_run.add(f"{target:#x}")
        cpu.on_call = on_call

    def table_report(self, ours):
        """CEDAR_TABLE_LOG=1: which replaced slots are ours now and which
        stay the original's because src/ has no function for them."""
        m = self.m
        table = m.mem.read(m.addr["g_phyFuns"], 4)
        kept = [n for n in range(106) if LIB_TEXT[0] <= m.mem.read(table + 4 * n, 4) < LIB_TEXT[1]]
        if os.environ.get("CEDAR_TABLE_LOG") and not getattr(m, "table_logged", False):
            m.table_logged = True
            print(f"table: {len(ours)} replaced slots ours: {', '.join(map(str, sorted(ours)))}; "
                  f"{len(kept)} still the original's: {', '.join(map(str, kept)) or 'none'}")

    def route_table(self):
        """Point the replaced table slots src/ has a function for at
        those functions and, where the original has no business on our
        side, notice any code of it that still runs. In a hybrid run
        (--table ours) a slot that takes our state is entered through
        an exchange when the original's routine behind a hook calls it:
        import before, the hook's exports after."""
        m, cpu, L = self.m, self.m.cpu, self.lib
        table = m.mem.read(m.addr["g_phyFuns"], 4)
        entry_of = {m.mem.read(table + 4 * n, 4): n for n in range(106)}

        def bind(n, fn):
            cpu.func_hooks[HOOK_BASE + 4 * n] = fn
            m.mem.write(table + 4 * n, 4, HOOK_BASE + 4 * n)

        def slot(name, takes_phy, argtypes, restype):
            f = getattr(L, name)
            f.restype = restype
            f.argtypes = ([ct.c_void_p] if takes_phy else []) + [ct.c_void_p if isinstance(t, PTR) else t
                                                                  for t in argtypes]
            return self.slot_call(f, takes_phy, argtypes, restype)

        ours = [n for n, row in OURS_IN_TABLE.items() if hasattr(L, row[0])]
        for n in ours:
            bind(n, slot(*OURS_IN_TABLE[n]))
        self.table_report(ours)
        if self.hybrid:
            return

        def on_call(target, depth):
            if LIB_TEXT[0] <= target < LIB_TEXT[1] and target not in cpu.func_hooks:
                self.orig_code_run.add(f"entry {entry_of[target]}" if target in entry_of else f"{target:#x}")
        cpu.on_call = on_call

    def run(self, case, args, state, base, bufs=()):
        """state: bytearray copy of the original's variables, starting at
        address 'base'. Modified in place by the export. bufs: content of
        each Buf argument, in order. Returns what the entry point
        returned (or None) and the buffers as they are afterwards."""
        name, takes_phy, restype = CASES[case].ours, CASES[case].takes_phy, CASES[case].restype
        host = [(ct.c_uint8 * len(b)).from_buffer_copy(b) for b in bufs]
        ptrs_in = iter(host)
        pairs = [(ct.c_void_p, ct.addressof(next(ptrs_in))) if isinstance(t, Buf) else (t, a)
                 for t, a in zip(CASES[case].argtypes, args)]
        argtypes, args = [p[0] for p in pairs], [p[1] for p in pairs]
        fields = orig_map_fields()
        buf = (ct.c_uint8 * len(state)).from_buffer(state)
        ptrs = (ct.c_void_p * len(fields))()
        for i, (_, addr) in enumerate(fields):
            ptrs[i] = ct.addressof(buf) + (addr - base)
        L = self.lib
        fn = getattr(L, name)
        fn.restype = restype
        call_args = [t(a) for t, a in zip(argtypes, args)]
        self.state_ref = (state, base)
        mem = self.m.mem
        if self.hybrid:
            # The original's variables are the machine's memory; 'state'
            # is a window on them, refreshed before every exchange.
            def pull():
                state[:] = mem.raw(base, len(state))
                L.cedar_hybrid_import(self.phy, ptrs)

            def push(exports):
                state[:] = mem.raw(base, len(state))
                for e in exports:
                    getattr(L, e)(self.phy, ptrs)
                mem.load(base, bytes(state))
            self.push, self.pull = push, pull
            set_bytes, exports = HYBRID_WRAPPER[name]
            L.cedar_phy_reset(self.phy)
            pull()
            if os.environ.get("CEDAR_HYBRID_BYTES") == "0":
                set_bytes = False     # negative control: must differ
            if set_bytes:
                for addr in INIT_BYTES:
                    mem.write(addr, 1, 1)
        else:
            L.cedar_phy_reset(self.phy)
            L.cedar_hybrid_import(self.phy, ptrs)
            if self.own:
                self.own_install()
        if name == "cedar_register_chipv7_phy" and hasattr(L, "glue_guarded_register"):
            aborted = ct.c_int(0)
            L.glue_guarded_register.restype = restype
            result = L.glue_guarded_register(self.phy, *call_args, ct.byref(aborted))
            self.aborted = bool(aborted.value)
        else:
            result = fn(self.phy, *call_args) if takes_phy else fn(*call_args)
        if self.hybrid:
            if exports:
                self.push(exports)
            elif set_bytes:
                for addr in INIT_BYTES:
                    mem.write(addr, 1, 0)
            state[:] = mem.raw(base, len(state))
            self.state_ref = None
            return (None if self.aborted else result), [bytes(h) for h in host]
        L.cedar_hybrid_export(self.phy, ptrs)
        extras = ["cedar_hybrid_export_runtime", "cedar_hybrid_export_tracking"]
        if CASES[case].init:
            extras.append("cedar_hybrid_export_init")
        for extra in extras:
            if hasattr(L, extra):
                getattr(L, extra)(self.phy, ptrs)
        self.state_ref = None
        return (None if self.aborted else result), [bytes(h) for h in host]


class OursXt(Ours):
    """The reimplementation as Xtensa code in the machine's own
    interpreter (--xt; xt.py builds the image). Same arrangements as
    Ours, with these differences in how they are put together:

    - the state structure and the map of the original's variables are
      in the machine's memory, and the map points at the original's
      variables there, also without --hybrid: import and export run as
      code and exchange with the machine's memory, where the second
      machine has the same content the first one started from;
    - buffers are the machine's own copies, passed by address;
    - the hardware layer is xt_hal.c: ROM entries are called through
      the table by our code, the firmware imports are the same Python
      functions the original's imports are;
    - the table slots of OURS_IN_TABLE hold the addresses of our
      functions (xt_slot<N> of xt_hal.c for those that take the
      state; in a hybrid run with --table ours those go through a
      Python function that adds the state exchange when the
      original's routine behind a hook is the caller);
    - a hook of src/cedar_hooks.h is a Python function at the address
      the link gave it. In a hybrid run it calls our exports, the
      original's routine and our import, all as code on this machine;
      the stop of a case is an exception raised there.

    Spans for the time axis (Cpu.spans) are recorded under the labels
    of HOOK_LABELS: for a calibration of ours the call of its
    function, for one behind a hook the hook with its state exchange."""

    def __init__(self, image, machine, table_ours=False, stop_hook=None, hybrid=False):
        self.image, self.m = image, machine
        self.hook_log = []
        self.aborted = False
        self.orig_code_run = set()
        self.hybrid = hybrid
        self.rc_mark = None
        self.wrapped_calls = set()
        self.stop_hook = stop_hook
        self.table_ours = table_ours
        self.in_body = False
        self.own = OWN_INSTALL and not hybrid
        self.install_problem = None
        image.load(machine, flash=XT_FLASH)
        cpu, mem, sym = machine.cpu, machine.mem, image.syms
        self.phy, self.map = sym["xt_phy"], sym["xt_map"]
        for i, (_, addr) in enumerate(orig_map_fields()):
            mem.write(self.map + 4 * i, 4, addr)
        for rt, name, _ in hook_protos():
            if name in image.stubs:
                cpu.func_hooks[image.stubs[name]] = self.hook(name, rt != "void")
        def table_install(cpu_, a):
            if self.hybrid:
                machine.install_rom_table()
                if self.table_ours:
                    self.route_table()
            elif self.own:
                self.own_install()
        cpu.func_hooks[image.stubs["xt_rom_table_install"]] = table_install
        for label, fn in OURS_FUNCS.items():
            cpu.watch[sym[fn]] = label
        if hybrid:
            self.watch_wrapped()
        if table_ours and not self.own and mem.read(machine.addr["g_phyFuns"], 4):
            self.route_table()

    def own_install(self):
        """As Ours.own_install, with our install running as code on the
        machine's own table: the slots it writes hold the addresses of
        our functions."""
        m = self.m
        table = m.fresh_rom_table()
        before = [m.mem.read(table + 4 * k, 4) for k in range(106)]
        self.ours(INSTALL, self.phy, table)
        written = {k for k in range(106) if m.mem.read(table + 4 * k, 4) != before[k]}
        self.install_check(written)
        self.watch_original()
        self.leak(table)

    def ours(self, name, *args):
        """Call a function of our image."""
        return self.m.cpu.call(self.image.syms[name], *args)

    def field(self, name):
        return self.ours(f"xt_field_{name}")

    def hook(self, name, has_result):
        m = self.m

        def run(cpu, a):
            self.hook_log.append((name, len(m.per.trace)))
            if not self.hybrid:
                if name == self.stop_hook:
                    self.aborted = True
                    raise Stopped()
                return 0 if has_result else None
            s0 = m.snapshot()
            for e in HYBRID_HOOK_EXPORTS:
                self.ours(e, self.phy, self.map)
            s1 = m.snapshot()
            self.in_body = True
            try:
                result = self.hybrid_body(name, a)
            finally:
                self.in_body = False
            s2 = m.snapshot()
            self.ours("cedar_hybrid_import", self.phy, self.map)
            s3 = m.snapshot()
            cpu.spans.append((HOOK_LABELS[name], s0, s3))
            cpu.spans.append(("(state exchange)", s0, s1))
            cpu.spans.append(("(state exchange)", s2, s3))
            return result if has_result else None
        return run

    def hybrid_body(self, name, a):
        """As Ours.hybrid_body; pointers our code passes are addresses
        in this machine and go to the original as they are."""
        m, cpu, mem = self.m, self.m.cpu, self.m.mem
        if name in HYBRID_BODIES:
            addr, picks = HYBRID_BODIES[name]
            cpu.call(addr, *(a[i] for i in picks))
            if name == "cedar_hook_rc_filter_measure":
                self.rc_mark = len(m.per.trace)
        elif name == "cedar_hook_tx_dc_cal":
            table = mem.read(m.addr["g_phyFuns"], 4)
            cpu.call(mem.read(table + 4 * 69, 4), CAL + 12, mem.read(0x3FFB0008, 2), mem.read(0x3FFB000A, 2), 0)
        elif name == "cedar_hook_rx_dc_cal":
            cpu.call(RX_DC_CAL, a[1] & 1, CAL, a[2], 0, 0, a[5] & 0xFF)
        elif name == "cedar_hook_rx_iq_cal":
            cpu.call(RX_IQ_CAL, *RX_IQ_ARGS)
        elif name == "cedar_hook_cal_compare":
            return cpu.call(CAL_COMPARE, 0, a[1], 1) & 0xFFFF
        elif name == "cedar_hook_cal_export":
            cpu.call(CAL_EXPORT, a[1])
        else:
            raise RuntimeError(f"no original routine known for {name}")
        return 0

    def route_table(self):
        m, cpu, sym = self.m, self.m.cpu, self.image.syms
        table = m.mem.read(m.addr["g_phyFuns"], 4)
        entry_of = {m.mem.read(table + 4 * n, 4): n for n in range(106)}
        def exchanged(n):
            def call(cpu_, a):
                if self.in_body:
                    self.ours("cedar_hybrid_import", self.phy, self.map)
                res = self.ours(f"xt_slot{n}", *a)
                if self.in_body:
                    for e in HYBRID_HOOK_EXPORTS:
                        self.ours(e, self.phy, self.map)
                return res
            return call

        ours = [n for n, row in OURS_IN_TABLE.items() if row[0] in sym]
        for n in ours:
            name, takes_phy = OURS_IN_TABLE[n][:2]
            if takes_phy and self.hybrid:
                cpu.func_hooks[HOOK_BASE + 4 * n] = exchanged(n)
                m.mem.write(table + 4 * n, 4, HOOK_BASE + 4 * n)
            else:
                m.mem.write(table + 4 * n, 4, sym[f"xt_slot{n}"] if takes_phy else sym[name])
        self.table_report(ours)
        if self.hybrid:
            return

        def on_call(target, depth):
            if LIB_TEXT[0] <= target < LIB_TEXT[1] and target not in cpu.func_hooks:
                self.orig_code_run.add(f"entry {entry_of[target]}" if target in entry_of else f"{target:#x}")
        cpu.on_call = on_call

    def run(self, case, args, state, base, bufs=()):
        c = CASES[case]
        m, mem = self.m, self.m.mem
        full = [t.addr if isinstance(t, Buf) else int(t(a).value) & M32 for t, a in zip(c.argtypes, args)]
        s0 = m.snapshot()
        self.ours("cedar_phy_reset", self.phy)
        self.ours("cedar_hybrid_import", self.phy, self.map)
        if self.own:
            self.own_install()
        set_bytes, exports = False, ("cedar_hybrid_export", "cedar_hybrid_export_runtime",
                                     "cedar_hybrid_export_tracking") + (("cedar_hybrid_export_init",) if c.init else ())
        if self.hybrid:
            set_bytes, exports = HYBRID_WRAPPER[c.ours]
            if os.environ.get("CEDAR_HYBRID_BYTES") == "0":
                set_bytes = False     # negative control: must differ
            if set_bytes:
                for addr in INIT_BYTES:
                    mem.write(addr, 1, 1)
        s1 = m.snapshot()
        try:
            result = self.ours(c.ours, *(([self.phy] if c.takes_phy else []) + full))
        except Stopped:
            result = None
        s2 = m.snapshot()
        for e in exports:
            self.ours(e, self.phy, self.map)
        if self.hybrid and not exports and set_bytes:
            for addr in INIT_BYTES:
                mem.write(addr, 1, 0)
        m.cpu.spans.append(("entry point alone", s1, s2))
        m.cpu.spans.append(("whole call", s0, m.snapshot()))
        state[:] = mem.raw(base, len(state))
        return result, [mem.raw(t.addr, len(b)) for t, b in zip((t for t in c.argtypes if isinstance(t, Buf)), bufs)]


class Buf:
    """Argument type: pointer to a buffer. fill(seed, model) gives the
    content, 'addr' is where the original's copy lives in the machine,
    'out' says that the content after the run is compared."""

    def __init__(self, label, addr, fill, out=False):
        self.label, self.addr, self.fill, self.out = label, addr, fill, out


_stored_cal = {}

# Init data variants: byte offset -> value, on top of ESP-IDF's default
# (spec/init_data.md). "foff": forced frequency offset of 5 steps;
# "x26": crystal select 1 (26 MHz) instead of "detect".
INIT_VARIANTS = {"": {}, "foff": {105: 1, 106: 5}, "x26": {1: 1}}


def init_data(variant=""):
    data = bytearray(buffers.default_init_data())
    for offset, value in INIT_VARIANTS[variant].items():
        data[offset] = value
    return bytes(data)


def stored_cal(seed, model, variant=""):
    """The calibration structure a full calibration by the original
    leaves, for this seed, model and init data (computed once per process)."""
    if (seed, model, variant) not in _stored_cal:
        m = Machine(seed=seed, **model_options(model))
        m.cpu.max_steps = MAX_STEPS
        m.call("register_chipv7_phy", *buffers.place(m, init=init_data(variant)), buffers.MODES["full"])
        _stored_cal[seed, model, variant] = buffers.read_cal(m)
    return _stored_cal[seed, model, variant]


def after_init(m, seed, model, variant=""):
    """Setup: the original's initialisation from stored calibration."""
    m.call("register_chipv7_phy", *buffers.place(m, init=init_data(variant), cal=stored_cal(seed, model, variant)),
           buffers.MODES["none"])


def options_set(m, seed, model):
    """Setup: before the first initialisation, the Wi-Fi-disabled option
    (spec/runtime.md 7.2) and "Wi-Fi channels only" (spec/state.md) set."""
    m.mem.write(0x3FFB0039, 1, 1)
    m.mem.write(0x3FFB02A7, 1, 1)


def corners_set(m, seed, model):
    """Setup: the transmit filter corner parameters (spec/cal_synth_rc.md
    6.2) at 75 and 150 instead of 95 and 195, as the one routine that
    writes them would leave them."""
    m.mem.write(0x3FFB002D, 1, 75)
    m.mem.write(0x3FFB002C, 1, 150)


# PA codes the table of spec/tx_power.md 9 does not have: the ones a
# TX power limit below the lowest level produces from a calibrated
# high nibble of 5, 6 or 7 (spec/tx_power.md 5 step 3), and others.
OFF_TABLE = (0x5E, 0x57, 0x56, 0x52, 0x51, 0x50, 0x6E, 0x67, 0x7E, 0x72, 0x3F, 0x9F)


def gain_miss(m, seed, model):
    """Setup on a random state: make the analogue gain selection matter
    and miss its table. "Gain forced" clear so that the result is
    written; the accumulated attenuation correction and the tracking
    correction small, so that the digital gains are not all clamped
    (with random 16-bit values they are, and the reference of the
    selection never shows); the current PA code off the table on three
    seeds of four."""
    pick = hashlib.sha256(f"{seed}:gain miss".encode()).digest()
    mem = m.mem
    mem.write(0x3FFB0255, 1, 0)                                    # gain forced
    mem.write(CAL + 182, 2, (pick[0] % 41 - 20) & 0xFFFF)          # accumulated attenuation correction
    mem.write(CAL + 184, 1, (pick[1] % 25 - 12) & 0xFF)            # correction power
    for k in range(8):                                             # slot gains near their real range
        mem.write(0x3FFB0274 + k, 1, (pick[2 + k] % 60 - 70) & 0xFF)
    for k in range(24):                                            # TX attenuation as a calibration leaves it
        mem.write(CAL + 96 + k, 1, 20 + pick[(10 + k) % 32] % 50)
    if seed % 4:
        mem.write(0x3FFB0008, 2, OFF_TABLE[pick[31] % len(OFF_TABLE)])
    mem.write(0x3FFB000A, 2, (0x20, 0xA0, 0x120, 0x30)[pick[30] % 4])


def tracking_miss(m, seed, model):
    """Setup on a random state: gain_miss(), and the gates of the
    tracking loop open (spec/tx_tracking.md 2) so that it gets as far as
    applying the gain table."""
    gain_miss(m, seed, model)
    pick = hashlib.sha256(f"{seed}:tracking miss".encode()).digest()
    mem = m.mem
    mem.write(0x3FFB0049, 1, 0)                                    # tracking disabled
    mem.write(0x3FFB0257, 1, 0)
    mem.write(0x3FFB025F, 1, (0, 0, 10)[pick[0] % 3])
    for k in range(17):
        mem.write(0x3FFB0280 + k, 1, (0x4E, 0x30, 0x60)[pick[1] % 3])
    mem.write(CAL + 180, 2, (0, 300, -300)[pick[2] % 3] & 0xFFFF)
    m.per.force(0x3FF4E050, 1, 1)


def low_limit(m, seed, model):
    """Setup: the original's initialisation from stored calibration,
    then a TX power limit of 10 dBm, below the lowest level: the PA
    code that leaves is not in the table when the calibrated code
    has high nibble 5 (0x5e) and tracking is disabled."""
    after_init(m, seed, model)
    m.call("phy_set_most_tpw", 40)


def after_init_foff(m, seed, model):
    after_init(m, seed, model, "foff")


def after_init_rx_clear(m, seed, model):
    """Setup: initialisation from stored calibration, then flags bits 8
    (Bluetooth RX DC) and 10 (RX IQ) cleared, so that a rerun of the RX
    gain set-up calibrates everything it can."""
    after_init(m, seed, model)
    m.mem.write(0x3FFB0058, 4, m.mem.read(0x3FFB0058, 4) & ~0x500)


def stamp(cal, init):
    """Checksum of a calibration structure over itself and the init data
    (spec/cal_data.md section 2), written into a copy."""
    cal = bytearray(cal)
    cal[0:4] = bytes((0xFF, 0x12, 0, 0))
    total = sum(int.from_bytes(cal[i:i + 4], "little") for i in range(0, 1384, 4))
    total += sum(int.from_bytes(init[i:i + 4], "little") for i in range(0, 128, 4))
    cal[1384:1388] = (~total & 0xFFFFFFFF).to_bytes(4, "little")
    return bytes(cal)


def filled_cal(seed, model):
    """A valid stored structure in which the bytes of the saved block's
    image that no specified procedure uses (spec/cal_data.md 1.1:
    offsets 76..77, 128, 137, 139..143, 186..187, 192..195) hold
    seed-derived values: the restore must carry them all."""
    data = bytearray(stored_cal(seed, model))
    fill = hashlib.sha256(f"{seed}:filled".encode()).digest()
    for i, offset in enumerate((76, 77, 128, 137, 139, 140, 141, 142, 143, 186, 187, 192, 193, 194, 195)):
        data[1036 + offset] = fill[i] | 1
    return stamp(data, init_data())


# What the comparison of phase 8 looks at in the saved block
# (spec/cal_data.md 5): (offset, kind). "u16", "s8", "u8" are whole
# values; "iq_hi" and "iq_lo" the two signed parts of a word, bits
# [10:6] and [5:0].
COMPARED = ([(o, "u16") for row in range(5) for o in (12 + 8 * row, 14 + 8 * row)]
            + [(o, "u16") for row in range(3) for o in (152 + 8 * row, 154 + 8 * row)]
            + [(o, k) for o in (52, 54, 56, 58, 60, 62, 146, 148, 150) for k in ("iq_hi", "iq_lo")]
            + [(o, "s8") for o in range(96, 120)] + [(138, "u8")] + [(o, "u8") for o in range(64, 73)])
# ... and places next to them that it does not look at: the third and
# fourth entry of a DC row, bits [15:11] of an IQ word, the last three
# TX capacitor values.
NOT_COMPARED = [(16, "u16"), (50, "u16"), (158, "u16"), (52, "iq_top"), (150, "iq_top"), (73, "u8"), (75, "u8")]


def moved_cal(seed, model):
    """A valid stored structure in which one item of the saved block's
    image is moved by a seed-chosen amount around the threshold of the
    comparison (3 to 6 either way), or one uncompared neighbour by 9,
    and the checksum redone. A full calibration from it returns whether
    that item counts."""
    data = bytearray(stored_cal(seed, model))
    pick = hashlib.sha256(f"{seed}:moved".encode()).digest()
    if pick[0] % 8 == 0:
        (offset, kind), delta = NOT_COMPARED[pick[1] % len(NOT_COMPARED)], 9
    else:
        (offset, kind), delta = COMPARED[pick[1] % len(COMPARED)], (5, -5, 4, -4, 6, -6, 5, -3)[pick[2] % 8]
    at = 1036 + offset
    shift, bits = {"u16": (0, 16), "s8": (0, 8), "u8": (0, 8), "iq_hi": (6, 5), "iq_lo": (0, 6), "iq_top": (11, 5)}[kind]
    size = 2 if bits != 8 else 1
    word = int.from_bytes(data[at:at + size], "little")
    mask = ((1 << bits) - 1) << shift
    word = (word & ~mask) | ((((word & mask) >> shift) + delta) << shift & mask)
    data[at:at + size] = word.to_bytes(size, "little")
    return stamp(data, init_data())


MAX_STEPS = 50_000_000   # interpreter limit per machine; a full calibration needs about a million
INIT = Buf("init data", buffers.INIT_ADDR, lambda seed, model: buffers.default_init_data())
CAL_ZERO = Buf("calibration structure", buffers.CAL_ADDR,
               lambda seed, model: bytes(buffers.CAL_DATA_SIZE), out=True)
CAL_STORED = Buf("calibration structure", buffers.CAL_ADDR, stored_cal, out=True)
CAL_FILLED = Buf("calibration structure", buffers.CAL_ADDR, filled_cal, out=True)
CAL_MOVED = Buf("calibration structure", buffers.CAL_ADDR, moved_cal, out=True)
INIT_FOFF = Buf("init data", buffers.INIT_ADDR, lambda seed, model: init_data("foff"))
CAL_FOFF = Buf("calibration structure", buffers.CAL_ADDR, lambda seed, model: stored_cal(seed, model, "foff"), out=True)
INIT_X26 = Buf("init data", buffers.INIT_ADDR, lambda seed, model: init_data("x26"))
CAL_X26 = Buf("calibration structure", buffers.CAL_ADDR, lambda seed, model: stored_cal(seed, model, "x26"), out=True)


def bad_cal(seed, model):
    """A stored structure with one data byte changed: the checksum fails."""
    data = bytearray(stored_cal(seed, model))
    data[1036 + 64] ^= 0x10
    return bytes(data)


CAL_BAD = Buf("calibration structure", buffers.CAL_ADDR, bad_cal, out=True)


def after_close(m, seed, model):
    """Setup: initialisation from stored calibration, then phy_close_rf."""
    after_init(m, seed, model)
    m.call("phy_close_rf")


# The calibrations src/ has both ways (src/cedar_hooks.h): short name
# for --ours -> the macro that sends it back to its hook.
OURS_CALS = {"synth": "CEDAR_USE_HOOK_SYNTH_CAL", "rc": "CEDAR_USE_HOOK_RC_FILTER",
             "compare": "CEDAR_USE_HOOK_CAL_COMPARE", "export": "CEDAR_USE_HOOK_CAL_EXPORT",
             "txcap": "CEDAR_USE_HOOK_TX_CAP", "supply": "CEDAR_USE_HOOK_SUPPLY_REF",
             "txpower": "CEDAR_USE_HOOK_TX_POWER", "txdc": "CEDAR_USE_HOOK_TX_DC",
             "txiq": "CEDAR_USE_HOOK_TX_IQ", "bttxdc": "CEDAR_USE_HOOK_BT_TX_DC",
             "bttxiq": "CEDAR_USE_HOOK_BT_TX_IQ", "bttxpower": "CEDAR_USE_HOOK_BT_TX_POWER",
             "rxdc": "CEDAR_USE_HOOK_RX_DC", "rxiq": "CEDAR_USE_HOOK_RX_IQ"}
REG = "cedar_register_chipv7_phy"
IGNORE_INIT = ()
# Labels of the parts that the time axis reports separately (--timing):
# the calibrations, by the hook that stands for each, and for those src/
# has, the function of ours that is timed instead when it runs. The
# parts are found on our side; the original's time for a part is the
# time between the same accesses in its trace (xt.timing_report).
HOOK_LABELS = {"cedar_hook_synth_calibrate_all": "synth", "cedar_hook_rc_filter_measure": "rc",
               "cedar_hook_tx_dc_cal": "txdc", "cedar_hook_tx_cap_tune": "txcap",
               "cedar_hook_supply_temp_ref": "supply", "cedar_hook_tx_iq_cal": "txiq",
               "cedar_hook_tx_power_cal": "txpower", "cedar_hook_bt_tx_dc_cal": "bttxdc",
               "cedar_hook_bt_tx_iq_cal": "bttxiq", "cedar_hook_bt_tx_power_cal": "bttxpower",
               "cedar_hook_rx_dc_cal": "rxdc", "cedar_hook_rx_iq_cal": "rxiq",
               "cedar_hook_cal_compare": "compare", "cedar_hook_cal_export": "export"}
OURS_FUNCS = {"synth": "cedar_synth_calibrate_all", "rc": "cedar_rc_filter_measure",
              "compare": "cedar_cal_data_compare", "export": "cedar_cal_data_export",
              "txcap": "cedar_tx_cap_tune", "supply": "cedar_supply_temp_ref",
              "txpower": "cedar_tx_power_calibrate", "txdc": "cedar_tx_dc_calibrate",
              "txiq": "cedar_tx_iq_calibrate", "bttxdc": "cedar_bt_tx_dc_calibrate",
              "bttxiq": "cedar_bt_tx_iq_calibrate", "bttxpower": "cedar_bt_tx_power_calibrate",
              "rxdc": "cedar_rx_dc_calibrate", "rxiq": "cedar_rx_iq_calibrate"}
# One row of CASES. model: model options the case needs. state: "random"
# (seed-derived variables inside the ranges of spec/state.md, ROM table
# installed) or "boot" (variables as linked). setup(machine, seed, model)
# runs on both machines before the compared call. ignore: (first address,
# last address) ranges of the variables left out of the state comparison.
# init: an initialisation case. On our side the replaced table entries
# that ROM code calls are ours (OURS_IN_TABLE), the state goes back
# through cedar_hybrid_export_init as well, and any hook that is
# reached fails the case. stop: (address in the reference
# ELF, hook name): the original is stopped when it calls that address
# and ours when it calls that hook, and what both did up to there is
# compared (for a calibration behind a hook that has no implementation;
# no case needs it now). carry: (address, size, item of our state)
# for variables the entry point writes that no export of the hybrid
# map writes back: the harness takes them from our state itself.
# orig is an exported link name, or an address in the reference ELF
# for a global routine nothing imports by name.
Case = collections.namedtuple("Case", "orig ours takes_phy argtypes restype gen model state setup ignore init stop carry",
                              defaults=("", "random", None, (), False, None, ()))
CARRY_FIELDS = ("bt_power_track_en",)

U8, I8, INT, BOOL = ct.c_uint8, ct.c_int8, ct.c_int, ct.c_bool
BW = (0, 1, 2, 3, 5)

# case -> (exported symbol of the original, our function, whether ours takes
# the state first, argument types, result type, argument generator)
CASES = {
    "set_channel": ("chip_v7_set_chan_nomac", "cedar_set_channel", True, [U8, U8], None,
                    lambda r: [r.randint(1, 14), r.choice(BW)]),
    "agc_disable": ("disable_wifi_agc", "cedar_agc_disable", False, [], None, None),
    "agc_enable": ("enable_wifi_agc", "cedar_agc_enable", False, [], None, None),
    "hw_switch_off": ("phy_dis_hw_set_freq", "cedar_hw_freq_switch_off", False, [], None, None),
    "hw_switch_on": ("phy_en_hw_set_freq", "cedar_hw_freq_switch_on", True, [], None, None),
    # spec/runtime.md
    "read_hw_noisefloor": ("read_hw_noisefloor", "cedar_read_hw_noisefloor", True, [], INT, None),
    "noise_check_loop": ("noise_check_loop", "cedar_noise_check_loop", True, [INT, INT], None,
                         lambda r: [r.randint(0, 1), r.randint(0, 1)]),
    "bb_wdt_int_enable": ("bb_wdt_int_enable", "cedar_bb_wdt_int_enable", True, [U8], None,
                          lambda r: [r.choice((0, 1, 2, 255))]),
    "bb_wdt_timeout_clear": ("bb_wdt_timeout_clear", "cedar_bb_wdt_timeout_clear", True, [], None, None),
    "ant_dft_cfg": ("ant_dft_cfg", "cedar_ant_dft_cfg", True, [BOOL], None, lambda r: [r.randint(0, 1)]),
    "ant_tx_cfg": ("ant_tx_cfg", "cedar_ant_tx_cfg", True, [U8], None, lambda r: [r.choice((0, 1, 2, 3, 255))]),
    "ant_rx_cfg": ("ant_rx_cfg", "cedar_ant_rx_cfg", True, [BOOL, U8, U8], None,
                   lambda r: [r.randint(0, 1), r.choice((0, 1, 2, 3)), r.choice((0, 1, 2, 3))]),
    "phy_force_wifi_chan": ("phy_force_wifi_chan", "cedar_phy_force_wifi_chan", True, [], None, None),
    "phy_unforce_wifi_chan": ("phy_unforce_wifi_chan", "cedar_phy_unforce_wifi_chan", True, [], None, None),
    "phy_get_fetx_delay": ("phy_get_fetx_delay", "cedar_phy_get_fetx_delay", True, [], ct.c_uint16, None),
    "phy_disable_low_rate": ("phy_disable_low_rate", "cedar_phy_disable_low_rate", True, [], None, None),
    "phy_wifi_enable_set": ("phy_wifi_enable_set", "cedar_phy_wifi_enable_set", True, [U8], None,
                            lambda r: [r.choice((0, 1, 2, 255))]),
    "phy_init_param_set": ("phy_init_param_set", "cedar_phy_init_param_set", True, [U8], None,
                           lambda r: [r.randint(0, 255)]),
    "phy_get_rf_cal_version": ("phy_get_rf_cal_version", "cedar_phy_get_rf_cal_version", True, [], ct.c_uint32, None),
    "phy_set_most_tpw": ("phy_set_most_tpw", "cedar_phy_set_most_tpw", True, [I8], None,
                         lambda r: [r.randint(-20, 100)]),
    "phy_get_most_tpw": ("phy_get_most_tpw", "cedar_phy_get_most_tpw", True, [], I8, None),
    # spec/tx_tracking.md
    "tx_pwctrl_background": ("tx_pwctrl_background", "cedar_tx_pwctrl_background", True, [INT, INT], None,
                             lambda r: [r.randint(0, 1), r.randint(0, 1)]),
    "set_rx_sense": ("set_rx_sense", "cedar_set_rx_sense", True, [INT], None,
                     lambda r: [r.randint(-128, 127)]),
    # The analogue gain selection with a PA code that is not in its table
    # (spec/tx_power.md 9 step 1): the original's reference is then a
    # register nobody set. *_miss: a random state steered so that the
    # selection matters; the floor level is random there, so "the floor
    # level" and "5" are told apart. most_tpw_low and set_channel_low:
    # the way the case arises in a firmware, after an initialisation.
    "set_channel_miss": ("chip_v7_set_chan_nomac", "cedar_set_channel", True, [U8, U8], None,
                         lambda r: [r.randint(1, 14), r.choice(BW)], "", "random", gain_miss),
    "most_tpw_miss": ("phy_set_most_tpw", "cedar_phy_set_most_tpw", True, [I8], None,
                      lambda r: [r.randint(-20, 100)], "", "random", gain_miss),
    "tracking_miss": ("tx_pwctrl_background", "cedar_tx_pwctrl_background", True, [INT, INT], None,
                      lambda r: [1, r.randint(0, 1)], "", "random", tracking_miss),
    "most_tpw_low": ("phy_set_most_tpw", "cedar_phy_set_most_tpw", True, [I8], None,
                     lambda r: [r.choice((51, 44, 40, 34, 30, 20, 8, -20))], INIT_MODEL, "boot",
                     after_init, IGNORE_INIT, True),
    "set_channel_low": ("chip_v7_set_chan_nomac", "cedar_set_channel", True, [U8, U8], None,
                        lambda r: [r.randint(1, 14), 0], INIT_MODEL, "boot", low_limit, IGNORE_INIT, True),
    # spec/init_overview.md, spec/init_entry.md. init_full, init_partial and
    # the init_full_* variants calibrate to the end, all of it in src/.
    "init_full": ("register_chipv7_phy", REG, True, [INIT, CAL_ZERO, INT], INT,
                  lambda r: [buffers.MODES["full"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    "init_none": ("register_chipv7_phy", REG, True, [INIT, CAL_STORED, INT], INT,
                  lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    "init_partial": ("register_chipv7_phy", REG, True, [INIT, CAL_STORED, INT], INT,
                     lambda r: [buffers.MODES["partial"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    # calibrating with "Wi-Fi channels only" set (14 records instead of
    # 85 in the fill and in the export) and with the 26 MHz crystal
    "init_full_opts": ("register_chipv7_phy", REG, True, [INIT, CAL_ZERO, INT], INT,
                       lambda r: [buffers.MODES["full"]], INIT_MODEL, "boot", options_set, IGNORE_INIT, True),
    "init_full_x26": ("register_chipv7_phy", REG, True, [INIT_X26, CAL_ZERO, INT], INT,
                      lambda r: [buffers.MODES["full"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    # full calibration over a valid stored structure with one item moved:
    # the comparison of phase 8 decides the return value
    "init_full_moved": ("register_chipv7_phy", REG, True, [INIT, CAL_MOVED, INT], INT,
                        lambda r: [buffers.MODES["full"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    # ... and with the two transmit corner parameters at their other setting
    "init_full_corner": ("register_chipv7_phy", REG, True, [INIT, CAL_ZERO, INT], INT,
                         lambda r: [buffers.MODES["full"]], INIT_MODEL, "boot", corners_set, IGNORE_INIT, True),
    # variants: unused bytes of the stored block filled; forced frequency
    # offset in the init data; 26 MHz crystal selected in the init data
    "init_none_filled": ("register_chipv7_phy", REG, True, [INIT, CAL_FILLED, INT], INT,
                         lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    "init_none_foff": ("register_chipv7_phy", REG, True, [INIT_FOFF, CAL_FOFF, INT], INT,
                       lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    "init_none_x26": ("register_chipv7_phy", REG, True, [INIT_X26, CAL_X26, INT], INT,
                      lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    "init_none_opts": ("register_chipv7_phy", REG, True, [INIT, CAL_STORED, INT], INT,
                       lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", options_set, IGNORE_INIT, True),
    "wakeup_foff": ("phy_wakeup_init", "cedar_phy_wakeup_init", True, [], None, None, INIT_MODEL, "boot",
                    after_init_foff, IGNORE_INIT, True),
    # a second call: the wake path, whatever the arguments
    "init_again": ("register_chipv7_phy", REG, True, [INIT, CAL_STORED, INT], INT,
                   lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", after_init, IGNORE_INIT, True),
    # stored data that fails the check: the fallback to a full calibration
    "init_badsum": ("register_chipv7_phy", REG, True, [INIT, CAL_BAD, INT], INT,
                    lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot", None, IGNORE_INIT, True),
    "wakeup": ("phy_wakeup_init", "cedar_phy_wakeup_init", True, [], None, None, INIT_MODEL, "boot",
               after_init, IGNORE_INIT, True),
    "wakeup_closed": ("phy_wakeup_init", "cedar_phy_wakeup_init", True, [], None, None, INIT_MODEL, "boot",
                      after_close, IGNORE_INIT, True),
    "close_rf": ("phy_close_rf", "cedar_phy_close_rf", True, [], None, None, INIT_MODEL, "boot",
                 after_init, IGNORE_INIT, True),
    # spec/cal_bt_tx.md 3: three exported functions outside the init path.
    # The rerun of the RX gain set-up (3.1) is a global routine without an
    # importer, called by address; after an initialisation from stored data
    # it costs a Wi-Fi RX DC calibration, and with flags bits 8 and 10
    # cleared first (rx_gain_rerun_all) also the Bluetooth one and the RX
    # IQ calibration, all with "initialised" 0 as after init.
    "rx_gain_rerun": (0x400D2820, "cedar_rx_gain_rerun", True, [U8], None,
                      lambda r: [r.randint(0, 11)], INIT_MODEL, "boot", after_init, IGNORE_INIT, True),
    "rx_gain_rerun_all": (0x400D2820, "cedar_rx_gain_rerun", True, [U8], None,
                          lambda r: [r.randint(0, 11)], INIT_MODEL, "boot", after_init_rx_clear, IGNORE_INIT, True),
    "rx_gain_level": ("rx_gain_level", "cedar_rx_gain_level", True, [BOOL], None,
                      lambda r: [r.randint(0, 1)], INIT_MODEL, "boot", after_init, IGNORE_INIT, True),
    # the byte is stored as it comes; nothing exports it (the firmware links
    # the original's function), so it is taken from our state
    "phy_bt_power_track": ("phy_bt_power_track", "cedar_phy_bt_power_track", True, [U8], None,
                           lambda r: [r.choice((0, 1, 2, 0x55, 255))], "", "random", None, (), False, None,
                           ((0x3FFB02A4, 1, "bt_power_track_en"),)),
    # spec/standalone.md 2.3: the six replaced table entries no specified
    # procedure calls, by address in the reference ELF. Entry 18 ends in
    # the ROM's entry 17; its two enables are 0 or 1 here, because the
    # hardware layer's function for entry 17 takes them as bool and the
    # original passes their low 8 bits on (spec/standalone.md 2.3). Entry
    # 32 waits on bit 24 of a register the model answers by seed, and on
    # the microsecond counter (both ends occur).
    "rom18_start_tx_tone": (0x400D0318, "cedar_rom18_start_tx_tone", False, [INT] * 6, None,
                            lambda r: [r.randint(0, 1), r.choice((0, 1, 5, 10, 20, 39, -1, -5, -20, 1000)),
                                       r.randint(0, 255), r.randint(0, 1),
                                       r.choice((0, 3, 7, 40, -3, -40, 0x7FFF)), r.randint(0, 0x1FF)]),
    "rom20_bb_bss_bw_40_en": (0x400D0544, "cedar_rom20_bb_bss_bw_40_en", False, [INT], None,
                              lambda r: [r.choice((0, 0, 1, 2, 0x100, -1))]),
    "rom23_bb_tx_ht20_cen": (0x400D039C, "cedar_rom23_bb_tx_ht20_cen", False, [INT], None,
                             lambda r: [r.choice((0, 1, 2, 3, 0x100, -1))]),
    "rom31_phy_get_noisefloor": (0x400D03D0, "cedar_rom31_phy_get_noisefloor", False, [], ct.c_int16, None),
    "rom32_check_noise_floor": (0x400D0450, "cedar_rom32_check_noise_floor", False, [], ct.c_int16, None),
    "rom100_get_rf_gain_qdb": (0x40082E44, "cedar_rom100_get_rf_gain_qdb", False, [U8], U8,
                               lambda r: [r.choice((0, 1, 2, 3, 4, 5, 6, 7, 8, 255))]),
    # spec/standalone.md 1.4: link names the stock Wi-Fi library or CedarMAC
    # imports that had no function of their own. The names on our side are
    # the ones the harness looks for; a case whose function src/ does not
    # have yet is left out of "all" and says so.
    "ant_wifitx_cfg": ("ant_wifitx_cfg", "cedar_ant_wifitx_cfg", True, [U8, U8], None,
                       lambda r: [r.choice((0, 1, 2, 3, 15, 0x35, 255)), r.choice((0, 1, 2, 3, 15, 0x9A, 255))]),
    "ant_wifirx_cfg": ("ant_wifirx_cfg", "cedar_ant_wifirx_cfg", True, [BOOL, U8, U8], None,
                       lambda r: [r.randint(0, 1), r.choice((0, 1, 2, 3, 15, 0x35)), r.choice((0, 1, 2, 3, 15, 0x9A))]),
    "bb_wdt_get_status": ("bb_wdt_get_status", "cedar_bb_wdt_get_status", True, [], ct.c_uint32, None),
    "phy_enable_low_rate": ("phy_enable_low_rate", "cedar_phy_enable_low_rate", True, [], None, None),
    "phy_chan_dump_cfg": ("phy_chan_dump_cfg", "cedar_phy_chan_dump_cfg", True, [BOOL, U8, BOOL, BOOL, BOOL], None,
                          lambda r: [r.randint(0, 1), r.choice((0, 1, 5, 15, 16, 0xA7, 255)), r.randint(0, 1),
                                     r.randint(0, 1), r.randint(0, 1)]),
    "phy_chan_filt_set": ("phy_chan_filt_set", "cedar_phy_chan_filt_set", True, [BOOL, BOOL], None,
                          lambda r: [r.randint(0, 1), r.randint(0, 1)]),
    "phy_change_channel_nomac": ("phy_change_channel_nomac", "cedar_phy_change_channel_nomac", True,
                                 [ct.c_uint16, BOOL, BOOL, I8], INT,
                                 lambda r: [r.choice([2412 + 5 * k for k in range(13)] + [2484]), r.randint(0, 1),
                                            r.randint(0, 1), r.choice(BW)]),
    # two link names of the stock Wi-Fi library that are procedures src/ has
    # under another name: the per-channel settings (spec/channel_change.md 7)
    # and the init data parse (spec/init_data.md), whose result is not compared
    # (ours returns nothing; spec/standalone.md 1.4 says what the link name returns)
    "set_chan_misc": ("chip_v7_set_chan_misc", "cedar_channel_settings", True, [I8], None,
                      lambda r: [r.randint(1, 14)]),
    "init_param": ("register_chipv7_phy_init_param", "cedar_parse_init_data", True, [INIT], None, None,
                   INIT_MODEL, "boot", after_init, IGNORE_INIT, True),
}
CASES = {name: Case(*row) for name, row in CASES.items()}
# CALIBRATING: the cases that calibrate to the end besides init_badsum.
# Left out of "all": on the tracking path the original's reference for an
# off-table PA code is whatever unrelated code left in a register
# (spec/tx_power.md 9, path C), so there is nothing to be equal to. The
# case runs by name and shows, with --stale-log, where the value came from.
NOT_IN_ALL = ("tracking_miss",)
CALIBRATING = ("init_full", "init_partial", "init_full_opts", "init_full_x26", "init_full_corner",
               "init_full_moved")


CAL, BOARD = 0x3FFB0058, 0x3FFB01A8  # blocks of spec/state.md


def constrain(m, seed):
    """Bring the random state inside the value ranges of spec/state.md."""
    mem = m.mem

    def mod(addr, n, count=1, base=0):
        for i in range(count):
            mem.write(addr + i, 1, base + mem.read(addr + i, 1) % n)

    mod(CAL + 81, 14, base=1)            # current channel
    mod(CAL + 83, 4)                     # bandwidth configuration
    mod(BOARD + 1, 3)                    # crystal select
    mod(BOARD + 20, 6, 8)                # per-rate levels
    mod(BOARD + 29, 6, 2)                # 11b power indexes
    mem.write(BOARD + 31, 1, (0, 2, 3)[mem.read(BOARD + 31, 1) % 3])  # limit mode
    mod(0x3FFB0045, 6)                   # floor level
    mod(0x3FFB0264, 6, 17)               # level per rate class
    mod(0x3FFB02C0, 28, 11)              # channel data source map
    # Random bytes are almost never zero, which would leave the "flag
    # clear" side of every test unexercised: clear each flag half the time.
    flags = [0x3FFB0040, 0x3FFB0041, 0x3FFB0042, 0x3FFB0043, 0x3FFB0044, 0x3FFB0048,
             0x3FFB0049, 0x3FFB0255, 0x3FFB0257, 0x3FFB02A5, 0x3FFB02A6, 0x3FFB02A7,
             CAL + 82, BOARD + 28, BOARD + 78,
             0x3FFB003E]                 # CCA threshold correction: usually 0
    pick = hashlib.sha256(f"{seed}:flags".encode()).digest()
    for i, addr in enumerate(flags):
        if pick[i] & 1:
            mem.write(addr, 1, 0)
    # TX power tracking (spec/tx_tracking.md): random values almost never
    # pass the measurement gate, so steer towards it on half the seeds.
    if pick[20] & 1:
        mem.write(0x3FFB0256, 1, 1)                  # a measurement is armed
        m.per.fixed[0x3FF4E050] = (0x07000000, 0)    # detector result valid
    if pick[21] & 1:
        mem.write(0x3FFB025F, 1, mem.read(0x3FFB025F, 1) % 6)   # early passes
    if pick[22] & 1:                                 # small error accumulator
        mem.write(CAL + 180, 2, (mem.read(CAL + 180, 2) % 200 - 100) & 0xFFFF)
    rx_max = 30 + mem.read(CAL + 176, 1) % 90
    mem.write(CAL + 176, 1, rx_max)
    mem.write(0x3FFB0012, 1, mem.read(0x3FFB0012, 1) % 29)


Run = collections.namedtuple("Run", "result trace state bufs model stamps spans", defaults=(None, None))
STALE_LOG = False    # --stale-log
XT_FLASH = True      # --xt-place: our code counts as running from flash
TIMING = None        # --timing, --elapsed: (number of differences to list, [(from, to) patterns])
EXTRA_IGNORE = []    # --ignore: (first, last) address ranges left out of the state comparison


def differences(seed, case, args, a, b, base, names, verbose):
    """Print how run b differs from run a. Returns True if it does not."""
    ok = True
    c = CASES[case]
    if c.restype is not None and a.result is not None and b.result is not None:
        mask = (1 << (8 * ct.sizeof(c.restype))) - 1
        if (a.result & mask) != (int(b.result) & mask):
            ok = False
            print(f"seed {seed}: args {args}: result {a.result & mask:#x} ({names[0]}), "
                  f"{int(b.result) & mask:#x} ({names[1]})")
    if os.environ.get("CEDAR_TRACE_LEN"):
        print(f"seed {seed}: args {args}: {len(a.trace)} accesses, results {a.result} and {b.result}")
    if a.trace != b.trace:
        ok = False
        n = next((i for i, (x, y) in enumerate(zip(a.trace, b.trace)) if x != y), min(len(a.trace), len(b.trace)))
        print(f"seed {seed}: traces differ at access {n} ({names[0]} {len(a.trace)}, {names[1]} {len(b.trace)})")
        if verbose:
            lo_i = max(0, n - 4)
            fo = format_trace(a.trace[lo_i:n + 4]).splitlines()
            fu = format_trace(b.trace[lo_i:n + 4]).splitlines()
            for i in range(max(len(fo), len(fu))):
                mark = ">>" if lo_i + i == n else "  "
                print(f"  {mark} {fo[i] if i < len(fo) else '':<28} | {fu[i] if i < len(fu) else ''}")

    def byte_runs(x, y, origin, skip=()):
        diffs = [origin + i for i in range(len(x)) if x[i] != y[i]
                 and not any(lo <= origin + i <= hi for lo, hi in skip)]
        runs = []
        for d in diffs:
            if runs and d == runs[-1][1] + 1:
                runs[-1][1] = d
            else:
                runs.append([d, d])
        return len(diffs), ", ".join(f"{p:#x}" if p == q else f"{p:#x}..{q:#x}" for p, q in runs[:12])

    n, where = byte_runs(a.state, b.state, base, tuple(c.ignore) + tuple(EXTRA_IGNORE))
    if n:
        ok = False
        print(f"seed {seed}: final state differs in {n} bytes: {where}")
        if verbose:
            for i in [i for i in range(len(a.state)) if a.state[i] != b.state[i]][:64]:
                print(f"     {base + i:#x}: {a.state[i]:02x} ({names[0]}), {b.state[i]:02x} ({names[1]})")
    bufs = [t for t in c.argtypes if isinstance(t, Buf)]
    for t, x, y in zip(bufs, a.bufs, b.bufs):
        n, where = byte_runs(x, y, 0) if t.out else (0, "")
        if n:
            ok = False
            print(f"seed {seed}: {t.label} differs in {n} bytes, at offsets {where}")
    for part in a.model:
        x, y = a.model[part], b.model[part]
        keys = sorted((k for k in x.keys() | y.keys() if x.get(k) != y.get(k)), key=repr)
        if keys:
            ok = False

            def show(k):
                return f"{k:#x}" if isinstance(k, int) else "%02x.%d.%02x" % k
            print(f"seed {seed}: model state differs: {part} in {len(keys)} places: "
                  + ", ".join(show(k) for k in keys[:12]))
    return ok


def one_seed(lib, case, args, seed, verbose, model=None, self_check=False, perturb=(), hybrid=False):
    flags_addr = 0x3FFB0058  # calibration-done flags (spec/state.md)
    c = CASES[case]
    model = c.model if model is None else model
    model = ",".join(filter(None, [model, MODEL_ADD]))
    bufs = [t for t in c.argtypes if isinstance(t, Buf)]
    content = [t.fill(seed, model) for t in bufs]

    def prepare(ours=False, perturb=()):
        # own: our side installs the table itself (Ours.own_install, at the
        # start of the compared call); the original's routine is not run
        own = ours and OWN_INSTALL and not hybrid
        m = Machine(seed=seed, **model_options(model))
        m.cpu.max_steps = MAX_STEPS
        for addr, mask, value in perturb:
            m.per.force(addr, mask, value)
        if c.state == "random":
            m.randomise_state(seed)
            constrain(m, seed)
            if own:
                m.fresh_rom_table()
            else:
                m.install_rom_table()
            # "Synthesiser data prepared": set on three seeds of four, so that
            # the ROM retune path used before that point is exercised too.
            flags = m.mem.read(flags_addr, 4)
            m.mem.write(flags_addr, 4, (flags & ~0x10) if seed % 4 == 0 else (flags | 0x10))
        if c.setup:
            c.setup(m, seed, model)
        if ours and not hybrid and c.state == "boot" and not m.mem.read(m.addr["g_phyFuns"], 4):
            # the HAL needs the table (module docstring, 4); the install
            # leaves the library's variables as they are apart from the pointer
            if own:
                m.fresh_rom_table()
            else:
                m.install_rom_table()
        for t, data in zip(bufs, content):
            m.poke(t.addr, data)
        m.per.clear_trace()
        return m

    def original(m):
        addrs = iter(t.addr for t in bufs)
        vals = iter(args)
        full = [next(addrs) if isinstance(t, Buf) else next(vals) for t in c.argtypes]
        if c.stop:
            def on_call(target, depth):
                at = c.stop[0]
                if at < 256:        # a ROM-table entry, once the table is there
                    table = m.mem.read(m.addr["g_phyFuns"], 4)
                    at = m.mem.read(table + 4 * at, 4) if table else None
                if target == at:
                    raise Stopped()
            m.cpu.on_call = on_call
        if STALE_LOG:
            m.track_stale()
        if TIMING:
            m.track_time()
        snap = m.snapshot()
        try:
            result = m.call(c.orig, *full)
            if c.stop:
                raise RuntimeError(f"the original never called {c.stop[0]:#x}"
                                   if c.stop[0] >= 256 else f"the original never called table entry {c.stop[0]}")
        except Stopped:
            result = None
        if STALE_LOG:
            for line in m.stale_report():
                print(f"seed {seed}: stale: {line}")
        spans = m.cpu.spans + [("entry point alone", snap, m.snapshot()), ("whole call", snap, m.snapshot())]
        return Run(result, list(m.per.trace), m.mem.raw(base, end - base),
                   [m.mem.raw(t.addr, len(d)) for t, d in zip(bufs, content)], m.per.model_state(),
                   list(m.per.stamps) if TIMING else None, spans)

    hooks_ok = True
    a = prepare()
    base = a.sections[".data"][0]
    end = a.sections[".bss"][0] + a.sections[".bss"][1]
    state = bytearray(a.mem.raw(base, end - base))

    if not args and c.gen:
        args = c.gen(random.Random(seed))
    run_a = original(a)
    if self_check:
        run_b = original(prepare(perturb=perturb))
        names = ("original", "second run")
    else:
        b = prepare(ours=True)
        vals = iter(args)
        full = [None if isinstance(t, Buf) else next(vals) for t in c.argtypes]
        interpreted = isinstance(lib, xt.Image)
        own = OWN_INSTALL and not hybrid
        ours = (OursXt if interpreted else Ours)(lib, b, table_ours=TABLE_OURS if hybrid else c.init,
                                                 stop_hook=c.stop and c.stop[1], hybrid=hybrid)
        if TIMING:
            b.track_time()
        if STALE_LOG and interpreted:
            b.track_stale()
        result, out = ours.run(case, full, state, base, content)
        for addr, size, field in c.carry:
            state[addr - base:addr - base + size] = (ours.field(field) & ((1 << 8 * size) - 1)).to_bytes(size, "little")
        if STALE_LOG and interpreted:
            # only the reads our code made: the original's are listed above
            for key in [k for k in b.cpu.stale_log if not lib.contains(k[0])]:
                del b.cpu.stale_log[key]
            for line in b.stale_report():
                print(f"seed {seed}: stale (ours): {line}")
        trace_b, stamps_b = list(b.per.trace), list(b.per.stamps) if TIMING else None
        if hybrid:
            trace_b, cut = hybrid_notes(seed, ours, trace_b)
        spans_b = list(b.cpu.spans)
        if hybrid and cut and stamps_b:
            # the accesses taken out: stamps go with them, spans keep counting in what is left
            n, end = cut
            stamps_b = stamps_b[:n] + stamps_b[end:]
            at = lambda s: s[:5] + (s[5] if s[5] <= n else max(n, s[5] - (end - n)),)
            spans_b = [(label, at(s0), at(s1)) for label, s0, s1 in spans_b]
        run_b = Run(result, trace_b, state, out, b.per.model_state(), stamps_b, spans_b)
        names = ("original", "hybrid" if hybrid else "ours")
        if (c.init or own) and not hybrid:
            hooks_ok = check_hooks(seed, c, ours)
    ok = differences(seed, case, args, run_a, run_b, base, names, verbose) and hooks_ok
    if TIMING:
        xt.timing_report(seed, names, run_a, run_b, *TIMING)
    return ok, len(run_a.trace)


def hybrid_notes(seed, ours, trace):
    """Hybrid runs. The hook for the RC filter measurement can only be
    given the original's whole routine, which also applies the codes;
    our code then applies them again. That repetition is taken out of
    the trace before comparing, after checking that it is one. With
    CEDAR_HYBRID_LOG=1: what happened on the way."""
    removed, cut = 0, None
    n = ours.rc_mark
    if n is not None:
        # Ours follows the routine's return; the original's copy is the
        # same number of accesses before it. Same accesses in the same
        # order and the same values written; values read may differ (a
        # field already holds its new value). How many: the longest
        # stretch after the return that repeats the stretch before it,
        # looked for up to the next hook (what follows the set-up is
        # the TX DC calibration, a hook or ours).
        key = [(e[0], e[1], e[2] if e[0] != "R" else None) for e in trace]
        stop = next((at for name, at in ours.hook_log if at >= n and name != "cedar_hook_rc_filter_measure"),
                    len(trace))
        k = next((k for k in range(min(stop - n, n, 2000), 0, -1) if key[n - k:n] == key[n:n + k]), 0)
        if not k:
            print(f"seed {seed}: the filter set-up after the RC hook is not a repetition of the original's")
        else:
            end = n + k
            trace = trace[:n] + trace[end:]
            removed, cut = k, (n, end)
    if os.environ.get("CEDAR_HYBRID_LOG"):
        print(f"seed {seed}: hooks: " + (", ".join(f"{name}@{at}" for name, at in ours.hook_log) or "none"))
        print(f"seed {seed}: accesses of the repeated filter set-up removed: {removed}")
        print(f"seed {seed}: wrapped names called from the original's code (calling function, name): "
              + (", ".join(f"{a:#x} {w}" for a, w in sorted(ours.wrapped_calls)) or "none"))
        print(f"seed {seed}: {len(ours.orig_code_run)} functions of the original entered")
    return trace, cut


class Stopped(Exception):
    """The original reached the address a case stops at."""


def check_hooks(seed, c, ours):
    """What the hooks of our side saw. Returns True if that is what the
    case allows."""
    ok = True
    stop = c.stop and c.stop[1]
    bad = [f"{name} (after {n} accesses)" for name, n in ours.hook_log if name != stop]
    if bad:
        ok = False
        print(f"seed {seed}: hooks called that should not run: " + ", ".join(bad))
    if stop and not ours.aborted:
        ok = False
        print(f"seed {seed}: ours never called {stop}")
    if ours.orig_code_run:
        ok = False
        print(f"seed {seed}: code of the original ran on our side: " + ", ".join(sorted(ours.orig_code_run)))
    if ours.install_problem:
        ok = False
        print(f"seed {seed}: {ours.install_problem}")
    if os.environ.get("CEDAR_HOOK_LOG"):
        print(f"seed {seed}: hooks: " + ", ".join(f"{name}@{n}" for name, n in ours.hook_log))
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("case", choices=sorted(CASES) + ["all"])
    ap.add_argument("args", nargs="*", type=lambda s: int(s, 0))
    ap.add_argument("--seeds", type=int, default=20)
    ap.add_argument("--first-seed", type=int, default=1)
    ap.add_argument("-v", "--verbose", action="store_true", help="show the accesses around the first difference")
    ap.add_argument("--model", metavar="LIST",
                    help="model features instead of the case's own: comma-separated from "
                    + ", ".join(MODEL_OPTIONS) + "; '' for none")
    ap.add_argument("--model-add", metavar="LIST", default="",
                    help="model features in addition to the case's own (or to --model); 'cal' stands for "
                    f"{CAL_MODEL}, the models of the analogue side of the calibrations (machine.py)")
    ap.add_argument("--table", choices=("orig", "ours"), default="orig",
                    help="with --hybrid: whose functions the replaced ROM-table slots hold. orig (default): the "
                    "original's, as in the hybrid firmware. ours: every replaced slot src/ has a function for is "
                    "ours, as in a build without the original library; calibrations sent to the original with "
                    "--ours call ours through the table")
    ap.add_argument("--self", dest="self_check", action="store_true",
                    help="run the original on both sides (two machines); needs no implementation")
    ap.add_argument("--hybrid", action="store_true",
                    help="initialisation cases as a hybrid firmware runs them: the original's ROM table "
                    "install and table entries, its calibrations behind the hooks, the wrapper's state exchange")
    ap.add_argument("--ours", metavar="LIST", default="all",
                    help="with --hybrid: which of the calibrations run in our code, comma-separated "
                    f"from {', '.join(OURS_CALS)}; 'all' (default) or '' for none. The others go through "
                    "their hooks to the original; rxiq needs rxdc")
    ap.add_argument("--perturb", action="append", default=[], metavar="ADDR:MASK:VALUE",
                    help="with --self: force these register bits on the second machine (repeatable)")
    ap.add_argument("--stale", default="real", choices=STALE_MODES,
                    help="registers nobody set, on every machine (xtensa.py): real (default), zero (the "
                    "earlier model: they read 0), junk (seed-derived values wherever the firmware or an "
                    "imported function may have written)")
    ap.add_argument("--residue", action="append", default=[], metavar="NAME=LIST",
                    help="registers an imported function leaves changed, instead of the list in machine.py "
                    "(repeatable; see trace_orig.py)")
    ap.add_argument("--stale-log", action="store_true",
                    help="list, per seed, the reads the original made of registers that the reading "
                    "function neither wrote nor was handed")
    ap.add_argument("--xt", action="store_true",
                    help="run our code as Xtensa instructions in the interpreter, built for the ESP32 (xt.py), "
                    "instead of as host code; the default stays the host build")
    ap.add_argument("--xt-opt", default="Os", metavar="LEVEL",
                    help="with --xt: optimisation our code is compiled with, without the dash: Os (default), "
                    "Og, O2, ...")
    ap.add_argument("--xt-place", default="flash", choices=("flash", "iram"),
                    help="with --xt: where our code counts as running from on the time axis (default flash)")
    ap.add_argument("--timing", nargs="?", type=int, const=10, metavar="N",
                    help="with --xt or --self: per seed, the time each part took on both sides and the N "
                    "(default 10) largest differences in the time between consecutive identical accesses")
    ap.add_argument("--elapsed", action="append", default=[], metavar="FROM..TO",
                    help="with --xt or --self: time from one access to another on both sides, e.g. "
                    "IW:6a.2.06..IR:6a.2.05 (repeatable; patterns: xt.py)")
    ap.add_argument("--clock", metavar="LIST",
                    help="parameters of the time axis, e.g. cpi=1.5,i2c_us=20; known: "
                    + ", ".join(f"{k} ({v:g})" for k, v in CLOCK.items()) + " (machine.py)")
    ap.add_argument("--ignore", action="append", default=[], metavar="ADDR[-ADDR]",
                    help="leave these variables out of the state comparison (repeatable); for looking "
                    "past a difference that is already known, not for making a case pass")
    ap.add_argument("--temperature", type=lambda s: int(s, 0), default=Machine.temperature, metavar="N",
                    help="what the firmware's temperature sensor read answers on both sides "
                    f"(default {Machine.temperature})")
    ap.add_argument("--install", choices=("auto", "orig"), default="auto",
                    help=f"who installs the ROM table on our side in the plain arrangement: auto (default) is "
                    f"{INSTALL} of src/ when it exists, else the original's routine; orig is the original's "
                    "routine even then, followed by our slots (the arrangement before an install existed)")
    args = ap.parse_args()
    Machine.temperature = args.temperature
    set_stale(args.stale, args.residue)
    set_clock(args.clock)
    global STALE_LOG, XT_FLASH, TIMING, TABLE_OURS, MODEL_ADD, OWN_INSTALL
    STALE_LOG = args.stale_log
    MODEL_ADD = ",".join(CAL_MODEL if name == "cal" else name for name in args.model_add.split(",") if name)
    model_options(MODEL_ADD)             # unknown names end the run here
    if args.table == "ours" and not args.hybrid:
        ap.error("--table ours needs --hybrid (without it the initialisation cases have our table anyway)")
    TABLE_OURS = args.table == "ours"
    XT_FLASH = args.xt_place == "flash"
    if args.timing is not None or args.elapsed:
        if not (args.xt or args.self_check):
            ap.error("--timing and --elapsed need --xt or --self: host code has no time")
        TIMING = (args.timing or 0, [xt.parse_elapsed(e) for e in args.elapsed])
    if args.xt and args.self_check:
        ap.error("--xt and --self exclude each other")
    for item in args.ignore:
        lo, _, hi = item.partition("-")
        EXTRA_IGNORE.append((int(lo, 0), int(hi or lo, 0)))
    if args.perturb and not args.self_check:
        ap.error("--perturb needs --self")
    perturb = [tuple(int(x, 0) for x in p.split(":")) for p in args.perturb]
    ours_cals = list(OURS_CALS) if args.ours == "all" else [n for n in args.ours.split(",") if n]
    if set(ours_cals) - set(OURS_CALS):
        ap.error(f"--ours: unknown name; known: {', '.join(OURS_CALS)}")
    if args.ours != "all" and not args.hybrid:
        ap.error("--ours needs --hybrid (without it a hook has nothing behind it)")
    if "rxiq" in ours_cals and "rxdc" not in ours_cals:
        ap.error("--ours: rxiq needs rxdc: the RX IQ calibration runs inside the RX DC driver, and the "
                 "original's driver calls its own")
    defines = [macro for name, macro in OURS_CALS.items() if name not in ours_cals]
    if args.hybrid:
        if args.self_check:
            ap.error("--hybrid and --self exclude each other")
        # the calibrating cases get an implementation (ours plus the
        # original behind the hooks), and nothing stops at a hook
        for name, c in list(CASES.items()):
            CASES[name] = c._replace(stop=None, ours=c.ours if c.init and c.ours in HYBRID_WRAPPER else None)

    lib = None if args.self_check else xt.build(SRC, defines, "-" + args.xt_opt.lstrip("-")) if args.xt else build(defines)
    if lib is None:
        have = lambda name: True
    elif args.xt:
        have = lambda name: name in lib.syms
    else:
        host = ct.CDLL(lib)
        have = lambda name: hasattr(host, name)
    if args.case == "all":
        cases = [c for c in sorted(CASES) if (args.self_check or CASES[c].ours) and c not in NOT_IN_ALL]
        missing = [c for c in cases if not have(CASES[c].ours)]
        if missing:
            print("not in src/ yet, left out: " + ", ".join(f"{c} ({CASES[c].ours})" for c in missing))
        cases = [c for c in cases if c not in missing]
    else:
        cases = [args.case]
        if not args.self_check and not CASES[args.case].ours:
            sys.exit(f"{args.case}: no implementation to compare yet; --self runs the original against itself")
        if not have(CASES[args.case].ours):
            sys.exit(f"{args.case}: src/ has no {CASES[args.case].ours} yet; --self runs the original against itself")
    if not (args.self_check or args.hybrid):
        slots = sorted(k for k, row in OURS_IN_TABLE.items() if have(row[0]))
        rest = sorted(REPLACED - set(slots))
        OWN_INSTALL = args.install == "auto" and have(INSTALL)
        if OWN_INSTALL:
            print(f"table: {INSTALL} of src/ installs the table on our side of every case; the original's install "
                  "routine is not run there, and any code of the original entered during a compared call fails the case")
        else:
            print(f"table: {'--install orig' if have(INSTALL) else 'src/ has no ' + INSTALL}: the original's install "
                  f"routine prepares our side; {len(slots)} of the 47 replaced slots are then pointed at src/"
                  + (f" (not {', '.join(map(str, rest))}: no function)" if rest else "")
                  + " in the initialisation cases")
    failed = 0
    for case in cases:
        passed = 0
        for seed in range(args.first_seed, args.first_seed + args.seeds):
            try:
                ok, n = one_seed(lib, case, args.args, seed, args.verbose, args.model, args.self_check, perturb,
                                 args.hybrid)
            except Exception as e:  # interpreter limits, unsupported paths
                print(f"seed {seed}: not run: {type(e).__name__}: {e}")
                continue
            passed += ok
        print(f"{case} {args.args or ''}: {passed} of {args.seeds} seeds identical")
        if passed == args.seeds and passed and not (args.hybrid or args.self_check) \
                and case in CALIBRATING + ("init_badsum",):
            # check_hooks() has held for every seed
            print(f"{case}: calibrated to the end with no hook reached and no code of the original entered "
                  "on our side (our code and the ROM only" + (", the table installed by ours)" if OWN_INSTALL else ")"))
        failed += passed != args.seeds
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
