# Hand-off note (2026-12-20)

Work in the middle of milestone M4, saved so that it can be continued
on another machine. This file lives only on the `wip` branch; delete
it when the branch is merged.

## Where things are

- `main` on GitHub (`a478d05`): M1 to M3 verified on hardware, M4 part 1
  (synthesiser calibration, RC measurement, compare and export)
  identical to the original in the emulator, both M4 specs written so
  far, the on-chip TX power ceiling check that shows the off-table
  defect. See `ROADMAP.md` for all results.
- `wip` (this branch) adds, on top of `main`:
  1. M4 part 2 as delivered by the implementer: TX capacitor tuning,
     supply and temperature reference, TX power calibration, and the
     fix for the off-table reference (`src/cedar_cal_tone.c`,
     `cedar_cal_txcap.c`, `cedar_cal_supply.c`, `cedar_cal_txpower.c`,
     changes in `cedar_txpower.c`). Host tests pass
     (`make -C tests check`). **Not compared against the original in
     the emulator, not run on a board.** The default hybrid build runs
     these calibrations, so do not treat a board flashed from this
     branch as calibrated like the original.
  2. One commit "WIP" with the emulator changes of a session that was
     still running when this was saved: the Xtensa interpreter is being
     changed to keep stale register contents across calls the way the
     hardware does (`analysis/emu/xtensa.py`, `machine.py`,
     `compare.py`, `trace_orig.py`). It compiles; it may be
     incomplete, and the existing comparisons have not been re-run
     with it. If in doubt, drop that commit and redo the task from the
     description below.

## Next steps, in order

1. Finish the emulator task: real register-window behaviour, so that a
   register read before it is written holds what an earlier callee
   left, not zero. Re-run `python3 analysis/emu/compare.py all` and the
   `--hybrid` arrangements. Expected until step 3: the TX power limit
   cases differ for PA codes off the table. Search the original for
   other read-before-write register uses on specified paths.
2. Correct `spec/tx_power.md` section 9 ("use 0" is wrong; the rule
   per call path is in `spec/cal_tx_power.md`), and apply the small
   corrections `spec/cal_tx_power.md` lists under "Errors found in
   existing specs" to the files it names.
3. Compare M4 part 2 in the emulator: `compare.py --hybrid --ours ...`
   needs the three new switches (`CEDAR_USE_HOOK_TX_CAP`,
   `_SUPPLY_REF`, `_TX_POWER`), glue for the new HAL functions
   (ROM entries 17, 19, 52, 77, 94 and the temperature sensor read),
   and the shim needs the new map field `tone_atten_start`
   (0x3ffb002e). Classify differences as spec error, implementation
   deviation or harness artefact, as before.
4. On a board: `tests/idf_app` should then show 0 A/B differences in
   the power ceiling sweep (it shows 14 on `main`). Then boot with our
   TX calibrations and compare the calibration data with the
   original's on the same board.
5. Remaining M4 units, each as spec, implementation, emulator
   comparison, board run: TX DC and TX IQ (unit 7), RX DC and the
   baseband estimator (unit 12), RX IQ (unit 13), Bluetooth TX
   (unit 10). Then the standalone build without `libphy.a`.

Open side items: two exported functions outside the init path that no
spec covers (`spec/init_overview.md` section 10); the possible
first-record strobe hazard (`spec/cal_synth_rc.md` open points);
narrowband experiments B, D, F (`spec/narrowband.md`); the librtc
plan (`TODO_LIBRTC.md`).

## Setting up another machine

- Clone, `git checkout wip`.
- ESP-IDF v6.1.1 at `../esp-idf` (the build checks the hash of its
  `libphy.a` against `ref/esp32/libphy.a.sha256`); CedarMAC at
  `../esp32-wifi-test` if the CedarMAC runs are wanted
  (`-DCEDARMAC_DIR=`).
- `build/` is not in git and holds everything derived from the
  original library (extracted objects, disassembly, symbols, Ghidra
  output, emulator inputs). Regenerate it with the steps of
  `analysis/README.md`; the emulator needs steps 1 to 3 at least.
  Ghidra is only needed for writing new specs.
- Boards used so far: two M5StickC (ESP32-PICO-D4), flashed at
  1500000 baud through `tests/idf_radio/run.sh`. Their state when
  this was written: one holds the `tests/idf_app` A/B check, the other
  a fixed-channel open access point from `tests/idf_radio`.

## Working rules that are not obvious from the code

- Clean room (`README.md`): whoever writes `src/`, `target/` and
  `tests/` works from `spec/` only and never reads `analysis/`,
  `build/`, `idf/` or any binary. Differences found by comparison are
  fixed in the spec first, then passed on in spec terms; `src/` is not
  edited from traces. The shim in `idf/cedarphy/` is the one place
  that may name the original's symbols.
- `analysis/ANALYST_BRIEF.md` is the standing brief for spec writing.
- Commits: small, no trailers.
