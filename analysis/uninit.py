#!/usr/bin/env python3
"""Find registers that a function of the original reads before anything
has set them.

  analysis/uninit.py [esp32] [--rom] [--all]

With the windowed ABI a function is handed a0 (return address), a1
(stack pointer) and its arguments in a2..a7. Its other registers, and
the argument registers beyond its last argument, hold whatever earlier
code left in the physical registers behind them (analysis/emu/xtensa.py,
"Register windows"). After a call the caller's registers from the call
size up belong to the callee; only the result (a(n+2), and a(n+3) of a
64-bit result) means anything. A read of any other register is a read
of a stale value, and the original then behaves as its history
dictates, not as its code says.

This walks the disassembly of the reference ELF (step 1 of
analysis/README.md) function by function. For every instruction it
computes the registers that are set on every path from the entry
(a forward "must be defined" analysis over the branches, the
zero-overhead loops and the calls), and reports each read of a
register outside that set. The number of argument registers of a
function comes from the debug info (dwarf.json of step 2); a function
without debug info is taken as having all six, so only its a8..a15
are checked. --rom does the same for the PHY part of the ROM, which
has no debug info. A second list gives the calls at which the caller
has not set a register that the callee takes as an argument.

What it cannot see: a path that the values make impossible (a report
can be a false alarm; every one needs reading), a callee reached
through a pointer (its argument count is unknown, so nothing is
checked at that call), and stale memory. The reads that really happen
in a run are listed by --stale-log of analysis/emu/trace_orig.py and
compare.py; the two lists complement each other.

For each function reported, the specification files that cite its
start address are named, so that a finding can be matched to the
procedure it belongs to. Without --all, functions no specification
cites are left out.

Output goes to stdout: it describes the original and is analysis
material, not for the repository.
"""

import argparse
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402
from emu.xtensa import CALLS, _COND_MOVE, _LINE, _parse_ops, reg_use  # noqa: E402

ALL = 0xFFFF
WIDE = re.compile(r"\b(double|long long|u?int64|s64|u64|sint64|uint64)\b")


