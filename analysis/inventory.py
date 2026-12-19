#!/usr/bin/env python3
"""Function inventory of the reference ELF.

For every function: where it lives, its size, what it calls (directly,
through literals, and through the ROM function table), which table slots
it overwrites, which memory-mapped registers its literals mention, and
which internal-I2C registers it touches with constant arguments.

Reads build/ref/<target>/{libphy.dis,symbols.txt,dwarf.json} and writes
build/ref/<target>/inventory.json and inventory.txt. Analysis material:
not committed.
"""

import argparse
import collections
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402

FUNC = re.compile(r"^([0-9a-f]{8}) <(.+)>:$")
INSN = re.compile(r"^([0-9a-f]{8}):\t([0-9a-f ]+?)\s*\t(\S+)(?:\t(.*))?$")
LIT = re.compile(r"\(([0-9a-f]+)(?: <([^>]+)>)?\)\s*$")
TARGET = re.compile(r"([0-9a-f]+) <([^>+]+)(\+0x[0-9a-f]+)?>")

# Slots whose name matches are internal-I2C accessors. Arguments are, in
# order: block, host, register, then (masked variants) msb, lsb, then data
# for writes.
I2C_SLOT = re.compile(r"i2c_(read|write)Reg(_Mask)?_$")


def i2c_args(slot):
    m = I2C_SLOT.search(slot)
    if not m:
        return None
    names = ["block", "host", "reg"]
    if m.group(2):
        names += ["msb", "lsb"]
    if m.group(1) == "write":
        names.append("data")
    return names


def is_mmio(v):
    return 0x3FF00000 <= v < 0x3FF80000 or 0x60000000 <= v < 0x60040000


def region(addr):
    if 0x40080000 <= addr < 0x400A0000:
        return "iram"
    if 0x400D0000 <= addr < 0x40400000:
        return "flash"
    return "?"


def regs_of(ops):
    return re.findall(r"\ba(\d+)\b", ops)


def find_table(dw):
    """Locate the ROM function table from the debug info alone.

    The table type is the largest struct whose members are all function
    pointers; the table variable is the global declared as a pointer to it.
    Returns (variable name, {offset: slot name}).
    """
    best = None
    for s in dw["structs"].values():
        ms = s["members"]
        if ms and all("(*" in m["decl"] for m in ms):
            if best is None or len(ms) > len(best["members"]):
                best = s
    if best is None:
        return None, {}
    var = None
    for g in dw["globals"]:
        if re.search(rf"\bstruct {re.escape(best['name'])} \*", g["decl"]):
            var = g["name"]
            break
    return var, {m["offset"]: m["name"] for m in best["members"]}


# ROM entry point that returns the address of the function table (named in
# the public ROM linker scripts).
TABLE_GETTER = "phy_get_romfuncs"


