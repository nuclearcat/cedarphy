#!/usr/bin/env python3
"""Run an exported function of the original library on the host model
and print the trace of peripheral accesses.

  analysis/emu/trace_orig.py [--seed N] [--random-state] FUNCTION [ARG...]

R/W: register read/write (address, value). IR/IW: internal I2C
(block.host.register, value). D: delay in microseconds.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from emu.machine import Machine, format_trace  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("function")
    ap.add_argument("args", nargs="*", type=lambda s: int(s, 0))
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--random-state", action="store_true",
                    help="fill the library's variables with seed-derived bytes first")
    ap.add_argument("--poke", action="append", default=[], metavar="ADDR:HEXBYTES",
                    help="write bytes into memory before the call (repeatable)")
    ap.add_argument("--or32", action="append", default=[], metavar="ADDR:VALUE",
                    help="OR a 32-bit value into memory before the call (repeatable)")
    args = ap.parse_args()

    m = Machine(seed=args.seed)
    if args.random_state:
        m.randomise_state(args.seed)
    m.install_rom_table()
    for p in args.poke:
        a, h = p.split(":")
        m.poke(int(a, 0), bytes.fromhex(h))
    for p in args.or32:
        a, v = (int(x, 0) for x in p.split(":"))
        m.mem.write(a, 4, m.mem.read(a, 4) | v)
    m.per.trace.clear()
    result = m.call(args.function, *args.args)
    print(format_trace(m.per.trace))
    print(f"# result {result:#x}, {m.cpu.steps} instructions", file=sys.stderr)


if __name__ == "__main__":
    main()
