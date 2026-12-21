#!/usr/bin/env python3
"""Run an exported function of the original library on the host model
and print the trace of peripheral accesses.

  analysis/emu/trace_orig.py [--seed N] [--random-state] FUNCTION [ARG...]

FUNCTION is an exported link name, a ROM name, or the start address of
a routine in the reference ELF (0x...), for routines that are reached
only through the ROM table.

R/W: register read/write (address, value). IR/IW: internal I2C
(block.host.register, value). D: delay in microseconds.

An ARG is a number or, for the initialisation entry points, a buffer:
  @init   pointer to ESP-IDF's default init data (read from the ESP-IDF
          checkout; --max-tx-power sets CONFIG_ESP_PHY_MAX_TX_POWER)
  @cal    pointer to a calibration structure: zeroed, or the content of
          --cal-in FILE
  partial, none, full   the calibration modes 0, 1, 2

Initialisation needs model features that are off by default:

  trace_orig.py --model forced,fold,i2c --cal-out full.bin \\
      register_chipv7_phy @init @cal full
  trace_orig.py --model forced,fold,i2c --cal-in full.bin \\
      --then phy_close_rf --then phy_wakeup_init \\
      register_chipv7_phy @init @cal none

--stale, --residue and --stale-log are about registers that are read
without having been set (xtensa.py, "Register windows"): how they are
modelled, and a list of the reads that happened.

--then runs further calls on the same machine, one after another (the
buffers stay where they are, so "@init @cal" may be given again).
--cal-out saves the calibration structure after the last call; a
relative name goes to build/emu/, which is also where --cal-in looks.
The ROM table is installed before the first call unless that call is
register_chipv7_phy, which installs it itself.
"""

import argparse
import collections
import hashlib
import os
import shlex
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from emu import buffers  # noqa: E402
from emu.machine import (CLOCK, HOOK_RESIDUE, Machine, MODEL_OPTIONS, ROM_DATA, format_trace,  # noqa: E402
                         model_options, set_clock, set_stale)
from emu.xtensa import EmuError, STALE_MODES  # noqa: E402

FLAGS = 0x3FFB0058   # calibration-done flags (spec/state.md)
ROM_DATA_SPAN = (ROM_DATA[0], ROM_DATA[1] - ROM_DATA[0])