def analyse(dis_path, slots, rom_addr, table_var):
    funcs = collections.OrderedDict()
    cur = None
    reg = {}
    with open(dis_path) as f:
        for line in f:
            line = line.rstrip("\n")
            m = FUNC.match(line)
            if m:
                cur = {"name": m.group(2), "addr": int(m.group(1), 16), "calls": [],
                       "rom_table_calls": [], "indirect_calls": 0, "table_stores": [],
                       "mmio": set(), "i2c": [], "insns": 0}
                funcs[cur["name"]] = cur
                reg = {}
                continue
            m = INSN.match(line)
            if not m or cur is None:
                continue
            op, ops = m.group(3), m.group(4) or ""
            cur["insns"] += 1
            if op == "entry":
                reg = {}
                continue
            rs = regs_of(ops)
            if op == "l32r":
                lm = LIT.search(ops)
                if lm:
                    val, sym = int(lm.group(1), 16), lm.group(2)
                    if is_mmio(val):
                        cur["mmio"].add(val)
                    reg[rs[0]] = ("lit", val, sym)
                else:
                    reg.pop(rs[0], None)
            elif op in ("movi", "movi.n"):
                try:
                    reg[rs[0]] = ("const", int(ops.split(",")[1].strip(), 0))
                except ValueError:
                    reg.pop(rs[0], None)
            elif op in ("mov", "mov.n"):
                if rs[1] in reg:
                    reg[rs[0]] = reg[rs[1]]
                else:
                    reg.pop(rs[0], None)
            elif op in ("l32i", "l32i.n"):
                off = int(ops.split(",")[2].strip(), 0)
                src = reg.get(rs[1])
                if src and src[0] == "lit" and src[2] == table_var and off == 0:
                    reg[rs[0]] = ("table",)
                elif src and src[0] == "table":
                    reg[rs[0]] = ("slot", off)
                else:
                    reg.pop(rs[0], None)
            elif op in ("s32i", "s32i.n"):
                off = int(ops.split(",")[2].strip(), 0)
                val, base = reg.get(rs[0]), reg.get(rs[1])
                if base and base[0] == "table":
                    what = val[2] if val and val[0] == "lit" and val[2] else "?"
                    cur["table_stores"].append((slots.get(off, f"+{off}"), what))
            elif op in ("call8", "call0", "call4", "call12"):
                tm = TARGET.search(ops)
                if tm:
                    cur["calls"].append(tm.group(2))
                reg = {k: v for k, v in reg.items() if int(k) < 8}
            elif op in ("callx8", "callx0", "callx4", "callx12"):
                src = reg.get(rs[0])
                called = None
                if src and src[0] == "lit":
                    name = src[2] or rom_addr.get(src[1]) or f"0x{src[1]:08x}"
                    cur["calls"].append(name)
                    called = name
                elif src and src[0] == "slot":
                    slot = slots.get(src[1], f"+{src[1]}")
                    cur["rom_table_calls"].append(slot)
                    names = i2c_args(slot)
                    if names:
                        args = {}
                        for i, an in enumerate(names):
                            v = reg.get(str(10 + i))
                            args[an] = v[1] if v and v[0] == "const" else None
                        cur["i2c"].append({"via": slot, **args})
                else:
                    cur["indirect_calls"] += 1
                # windowed call: callee sees a8+ as its a0+, caller's a8-a15 are clobbered
                reg = {k: v for k, v in reg.items() if int(k) < 8}
                if called == TABLE_GETTER:
                    reg["10"] = ("table",)  # return value
            else:
                # any other instruction that writes its first register operand
                if rs and not op.startswith(("b", "s8i", "s16i", "j", "ret", "loop", "wsr", "memw", "nop")):
                    reg.pop(rs[0], None)
    return funcs


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("target", nargs="?", default="esp32", choices=sorted(env.TRIPLES))
    args = ap.parse_args()
    t = args.target
    ref = env.ref_dir(t)
    for need in ("libphy.dis", "symbols.txt", "dwarf.json"):
        if not os.path.exists(os.path.join(ref, need)):
            raise SystemExit(f"{need} missing: run analysis/extract.py and analysis/dwarf_dump.py first")

    with open(os.path.join(ref, "dwarf.json")) as f:
        dw = json.load(f)
    table_var, slots = find_table(dw)
    if table_var is None:
        print("warning: ROM function table not identified", file=sys.stderr)
    dwf = {}
    for fn in dw["functions"]:
        dwf.setdefault(fn["addr"], fn)

    rom_addr = {}
    with open(os.path.join(ref, "externals.txt")) as f:
        for line in f:
            p = line.split()
            if len(p) == 3 and p[0] == "rom":
                rom_addr[int(p[1], 16)] = p[2]

    sizes, binds = {}, {}
    with open(os.path.join(ref, "symbols.txt")) as f:
        for line in f:
            p = line.split()
            if len(p) == 4 and p[2] in "Tt":
                sizes[p[3]] = int(p[1], 16)
                binds[p[3]] = "global" if p[2] == "T" else "local"

    funcs = analyse(os.path.join(ref, "libphy.dis"), slots, rom_addr, table_var)
    funcs = {n: f for n, f in funcs.items() if n in sizes}

    callers = collections.defaultdict(set)
    for n, f in funcs.items():
        for c in f["calls"]:
            callers[c].add(n)

    out = []
    for n, f in funcs.items():
        d = dwf.get(f["addr"], {})
        out.append({
            "name": n,
            "addr": f["addr"],
            "size": sizes[n],
            "bind": binds[n],
            "region": region(f["addr"]),
            "unit": d.get("unit"),
            "line": d.get("line"),
            "ret": d.get("ret"),
            "params": d.get("params", []),
            "calls": sorted(set(f["calls"])),
            "callers": sorted(callers.get(n, ())),
            "rom_table_calls": sorted(set(f["rom_table_calls"])),
            "indirect_calls": f["indirect_calls"],
            "table_stores": f["table_stores"],
            "mmio": sorted(f["mmio"]),
            "i2c": f["i2c"],
        })
    with open(os.path.join(ref, "inventory.json"), "w") as fo:
        json.dump(out, fo, indent=1)

    with open(os.path.join(ref, "inventory.txt"), "w") as fo:
        for e in sorted(out, key=lambda e: (e["unit"] or "", e["line"] or 0)):
            sig = ", ".join(f"{ty} {nm}" for nm, ty in e["params"])
            fo.write(f"{e['name']}  [{e['unit']}:{e['line']}]  {e['size']} bytes, {e['region']}, {e['bind']}\n")
            fo.write(f"  {e['ret']} {e['name']}({sig})\n")
            for key in ("callers", "calls", "rom_table_calls"):
                if e[key]:
                    fo.write(f"  {key}: {' '.join(e[key])}\n")
            if e["indirect_calls"]:
                fo.write(f"  unresolved indirect calls: {e['indirect_calls']}\n")
            if e["table_stores"]:
                fo.write("  table stores: " + ", ".join(f"{s}={v}" for s, v in e["table_stores"]) + "\n")
            if e["mmio"]:
                fo.write("  mmio: " + " ".join(f"0x{v:08x}" for v in e["mmio"]) + "\n")
            if e["i2c"]:
                seen = []
                for a in e["i2c"]:
                    k = (a.get("block"), a.get("host"), a.get("reg"))
                    if k not in seen:
                        seen.append(k)
                fo.write("  i2c (block,host,reg): " + " ".join(
                    "(" + ",".join("?" if x is None else f"0x{x:02x}" for x in k) + ")" for k in seen) + "\n")
            fo.write("\n")

    roots = [e["name"] for e in out if not e["callers"]]
    unresolved = sum(e["indirect_calls"] for e in out)
    mmio = sorted({v for e in out for v in e["mmio"]})
    stores = sum(len(e["table_stores"]) for e in out)
    print(f"{len(out)} functions; {len(roots)} with no caller inside the library; "
          f"{len(mmio)} distinct MMIO literals; {stores} ROM-table stores; "
          f"{unresolved} unresolved indirect calls")


if __name__ == "__main__":
    main()
