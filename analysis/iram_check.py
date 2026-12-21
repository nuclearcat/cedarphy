#!/usr/bin/env python3
"""Does code that has to run from RAM stay in RAM?

In a linked firmware, starting from the named functions, follows the
calls that stay inside RAM-resident code and reports every place where
that code leaves it: a call or a function pointer to code in flash, or
a literal that points into read-only data in flash. A function meant
to be callable while the flash cache is off must have none
(spec/standalone.md 4).

  analysis/iram_check.py ELF --roots phy_close_rf,bb_wdt_get_status
  analysis/iram_check.py ELF --prefix cedar_     every function in RAM
                                                 whose name starts so
  analysis/iram_check.py ELF --roots-file FILE   one name per line
  ... --placed                                   also say where each
                                                 root is (RAM or flash)
  ... --skip phy_enter_critical,phy_exit_critical
                                                 do not look inside these
                                                 (the firmware's own
                                                 functions, whose assert
                                                 texts are in flash)

It reads the disassembly (objdump -d), so it sees direct calls and
the literals of indirect ones (calls through l32r and callx, which is
what -mlongcalls leaves between RAM and flash). A call through a
pointer that is loaded from data (the ROM function table, a callback)
is not followed: what the ROM table reaches is spec/standalone.md 2.4.
Calls into ROM are not followed either and are not a finding.

Address ranges are those of the classic ESP32: 0x40080000..0x400a0000
RAM code, 0x400d0000..0x40400000 flash code, 0x3f400000..0x3f800000
flash data, 0x40000000..0x40070000 ROM.

Exit status 1 when something was found, else 0.
"""

import argparse
import collections
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402

RAM = (0x40080000, 0x400A0000)
FLASH = (0x400D0000, 0x40400000)
DROM = (0x3F400000, 0x3F800000)


def within(a, r):
    return r[0] <= a < r[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("elf")
    ap.add_argument("--roots", default="", help="comma-separated function names")
    ap.add_argument("--roots-file")
    ap.add_argument("--prefix", help="every function in RAM whose name starts with this")
    ap.add_argument("--placed", action="store_true", help="list where each root is")
    ap.add_argument("--skip", default="", help="comma-separated functions not to look inside")
    ap.add_argument("--target", default="esp32", choices=sorted(env.TRIPLES))
    args = ap.parse_args()
    tool = env.tool(args.target, "objdump") if hasattr(env, "tool") else env.TRIPLES[args.target] + "-objdump"
    nm = tool[:-len("objdump")] + "nm"

    funcs, by_name = {}, collections.defaultdict(list)
    for line in subprocess.run([nm, "-S", args.elf], capture_output=True, text=True, check=True).stdout.splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in "TtWw":
            addr = int(p[0], 16)
            funcs[addr] = p[3]
            by_name[p[3]].append(addr)

    calls = collections.defaultdict(set)   # function start -> code addresses it calls or holds
    data = collections.defaultdict(set)    # function start -> flash-data addresses in its literals
    cur = None
    head = re.compile(r"^([0-9a-f]{8}) <([^>]+)>:")
    call = re.compile(r"\tcall(?:0|4|8|12)\t([0-9a-f]+)")
    lit = re.compile(r"\tl32r\t[^(]*\(([0-9a-f]+)")
    dis = subprocess.run([tool, "-d", args.elf], capture_output=True, text=True, check=True).stdout
    for line in dis.splitlines():
        m = head.match(line)
        if m:
            cur = int(m.group(1), 16)
            continue
        if cur is None:
            continue
        m = call.search(line)
        if m:
            # literal pools between functions disassemble as code too;
            # a real call goes to the start of a function
            if int(m.group(1), 16) in funcs:
                calls[cur].add(int(m.group(1), 16))
            continue
        m = lit.search(line)
        if m:
            v = int(m.group(1), 16)
            if within(v, DROM):
                data[cur].add(v)
            elif v in funcs:
                calls[cur].add(v)

    roots = [r for r in args.roots.split(",") if r]
    if args.roots_file:
        with open(args.roots_file) as f:
            roots += [l.strip() for l in f if l.strip() and not l.startswith("#")]
    if args.prefix:
        roots += sorted(n for a, n in funcs.items() if n.startswith(args.prefix) and within(a, RAM))
    if not roots:
        sys.exit("no roots: give --roots, --roots-file or --prefix")

    skip = {a for n in args.skip.split(",") if n for a in by_name.get(n, ())}
    found = 0
    seen = {}
    todo = collections.deque()
    for r in roots:
        addrs = by_name.get(r)
        if not addrs:
            print(f"{r}: not in this image (discarded by the linker, or not defined)")
            continue
        a = addrs[0]
        where = "RAM" if within(a, RAM) else "flash" if within(a, FLASH) else "elsewhere"
        if args.placed:
            print(f"{r}: 0x{a:08x} {where}")
        if where == "RAM" and a not in seen:
            seen[a] = (r,)
            todo.append(a)
    while todo:
        a = todo.popleft()
        path = seen[a]
        for v in sorted(data.get(a, ())):
            found += 1
            print(f"flash data 0x{v:08x} used by {funcs.get(a, hex(a))}   (reached: {' > '.join(path)})")
        for t in sorted(calls.get(a, ())):
            name = funcs.get(t, f"0x{t:08x}")
            if within(t, FLASH):
                found += 1
                print(f"flash code {name} (0x{t:08x}) called or referred to by {funcs.get(a, hex(a))}"
                      f"   (reached: {' > '.join(path)})")
            elif within(t, RAM) and t in funcs and t not in seen and t not in skip:
                seen[t] = path + (name,)
                todo.append(t)
    print(f"{len(seen)} functions in RAM reached from {len(roots)} roots; {found} places leave RAM")
    sys.exit(1 if found else 0)


if __name__ == "__main__":
    main()
