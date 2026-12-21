# Analysis method

How the original library is examined, written so that anyone can repeat
it. Only the scripts and this description are in the repository. What the
scripts produce (disassembly, symbol lists, declarations recovered from
debug info) is other people's work in another form, so it is written to
`build/`, which git ignores, and is never committed.

## Inputs

- ESP-IDF v6.1.1 checked out next to this repository (`../esp-idf`) or
  pointed to by `IDF_PATH`. The library is
  `components/esp_phy/lib/<target>/libphy.a`; ROM symbol addresses come
  from `components/esp_rom/<target>/ld/*.ld`.
- Espressif GNU toolchain (binutils and gdb; the compiler too for
  `compare.py --xt`) on `PATH` or under
  `~/.espressif/tools`, as installed by ESP-IDF's `install.sh`.
- Python 3, standard library only.

The exact library the notes in this repository refer to is pinned by
SHA-256 in `ref/<target>/libphy.a.sha256`. `extract.py` refuses to run
on a different file unless told to re-pin with `--pin`.

## Steps

Run from the repository root. Each step reads the previous step's output.

1. `analysis/extract.py esp32`
   - checks the hash;
   - unpacks the archive members with `ar x`;
   - lists symbols the archive leaves undefined and splits them into
     those the ROM linker scripts define and those the rest of the
     firmware must supply;
   - links all members into one ELF at ESP32-like addresses (IRAM
     sections at 0x4008xxxx, flash text at 0x400dxxxx, data at
     0x3ffbxxxx), giving ROM symbols their real addresses and other
     externals placeholder addresses. Linking applies relocations, so
     literal loads and calls show their targets;
   - writes `libphy.elf`, `libphy.dis` (`objdump -d`),
     `symbols.txt` (`nm -S -n`), `externals.txt`.

2. `analysis/dwarf_dump.py esp32`
   - reads the debug info of the linked ELF via
     `readelf --debug-dump=info` (the esp32 library is the only one
     shipped with debug info);
   - writes `phy_decls.h` (types, structure layouts with offsets, global
     variables, function prototypes with parameter names) and
     `dwarf.json` (the same plus local variable names).

3. `analysis/inventory.py esp32`
   - walks the disassembly once per function with a small register
     tracker: literal loads, constants, moves, and loads through the ROM
     function-table pointer;
   - finds where the library obtains the ROM function table and which
     entries it overwrites with its own functions;
   - resolves direct calls, calls through literals, and calls through
     ROM-table slots (slot names come from the table's struct in the
     debug info);
   - records constants passed to the internal-I2C accessors (block,
     host, register), and literals that fall in the peripheral address
     ranges 0x3ff00000-0x3ff7ffff and 0x60000000-0x6003ffff;
   - writes `inventory.json` and a readable `inventory.txt` with
     callers and callees per function.

4. `analysis/consumers.py <build dir>`
   - takes an ESP-IDF build directory of a firmware that links the
     library, reads its map file and archives, and lists the library
     symbols that other linked objects import. That list is the
     interface a replacement must export for that firmware.

5. `analysis/closure.py <entry points...>`
   - follows calls from the given entry points through the inventory,
     including ROM-table entries the library replaces, and reports how
     many functions and bytes are reachable, which table entries, I2C
     blocks and outside functions are involved.

6. `analysis/ghidra.sh import`, then `analysis/ghidra.sh decomp [name...]`
   (optional)
   - imports the reference ELF into a Ghidra project under
     `build/ghidra/` (Xtensa, with the debug info) and writes
     decompiled C per function to `build/ghidra/decomp/`;
   - literal-pool references in the output are replaced by their values;
   - used as a second reading next to the disassembly. Tested with
     Ghidra 12.2, which needs JDK 25; set `GHIDRA_HOME` and, in Ghidra's
     `support/launch.properties`, `JAVA_HOME_OVERRIDE` if the system
     Java is older.

