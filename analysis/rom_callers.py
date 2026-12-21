#!/usr/bin/env python3
"""Which ROM functions call which entries of the ROM function table?

Walks the disassembly of the ROM ELF (the whole ROM, not only its PHY
part) with a small register tracker: a load of the pointer variable
rom_phyFuns (or of the table g_phyFuns_instance itself) marks a
register as "table", a load from "table" at offset 4*n marks one as
"entry n", and an indirect call through that register is recorded.
The tracker is linear, like inventory.py: a table pointer kept across
a branch join is followed, one reloaded on another path may be missed,
so the list can be short of calls but does not invent any.

  analysis/rom_callers.py [--rev 0|300] [--entries 18,20,...] [--by-caller]

Prints, per entry, the ROM functions that call it (public ROM names
from the ROM ELF, which are those of the ROM linker scripts), and the
ROM code that reads either address outside a recognised call.
"""

import argparse
import collections
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402

PTR, TABLE = 0x3FFAE0C0, 0x3FFAE0C4     # rom_phyFuns, g_phyFuns_instance (esp32.rom.ld)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rev", default="0")
    ap.add_argument("--entries", default="")
    ap.add_argument("--by-caller", action="store_true")
    args = ap.parse_args()
    root = os.environ.get("IDF_TOOLS_PATH") or os.path.expanduser("~/.espressif")
    rom = sorted(glob.glob(os.path.join(root, "tools", "esp-rom-elfs", "*", f"esp32_rev{args.rev}_rom.elf")))[-1]
    text = env.run("esp32", "objdump", "-d", rom)
    calls = collections.defaultdict(set)      # entry -> {caller}
    by_caller = collections.defaultdict(set)
    other = collections.defaultdict(int)
    func, regs = None, {}
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]{8}) <(.+)>:$", line)
        if m:
            func, regs = m.group(2), {}
            continue
        m = re.match(r"^\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)$", line)
        if not m or func is None:
            continue
        op, rest = m.group(2), m.group(3)
        ops = [o.strip() for o in rest.split(",")]
        if op == "l32r":
            lit = re.search(r"\(([0-9a-f]+)", rest)
            v = int(lit.group(1), 16) if lit else None
            regs[ops[0]] = "ptr" if v == PTR else "table" if v == TABLE else None
            if v in (PTR, TABLE):
                other[func] += 1
        elif op in ("l32i", "l32i.n") and len(ops) == 3:
            src = regs.get(ops[1])
            off = int(ops[2], 0)
            if src == "ptr" and off == 0:
                regs[ops[0]] = "table"
            elif src == "table":
                regs[ops[0]] = ("entry", off // 4)
            else:
                regs[ops[0]] = None
        elif op in ("mov", "mov.n", "or") and len(ops) >= 2 and (op != "or" or ops[1] == ops[-1]):
            regs[ops[0]] = regs.get(ops[1])
        elif op.startswith("callx"):
            r = regs.get(ops[0])
            if isinstance(r, tuple):
                calls[r[1]].add(func)
                by_caller[func].add(r[1])
            if op != "callx0":
                # a windowed call leaves the caller's a2..a7 alone
                n = int(op[5:])
                for k in list(regs):
                    if int(k[1:]) >= n:
                        regs[k] = None
        elif op.startswith("call"):
            n = int(op[4:] or 0)
            for k in list(regs):
                if n == 0 or int(k[1:]) >= n:
                    regs[k] = None
        elif ops and re.fullmatch(r"a\d+", ops[0]) and op not in ("s32i", "s32i.n", "s16i", "s8i", "beqz", "bnez",
                                                                  "beqz.n", "bnez.n", "bgez", "bltz") \
                and not op.startswith("b"):
            regs[ops[0]] = None
    want = [int(x) for x in args.entries.split(",") if x] or sorted(calls)
    if args.by_caller:
        for f in sorted(by_caller):
            print(f"{f}: {', '.join(map(str, sorted(by_caller[f])))}")
        return
    for n in want:
        print(f"entry {n}: {', '.join(sorted(calls[n])) or '(no ROM caller found)'}")
    nocall = sorted(f for f in other if f not in by_caller)
    print("ROM functions that load the pointer or the table without a recognised call: " + (", ".join(nocall) or "none"))
    print(f"entries with no ROM caller found: {', '.join(str(n) for n in range(106) if not calls[n])}")


if __name__ == "__main__":
    main()
