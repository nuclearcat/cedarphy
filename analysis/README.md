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
- Espressif GNU toolchain (binutils and gdb) on `PATH` or under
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
     of the ROM (no instruction decoder; windowed calls are modelled
     with a stack of register frames; the few single-precision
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
     driven by the same model with the same seed and state.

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
     `src/` from what the trace shows.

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