def parse_arg(text):
    if text == "@init":
        return buffers.INIT_ADDR
    if text == "@cal":
        return buffers.CAL_ADDR
    if text in buffers.MODES:
        return buffers.MODES[text]
    try:
        return int(text, 0)
    except ValueError:
        raise SystemExit(f"argument '{text}': not a number, @init, @cal or a calibration mode")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("function")
    ap.add_argument("args", nargs="*")
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--random-state", action="store_true",
                    help="fill the library's variables with seed-derived bytes first")
    ap.add_argument("--poke", action="append", default=[], metavar="ADDR:HEXBYTES",
                    help="write bytes into memory before the call (repeatable)")
    ap.add_argument("--or32", action="append", default=[], metavar="ADDR:VALUE",
                    help="OR a 32-bit value into memory before the call (repeatable)")
    ap.add_argument("--model", default="", metavar="LIST",
                    help="comma-separated model features: " + ", ".join(MODEL_OPTIONS)
                    + " (see machine.py; initialisation needs forced,fold,i2c or forced,fold)")
    ap.add_argument("--then", action="append", default=[], metavar="'FUNCTION ARG...'",
                    help="a further call on the same machine (repeatable)")
    ap.add_argument("--cal-in", metavar="FILE", help="calibration structure to start from (default: zeroed)")
    ap.add_argument("--cal-out", metavar="FILE", help="save the calibration structure after the last call")
    ap.add_argument("--max-tx-power", type=int, default=20, help="for @init (default 20)")
    ap.add_argument("--origin", action="store_true",
                    help="append to each access the address range of the function it came from")
    ap.add_argument("--origin-summary", action="store_true",
                    help="after the trace, count the accesses per function address range")
    ap.add_argument("--time", action="store_true",
                    help="append to each access the estimated time in microseconds since the first call "
                    "began (machine.py, CLOCK), and to each summary line the time the call took")
    ap.add_argument("--clock", metavar="LIST",
                    help="parameters of the time axis, e.g. cpi=1.5,i2c_us=20; known: "
                    + ", ".join(f"{k} ({v:g})" for k, v in CLOCK.items()))
    ap.add_argument("--no-trace", action="store_true", help="print only the summaries")
    ap.add_argument("--stale", default="real", choices=STALE_MODES,
                    help="registers nobody set (xtensa.py): real (default) keeps what earlier code left; "
                    "zero is the earlier model, they read 0; junk fills what the firmware and the "
                    "imported functions may have written with seed-derived values")
    ap.add_argument("--residue", action="append", default=[], metavar="NAME=LIST",
                    help="registers of its own window that an imported function leaves changed, instead of "
                    "the list in machine.py: numbers, 'none' or 'deep' (repeatable); functions: "
                    + ", ".join(HOOK_RESIDUE))
    ap.add_argument("--stale-log", action="store_true",
                    help="after each call, list the reads of registers that the reading function neither "
                    "wrote nor was handed, with who wrote them last")
    ap.add_argument("--stale-mem-log", action="store_true",
                    help="after each call, list the loads of memory that nothing wrote before: stack slots "
                    "of a new frame (with who stored there last) and variables not written in this run")
    ap.add_argument("--stale-mem", default="real", metavar="real|junk[:N]",
                    help="what a new stack frame holds: real (default) is what earlier frames left there; "
                    "junk fills it with bytes derived from N (default 1) at every ENTRY. Compare the "
                    "--digest lines of runs with different N to see whether anything depends on it")
    ap.add_argument("--digest", action="store_true",
                    help="after each call print hashes of the trace so far, of the library's variables, of "
                    "the ROM's variables and of the calibration structure")
    ap.add_argument("--max-steps", type=int, default=50_000_000, help="instruction limit over all calls")
    args = ap.parse_args()

    calls = [(args.function, args.args)]
    for t in args.then:
        words = shlex.split(t)
        if not words:
            raise SystemExit("--then needs a function name")
        calls.append((words[0], words[1:]))
    calls = [(fn, [parse_arg(a) for a in a_list]) for fn, a_list in calls]

    set_stale(args.stale, args.residue)
    set_clock(args.clock)
    m = Machine(seed=args.seed, **model_options(args.model))
    m.cpu.max_steps = args.max_steps
    if args.stale_log:
        m.track_stale()
    mode, _, junk = args.stale_mem.partition(":")
    if mode not in ("real", "junk"):
        raise SystemExit("--stale-mem: real or junk[:N]")
    if args.stale_mem_log or mode == "junk":
        m.track_stale_memory(int(junk or 1) if mode == "junk" else None)
    if args.random_state:
        m.randomise_state(args.seed)
    if calls[0][0] != "register_chipv7_phy":
        m.install_rom_table()
    for p in args.poke:
        a, h = p.split(":")
        m.poke(int(a, 0), bytes.fromhex(h))
    for p in args.or32:
        a, v = (int(x, 0) for x in p.split(":"))
        m.mem.write(a, 4, m.mem.read(a, 4) | v)
    buffers.place(m, buffers.default_init_data(args.max_tx_power),
                  buffers.load_cal(args.cal_in) if args.cal_in else None)
    m.per.clear_trace()
    if args.origin or args.origin_summary:
        m.track_origins()
    if args.time:
        m.track_time()
    t0 = m.now()

    failed = False
    for fn, fn_args in calls:
        if fn.lower().startswith("0x"):
            # a routine nothing names: by its address in the reference ELF
            fn = int(fn, 16)
            if m.function_range(fn) is None or m.function_range(fn)[0] != fn:
                raise SystemExit(f"{fn:#x} is not the start of a function in the reference ELF or the ROM")
        elif fn not in m.cpu.symbols:
            raise SystemExit(f"no function '{fn}' in the reference ELF or the ROM")
        start, steps, began = len(m.per.trace), m.cpu.steps, m.now()
        if len(calls) > 1 and not args.no_trace:
            print(f"# {fn:#x}" if isinstance(fn, int) else f"# {fn}")
        try:
            result = m.call(fn, *fn_args)
            note = f"result {result:#x}"
        except EmuError as e:
            failed = True
            note = f"stopped: {e}"
        lines = format_trace(m.per.trace[start:]).splitlines()
        if args.origin:
            for i, line in enumerate(lines):
                r = m.function_range(m.per.origins[start + i])
                lines[i] = f"{line:<24} ; {r[0]:#x}..{r[1]:#x}" if r else line
        if args.time:
            for i, line in enumerate(lines):
                lines[i] = f"{line:<24} @ {m.per.stamps[start + i][0] - t0:.2f}"
            note += f", {m.now() - began:.1f} us estimated"
        if lines and not args.no_trace:
            print("\n".join(lines))
        print(f"# {fn:#x}: " if isinstance(fn, int) else f"# {fn}: ", end="", file=sys.stderr)
        print(f"{note}, {len(m.per.trace) - start} accesses, {m.cpu.steps - steps} instructions, "
              f"calibration-done flags {m.mem.read(FLAGS, 4):#010x}", file=sys.stderr)
        if args.stale_log:
            for line in m.stale_report():
                print(f"# stale: {line}")
        if args.stale_mem_log:
            for line in m.stale_memory_report():
                print(f"# stale memory: {line}")
        if args.digest:
            def digest(data):
                return hashlib.sha256(data).hexdigest()[:16]
            lo = min(a for a, _ in m.sections.values())
            hi = max(a + n for a, n in m.sections.values())
            print(f"# digest: trace {digest(format_trace(m.per.trace).encode())}, variables "
                  f"{digest(m.mem.raw(lo, hi - lo))}, ROM variables {digest(m.mem.raw(*ROM_DATA_SPAN))}, "
                  f"calibration structure {digest(buffers.read_cal(m))}", file=sys.stderr)
        if failed:
            break
    if args.origin_summary:
        count = collections.Counter(m.function_range(pc) for pc in m.per.origins)
        print("# accesses per function address range")
        for r, n in sorted(count.items(), key=lambda kv: (kv[0] is None, kv[0])):
            print(f"# {r[0]:#x}..{r[1]:#x} {n}" if r else f"# (outside the code) {n}")
    if args.cal_out:
        print(f"# calibration structure saved to {buffers.save_cal(m, args.cal_out)}", file=sys.stderr)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