def load(text):
    """[(start, [(pc, op, ops, length), ...]), ...] per function symbol."""
    funcs, cur = [], None
    for line in text.splitlines():
        m = _LINE.match(line)
        if m:
            if cur is not None and m.group(3) != ".byte":
                cur[1].append((int(m.group(1), 16), m.group(3), _parse_ops(m.group(4)),
                               len(m.group(2).replace(" ", "")) // 2))
        elif line.endswith(">:"):
            cur = (int(line.split(" <")[0], 16), [])
            funcs.append(cur)
    return [f for f in funcs if f[1] and f[1][0][1] == "entry"]


def arg_regs(params):
    """Argument registers a parameter list occupies (a 64-bit value takes
    an aligned pair)."""
    n = 0
    for _, typ in params:
        if WIDE.search(typ) and "*" not in typ:
            n += (n & 1) + 2
        else:
            n += 1
    return min(n, 6)


def analyse(start, ins, nargs, protos):
    """Reads of registers not set on every path, and calls that hand on
    registers not set. protos: address -> (argument registers, 64-bit result)."""
    at = {pc: i for i, (pc, _, _, _) in enumerate(ins)}
    loops = {}          # loop end -> loop begin
    for pc, op, ops, length in ins:
        if op.startswith("loop") and isinstance(ops[1], int):
            loops[ops[1]] = pc + length

    def succ(i):
        pc, op, ops, length = ins[i]
        out = []
        if op in ("retw", "retw.n", "jx", "ill", "break"):
            return out
        if op == "j":
            out.append(ops[0])
        else:
            out.append(pc + length)
            if op[0] == "b" or op in ("loopnez", "loopgtz"):
                out.append(ops[-1])
        for t in list(out):
            if t in loops:
                out.append(loops[t])
        return [at[t] for t in out if t in at]

    inn = [ALL] * len(ins)
    inn[0] = 3 | ((1 << nargs) - 1) << 2
    reads, calls = [], []
    work = [0]
    seen = set()
    while work:
        i = work.pop()
        d = inn[i]
        pc, op, ops, length = ins[i]
        if op in CALLS:
            n = CALLS[op]
            target = ops[0] if isinstance(ops[0], int) else None
            proto = protos.get(target)
            keep = d & ((1 << n) - 1)
            d = keep | 1 << (n + 2) | ((1 << (n + 3)) if proto is None or proto[1] else 0)
        else:
            r, w = reg_use(op, ops)
            if op not in _COND_MOVE:
                for k in w:
                    d |= 1 << k
        d &= ALL
        for j in succ(i):
            new = inn[j] & d if j in seen else d
            if j not in seen or new != inn[j]:
                inn[j] = new
                seen.add(j)
                work.append(j)
    seen.add(0)
    for i in sorted(seen):
        pc, op, ops, length = ins[i]
        d = inn[i]
        r, _ = reg_use(op, ops)
        for k in r:
            if not d >> k & 1:
                reads.append((pc, k))
        if op in CALLS and isinstance(ops[0], int) and ops[0] in protos:
            n = CALLS[op]
            for k in range(protos[ops[0]][0]):
                if n + 2 + k < 16 and not d >> (n + 2 + k) & 1:
                    calls.append((pc, n + 2 + k, ops[0], k))
    return reads, calls


def cited(start, specs):
    return sorted(name for name, text in specs.items() if f"{start:#010x}" in text or f"{start:#x}" in text)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("target", nargs="?", default="esp32")
    ap.add_argument("--rom", action="store_true", help="the PHY part of the ROM instead of the library")
    ap.add_argument("--all", action="store_true", help="also functions that no specification cites")
    args = ap.parse_args()
    ref = env.ref_dir(args.target)
    protos = {}
    with open(os.path.join(ref, "dwarf.json")) as f:
        for fn in json.load(f)["functions"]:
            if fn.get("addr") and fn.get("prototyped", True):
                protos[fn["addr"]] = (arg_regs(fn["params"]), bool(WIDE.search(fn.get("ret") or "")))
    if args.rom:
        from emu.machine import ROM_PHY
        root = os.environ.get("IDF_TOOLS_PATH") or os.path.expanduser("~/.espressif")
        rom = sorted(glob.glob(os.path.join(root, "tools", "esp-rom-elfs", "*", f"{args.target}_rev0_rom.elf")))[-1]
        text = env.run(args.target, "objdump", "-d", rom, f"--start-address={ROM_PHY[0]:#x}",
                       f"--stop-address={ROM_PHY[1]:#x}")
        protos = {}
    else:
        with open(os.path.join(ref, "libphy.dis")) as f:
            text = f.read()
    specs = {}
    for path in glob.glob(os.path.join(env.REPO, "spec", "*.md")):
        with open(path) as f:
            specs[os.path.basename(path)] = f.read()
    funcs = load(text)
    found = 0
    for start, ins in funcs:
        nargs = protos[start][0] if start in protos else 6
        reads, calls = analyse(start, ins, nargs, protos)
        where = cited(start, specs)
        if not (reads or calls) or not (where or args.all):
            continue
        found += 1
        known = f"{nargs} argument registers" if start in protos else "no debug info: a2..a7 taken as arguments"
        print(f"function {start:#x}..{ins[-1][0]:#x} ({known}); cited in: {', '.join(where) or 'no specification'}")
        for pc, k in reads:
            kind = "argument register beyond the declared ones" if 2 <= k < 8 else "never set on some path"
            print(f"    {pc:#x}: reads a{k} ({kind})")
        for pc, k, target, i in calls:
            print(f"    {pc:#x}: calls {target:#x} with its argument {i + 1} (a{k} here) not set on some path")
    print(f"{len(funcs)} functions examined, {found} reported")


if __name__ == "__main__":
    main()
