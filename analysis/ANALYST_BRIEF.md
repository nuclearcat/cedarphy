# Brief for an analysis session

This is the standing brief for whoever (person or agent session) turns
a part of the original library into a specification. Read README.md
(clean-room rules) and analysis/README.md first, then spec/glossary.md,
spec/interface.md, spec/state.md, spec/channel_change.md and
spec/tx_power.md to learn the conventions: procedures as numbered
steps, short provisional labels for registers, state described by
address in the reference ELF, and "Meaning (not normative)" notes with
**Known** / **Likely** / **Guess** labels kept apart from the steps.

## The job

Write a specification precise enough that an implementer who never sees
the original can write code producing exactly the same sequence of
hardware accesses. `analysis/emu/compare.py` will run that
implementation beside the original and compare every register read,
register write, I2C access and delay, in order, plus the final state.

Earlier rounds failed on omissions of exactly this kind, so be exact
about:

- how many times a register is read: one read-modify-write per field
  update, unless the code really merges them;
- the order of reads in a loop or wait, and what ends it;
- whether a read goes through `esp_dport_access_reg_read` or is a plain
  load;
- masks, shifts, signedness and width of every intermediate value
  (8/16/32-bit truncation, sign extension);
- which arguments are used at all; return values;
- every state variable read or written;
- every branch, including the ones that look unimportant.

Reproduce oddities as observed and say that they are oddities.

## Sources

- `build/ref/esp32/libphy.dis` (disassembly of the reference ELF; the
  authority), `symbols.txt`, `dwarf.json`, `phy_decls.h`;
- `build/ghidra/decomp/<function>.c` (decompiler output: it sometimes
  drops loops or merges copies);
- the ROM ELF under `~/.espressif/tools/esp-rom-elfs/` for ROM
  functions that are called;
- ESP-IDF open sources (`.c`/`.h`) and CedarMAC open sources, to see how
  each function is called and with what arguments.

Check your reading by running the original in the emulator:

    python3 analysis/emu/trace_orig.py [--seed N] [--random-state] \
        [--poke ADDR:HEXBYTES] [--or32 ADDR:VALUE] FUNCTION [ARG...]

It prints the access trace (R/W register, IR/IW internal I2C as
block.host.register, D delay). Use several seeds and argument values,
and make sure every line of each trace is explained by your steps.

## Names

The original's internal names (private functions, variables, structure
members, source file names, as seen in the disassembly, debug info or
decompiler output) must not appear in what you write. Identify
functions by address range in the reference ELF ("Observed at
0x...-0x...") and state by address.

Allowed: the exported link names in `spec/interface.md`, names in
ESP-IDF or CedarMAC open sources and public headers, ROM linker-script
names, ROM-table entries by number as in `spec/rom_table.md`, and
labels the existing specs already use.

Do not paste disassembly or decompiler output, and do not transcribe
them line by line as pseudo-code. Describe behaviour in prose steps and
tables.

## State

List every variable the functions read or write in a "State" section of
your own file: address in the reference ELF, type, size, meaning,
initial value if not zero, and whether the symbol is global or
file-local in the original (in `symbols.txt` the type letter is upper
case for global, lower case for local; a file-local one needs special
handling when linking a hybrid build). Reuse the meaning names of
`spec/state.md` for variables already listed there.

## Meaning

After each procedure add a "Meaning (not normative)" note: what it is
for, what the registers and constants mean, units. Label each
statement **Known**, **Likely** or **Guess**. Guesses are welcome when
labelled.

## Boundaries

- Write only the file you were asked for under `spec/`. Do not edit
  other files, and do not commit: the coordinator does.
- Do not use the web.
- Do not touch the boards: no serial port access, no esptool.

## Report

The entry points covered, with signatures; open points; how each
procedure was checked against emulator traces (commands, what matched);
the state variables that are file-local in the original.