7. `analysis/emu/trace_orig.py [--seed N] [--random-state] FUNCTION [ARG...]`
   - runs a function of the original library on the host and prints
     every peripheral access it makes: register reads and writes,
     internal-I2C reads and writes, delays;
   - `analysis/emu/xtensa.py` is a small Xtensa interpreter that
     executes the objdump text of the reference ELF and of the PHY part
     of the ROM (no instruction decoder; windowed calls move a window over a ring of 64
     registers; a zero-overhead loop goes back only when execution
     falls into its end, not when a taken branch or jump lands there,
     which is how compiled code leaves such a loop early; the few
     single-precision
     floating-point instructions the code uses are implemented);
   - `analysis/emu/machine.py` supplies the surroundings: stubs for the
     functions the library imports, the ROM's soft-float helpers, the
     internal-I2C accessors, and a register model. A register reads
     back what was written, or a seed-derived value if never written,
     so different seeds exercise different masks and branches. The
     frequency memory and the retune "done" bit are modelled just far
     enough for the code to proceed;
   - `--random-state` fills the library's variables with seed-derived
     bytes; `--poke` and `--or32` set specific values;
   - the trace is the reference a reimplementation is compared against,
     driven by the same model with the same seed and state;
   - `--model LIST` turns on model features that are off by default
     (why each is needed: `spec/init_overview.md` section 7; `volatile`
     is for the calibrations of `spec/cal_synth_rc.md`):
     `forced` (six busy/done bits read the way unbounded waits need
     them), `fold` (an address 0x6000xxxx is stored and traced as
     0x3ff4xxxx, so both bus views are one register; the microsecond
     counter stays at 0x60033c00), `i2c` (the internal I2C master
     command words are modelled and the four ROM accessors are not
     hooked, so the library's own low-level I2C routines run and I2C
     traffic appears as R/W of 0x3ff4e000 + 4 * host), `burst` (the
     accessors stay hooked, but write commands stored straight into a
     command word reach the modelled I2C registers), `zero`
     (never-written registers read 0 instead of seed values),
     `volatile` (the synthesiser's capacitor code, second result and
     "search finished" bit and the RC measurement result, I2C 0x62/1
     registers 5, 6, 7 and 0x6a/2 register 5, read differently every
     time, so that codes differ per frequency and waits end after
     different numbers of rounds);
   - four more options model the analogue side of the TX and RX
     calibrations (`machine.py`, class `Peripherals`, "Calibration
     models"). Without them a comparator, the detector, the estimator
     and the bus read-back answer with seed-derived constants, so
     every search of a calibration walks one fixed path and the IQ
     corrections all come out 0. They are deterministic per seed and
     the same on every machine: `dcc` (the two TX DC comparator bits
     say whether the forced DC word is above a hidden flip point, one
     per bus, word index and baseband gain, some outside 0..511),
     `det` (the detector samples follow the tone attenuation, the TX
     capacitor codes, a saturation level and noise, give a supply
     reading when that is selected, and with the test signals of the
     TX IQ measurement follow the two correction fields against a
     hidden gain and phase error), `pbus` (the parallel bus
     read-back registers show the forced words), `est` (the
     estimator's three results and four correlation words read
     differently every time, from mixtures around the thresholds of
     the RX calibrations) or `estloop` (the estimator closed-loop:
     the means follow the forced RX DC words against hidden true
     values, the correlation words follow the RX correction fields).
     They make searches converge on the hidden values, run into the
     ends of their ranges or fail, by seed; they are not a radio, and
     say nothing about convergence on a board;
   - the initialisation entry points take buffers: `@init` is ESP-IDF's
     default init data, read from `components/esp_phy/esp32/phy_init_data.c`
     of the checkout at run time; `@cal` is a calibration structure,
     zeroed or loaded with `--cal-in`; `--cal-out` saves it after the
     run (relative names are under `build/emu/`); `partial`, `none`,
     `full` stand for the mode numbers; `--then 'FUNCTION ARG...'`
     makes further calls on the same machine:

         analysis/emu/trace_orig.py --model forced,fold,i2c --no-trace \
             --cal-out full.bin register_chipv7_phy @init @cal full
         analysis/emu/trace_orig.py --model forced,fold,i2c --no-trace \
             --cal-in full.bin --then phy_wakeup_init --then phy_close_rf \
             --then 'register_chipv7_phy @init @cal none' \
             register_chipv7_phy @init @cal none

   - registers that are read without having been set: the
     interpreter keeps a ring of 64 physical registers and moves a
     window over it at every call and return, as the chip does, so a
     routine that reads a register nobody handed it gets what earlier
     code left there (`xtensa.py`, "Register windows", says what is
     reproduced and what is not: spills by value only, no interrupts).
     What the imported functions, which run in Python, leave behind is
     declared per function in `machine.py` (`HOOK_RESIDUE`, each with
     its source); `--residue NAME=LIST` replaces a list. `--stale
     zero` is the earlier model (such registers read 0), `--stale
     junk` fills everything the firmware or an imported function may
     have written with seed-derived values, to show whether a result
     depends on it. `--stale-log` lists the reads that happened, with
     the address range of the routine that left the value;
   - `--stale-mem-log` is the same question for memory: it lists the
     loads from a stack slot that the running call has not written
     (the value is what an earlier, finished call left there; the
     report names the routine that left it) and the loads from static
     memory (the library's variables and the ROM's data area) that
     nothing wrote in this run, as address runs per reading function
     (those read the initial contents: zero, or the initial value
     from the ELF). `--stale-mem junk:N` fills every newly opened
     stack frame with values derived from N before the function runs;
     `--digest` prints hashes of the trace, the variables, the ROM
     variables and the calibration structure on standard error, so
     that two such runs (or `real` and `junk`) can be compared in
     one line: equal hashes mean nothing observable depends on stack
     contents nobody wrote. Limits: a frame is aged when a call opens
     it, so a slot written and then read through a pointer after the
     owner returned is not seen; memory written by imported functions
     counts as written;
   - `compare.py --temperature N` sets what the firmware's
     temperature sensor read answers on both sides (default 128, the
     only value of an import that comes from hardware);
   - `--time` appends to every access the estimated time since the
     first call began, in microseconds (the time axis of step 8,
     `--xt`; `--clock` sets its parameters);
   - `--origin` appends to every access the address range of the
     function it was made from (for an access made through a hooked
     import, the function that called it); `--origin-summary` counts
     accesses per range; `--no-trace` prints only the summary lines.

8. `analysis/emu/compare.py [--seeds N] CASE [ARG...]`
   - builds `src/` for the host as a shared library whose hardware
     layer calls back into the same register model;
   - for each seed: fills the original's variables with seed-derived
     bytes (brought inside the value ranges of `spec/state.md`), runs
     the original entry point in the interpreter, runs ours from the
     same state through the hybrid import and export, and requires the
     two access traces and the two final states to be identical;
   - `-v` shows the accesses around the first difference. A difference
     is resolved by the analyst correcting the spec, never by editing
     `src/` from what the trace shows;
   - `--model LIST` as in step 7, replacing what the case asks for
     (the run-time cases ask for nothing); `--model-add LIST` adds
     to it instead, and `cal` there stands for
     `dcc,det,pbus,estloop`, the calibration models:

         analysis/emu/compare.py --model-add cal --seeds 8 all
         analysis/emu/compare.py --hybrid --model-add cal --seeds 8 all
   - cases can pass buffers and compare them after the run, together
     with what the model holds (registers, frequency memory, gain
     memory, I2C registers). The initialisation cases are defined
     this way: `init_none` and its variants, `init_again`,
     `init_badsum`, `wakeup`, `wakeup_closed`, `wakeup_foff` and
     `close_rf` compare the implementation; `most_tpw_low`,
     `set_channel_low`, `set_channel_miss`, `most_tpw_miss` reach the
     analogue gain selection with a PA code outside its table
     (`spec/tx_power.md` 9.1), and `tracking_miss` does so on the
     path where the original's value is not determined (it is left
     out of `all`); `init_full`,
     `init_partial`, the `init_full_*` variants and `init_badsum`
     calibrate to the end; `rx_gain_rerun`, `rx_gain_rerun_all`,
     `rx_gain_level` and `phy_bt_power_track` are the three exported
     functions of `spec/cal_bt_tx.md` 3.
   - the plain arrangement (no `--hybrid`) of an initialisation
     case is the emulator's equivalent of a build without the
     original library, apart from the ROM. Every calibration runs in
     `src/`; every replaced ROM-table slot `src/` has a function for
     holds it (41 of 47 at this writing, `OURS_IN_TABLE` in `compare.py`), so ROM
     code that calls a replaced entry reaches ours: the ROM's TX DC
     driver (entry 69) our search (70), the ROM's RX IQ measurement
     (entry 89) our estimator entries (81, 82). The harness defines
     the hooks of `src/cedar_hooks.h`, and a case fails if one is
     reached or if any code of the original is entered on our side,
     the six slots that stay the original's (18, 20, 23, 31, 32, 100:
     `src/` has no function for them) included. For the calibrating
     cases the run says so in a line of its own:

         analysis/emu/compare.py --seeds 8 init_full
         init_full : 8 of 8 seeds identical
         init_full: calibrated to the end with no hook reached and no code of the original entered on our side (our code and the ROM only)

     Still the original's, outside the compared call: the table
     install that prepares the second machine.
   - the table install. While `src/` has no `cedar_rom_table_install`
     (`spec/standalone.md` 2.5), our side is prepared by the
     original's install routine as just described. Once it exists the
     harness uses it in the plain arrangement of every case, run-time
     cases included: our machine starts from the ROM's own table,
     our install must write exactly the 47 replaced slots, and any
     code of the original entered during a compared call fails the
     case. The first line of every run ("table: ...") says which of
     the two is in force. `--install orig` forces the earlier
     arrangement; `CEDAR_INSTALL_LEAK=N` puts the original's routine
     back into slot N as a negative control; `CEDAR_TABLE_LOG=1`
     prints what was installed. `all` leaves out, and lists, the
     cases whose function `src/` does not have yet (the six table
     entries and seven link names of `spec/standalone.md`).
   - `--hybrid` runs our side of an initialisation case as a hybrid
     firmware does (`spec/hybrid_link.md`): the calibrations behind
     hooks run in the original on the second machine, so the
     calibrating cases can be compared to the end. `--ours LIST`
     chooses which of the calibrations (`synth`, `rc`, `compare`,
     `export`, `txcap`, `supply`, `txpower`, `txdc`, `txiq`,
     `bttxdc`, `bttxiq`, `bttxpower`, `rxdc`, `rxiq`) run in our
     code, the others going to the original
     through their hooks; the default is all of them, `''` none.
     `rxdc` without `rxiq` is our RX DC driver around the original's
     RX IQ calibration; `rxiq` without `rxdc` does not exist, because
     the original's driver calls its own:

         analysis/emu/compare.py --hybrid --seeds 8 all
         analysis/emu/compare.py --hybrid --ours rc --seeds 8 init_full
         analysis/emu/compare.py --hybrid --ours txiq --model-add cal init_full
         analysis/emu/compare.py --hybrid --ours rxdc --model-add cal init_full
         analysis/emu/compare.py --hybrid --model forced,fold,i2c,volatile init_full

     In a hybrid run the table is the original's, so our Wi-Fi TX DC
     calibration is the ROM's entry 69 around the original's search
     in slot 70, and the ROM's RX IQ measurement runs the original's
     estimator entries. `--table ours` puts our table under a hybrid
     run: every replaced table slot `src/` has a function for is ours
     (`CEDAR_TABLE_LOG=1` lists them and the six that stay), and
     calibrations sent to the original with `--ours` call our
     entries through the table. With every calibration ours no hook
     is reached, and the run differs from the plain arrangement only
     by the wrapper's state exchange:

         analysis/emu/compare.py --hybrid --table ours --model-add cal --seeds 8 all
   - `--self` runs
     the original on both sides, on two machines, which checks the
     harness; `--perturb ADDR:MASK:VALUE` forces register bits on the
     second machine only and must produce a difference:

         analysis/emu/compare.py --self --seeds 3 init_full
         analysis/emu/compare.py --self --seeds 1 \
             --perturb 0x3ff4e04c:0xc0000000:0xc0000000 init_full

     The cases, how our side of them is put together (which ROM-table
     entries are ours, how hooks are handled) and the stop at the first
     calibration are described at the top of `compare.py`.
   - `--xt` runs our side as the original runs, as Xtensa
     instructions in the interpreter, instead of as host code. It is an
     additional mode; the host build stays the default. `emu/xt.py`
     compiles `src/` with the Xtensa toolchain of ESP-IDF
     (`xtensa-esp32-elf-gcc`, windowed ABI, `-Os -mlongcalls` and the
     other code generation flags ESP-IDF gives a component;
     `--xt-opt Og` is what ESP-IDF's debug configuration uses)
     together with `emu/xt_hal.c`, a hardware layer for the emulator
     that maps every `cedar_hal_` function as the target's does:
     direct register accesses, the firmware functions the original
     imports too, and calls through the ROM table. The link puts our
     code at 0x4020xxxx, its data at 0x3ffd8xxx and its constants at
     0x3f50xxxx, away from the reference image; imports get the
     addresses they have in the reference image or in the ROM linker
     scripts, the hooks of `src/cedar_hooks.h` get placeholder
     addresses. `build/xt/<how it was built>/` keeps `cedar.elf`,
     `cedar.dis` and `link.ld` of the last build (our own code, but
     build output all the same). Both images are in one machine, so
     our entry points run against the same register model, call the
     ROM as code, and in the hybrid arrangements call the original's
     routines as code (a hook is a Python function that calls our
     exports, the original's routine and our import on that machine).
     What differs from the host mode, besides who executes: the state
     structure and the map are in the machine's memory and the map
     points at the original's variables there; the compiler's
     soft-float helpers, `memcpy` and `memset` are the Python
     functions the original's side uses; `--stale-log` also lists
     the reads our compiled code makes of registers nobody set
     ("stale (ours)"). All cases must give the same verdict in both
     modes; a case that passes in one and fails in the other points at
     something compiler- or ABI-dependent in `src/` or at the host
     glue:

         analysis/emu/compare.py --xt --seeds 8 all
         analysis/emu/compare.py --xt --hybrid --seeds 8 all
         analysis/emu/compare.py --xt --hybrid --ours rc init_full

   - the time axis. Every machine keeps an estimated time
     (`machine.py`, `CLOCK` and `Machine.now()`): instructions executed
     times `cpi` cycles at `mhz` MHz, with the factor `flash` for
     instructions that run from flash and, optionally, `miss_us` for
     every 32-byte line of flash code executed for the first time in
     the compared call (a cold cache); programmed delays in full;
     `i2c_us` per internal I2C transaction; and an instruction
     estimate for each function that runs in Python (`HOOK_COST`).
     Where code runs from: the original's by the section its
     functions are in (the reference link keeps the library's RAM
     sections apart from the rest, which a firmware puts in flash),
     the ROM as RAM, ours by `--xt-place flash|iram` (default flash,
     which is where the hybrid firmware has all of it).
     `--clock cpi=2,i2c_us=5,...` replaces parameters. The defaults
     (160 MHz, 1.5 cycles per instruction, no flash penalty, no time
     for an I2C transaction) are nominal, not fitted: the model counts
     what the code does, it does not know the pipeline, the cache or
     how long the I2C master takes, and waits that poll a busy bit end
     at once in the model. Use it to compare the two sides and to see
     where they differ, not for absolute times.
     `--timing [N]` (with `--xt` or `--self`) records a time stamp
     with every traced access on both sides and prints, per seed: the
     time and instruction count of each part of the call (the
     calibrations of ours by function, those behind hooks by hook, the
     state exchange of the hooks), measured on both sides between the
     same accesses, and of the whole call; then the N largest
     differences between the two sides in the time from one access to
     the next. `--elapsed FROM..TO` prints the time between two
     accesses on both sides. An access is named
     `KIND:WHERE[:VALUE[/MASK]][#N]`: `R` or `W` and a register
     address, `IR` or `IW` and block.host.register of the internal
     I2C (it also matches the access made through a master's command
     word, which is what the `i2c` model option traces), `D` for
     a delay; `#N` is the N-th match. The RC measurement from its
     first write, and from its start pulse, to the read of the result
     (`spec/cal_synth_rc.md` 4.1):

         analysis/emu/compare.py --xt --hybrid --seeds 1 --timing \
             --elapsed IW:6a.2.06..IR:6a.2.05 \
             --elapsed 'IW:6a.2.04:8/8..IR:6a.2.05' init_full
         analysis/emu/compare.py --xt --xt-opt Og --timing 5 wakeup

     Limits: no interrupts, no second core, no bus or cache timing
     beyond the two parameters; the functions that run in Python cost
     a fixed estimate; a hybrid run of the firmware also passes
     through the wrappers of `target/esp32`, of which the harness
     plays the state exchange (reset, import, export: the "whole call"
     row) but not the critical section and the counters.

   - `analysis/emu/direct.py [--seeds A..B] [--calls N] [--only NAME,..]`
     compares single routines instead of entry points: the RX
     calibration routines of `spec/cal_rx.md` (table entries 81 to
     84, the quietest estimate, the retune, one RX DC step, the
     ordering, the sweep, the driver, the RX IQ calibration) and the
     Bluetooth TX power calibration of `spec/cal_bt_tx.md`, the
     original at its address against ours as Xtensa code, on two
     machines that have both been initialised by the original.
     Before every call both get the same random state (DC tables,
     flags, PA codes, bus words, buffers), so a routine is entered
     with values an initialisation never gives it; the register
     model goes by seed. `--att72` shows the attenuations of
     `spec/cal_rx.md` 4.7 with the level probe held "too strong".
     `CEDAR_SRC` selects another source tree here and in
     `compare.py`, which is how mutation checks are made: a scratch
     copy of `src/` with one line changed must differ.

   - FUNCTION of `trace_orig.py` (step 7) may be the start address
     of a routine in the reference ELF (`0x400d0450`) for routines
     without a link name.

9. `analysis/uninit.py [--rom] [--all]`
   - walks every function of the reference disassembly (or of the PHY
     part of the ROM) and reports registers that are read on some path
     before anything set them: a8..a15, argument registers beyond the
     arguments the debug info declares, registers of a finished call
     other than its result, and calls that hand on an argument register
     the caller never set. It names the specifications that cite each
     function. A report can be a path the values make impossible;
     `--stale-log` of steps 7 and 8 shows the reads that really
     happen.

10. `analysis/trial_link.py <build dir> [--without LIB] [--map]`
   - repeats the final link of an ESP-IDF build directory (the
     command is taken from its `build.ninja`) with `libphy.a` left
     out and unresolved symbols allowed, and lists what stays
     undefined with the object that refers to it: what that firmware
     needs from the PHY library after section garbage collection
     (`spec/standalone.md` 1). Output goes to `build/trial_link/`.

11. `analysis/placement.py [--names]`
   - reads the section headers and symbols of the archive members
     and lists, per kind of input section (`.iram1`, `.phyiram`,
     `.text`, `.rodata`, `.data`, `.bss`, common), the functions and
     variables in it by address in the reference ELF: which code the
     original keeps in RAM (`spec/standalone.md` 4). `--names` adds
     the symbol names, for reading only.

12. `analysis/rom_callers.py [--rev N] [--entries LIST] [--by-caller]`
   - disassembles the ROM ELF of ESP-IDF, follows every load of the
     ROM's table pointer to the indirect calls made through it, and
     lists per table entry the ROM functions that call it (or per ROM
     function the entries it calls). Three call sites keep the
     pointer where the tracker loses it and are listed in
     `spec/standalone.md` 2.4.

13. `analysis/iram_check.py ELF --roots NAMES [--placed] [--skip NAMES]`
   - in a linked firmware, follows the calls of RAM-resident code
     from the named functions and prints every place that leaves
     RAM: a call or pointer to flash code, a literal into flash
     data. For checking that our code is placed as the original's
     (`spec/standalone.md` 4.4); on a firmware with the original it
     shows where the original itself leaves RAM.

Interactive inspection uses the same ELF: `xtensa-esp32-elf-gdb
build/ref/esp32/libphy.elf` with `info functions`, `ptype /o struct
...`, `info scope <function>`, `disassemble /s`.

## Known limits of the scripts

- The register tracker is linear, not flow-sensitive. A value set on one
  branch and used after a join can be missed or misattributed; calls it
  cannot resolve are counted per function as "unresolved indirect calls".
- I2C arguments are reported only when they are compile-time constants.
- Addresses in the linked ELF are for reading only. They are not the
  addresses the code has in a real firmware image.

## From analysis to specification

Findings leave this side only as specifications under `spec/`, following
the clean-room rules in the top-level README. A spec statement cites
where it was observed as an address range in the reference ELF built
from the pinned library (or the exported symbol, when it has one), so a
reader can run the steps above and check it. Internal names from the
original are not copied into specs.
