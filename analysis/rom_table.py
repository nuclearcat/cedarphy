#!/usr/bin/env python3
"""Describe the ROM function table.

Reads the table's initial contents from the ROM ELF (published by
Espressif in the esp-rom-elfs package), names each entry by the ROM
symbol at that address, takes each entry's call signature from the
library's debug info, and marks the entries the library overwrites.

Prints a Markdown table (the body of spec/rom_table.md).
"""

import argparse
import glob
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402
from inventory import find_table  # noqa: E402

TABLE_SYMBOL = "g_phyFuns_instance"  # from the public ROM linker script

# Compiler base types -> standard C spellings
BASE = {
    "unsigned char": "uint8_t", "signed char": "int8_t", "char": "char",
    "short unsigned int": "uint16_t", "short int": "int16_t",
    "unsigned int": "unsigned", "long unsigned int": "uint32_t",
    "int": "int", "long int": "long",
    "long long unsigned int": "uint64_t", "long long int": "int64_t",
}
SIZED = {"unsigned": "uint32_t", "int": "int32_t"}


def type_map(dw):
    """Map every typedef in the debug info to a standard C spelling.

    Typedefs are followed to their base type, so no original type name
    has to be written down here. A typedef whose name carries a width
    (ends in 8, 16, 32 or 64) maps plain int/unsigned to the sized form.
    """
    raw = {}
    for name, td in dw["typedefs"].items():
        decl = td["decl"]
        if name == "bool" or "enum" in td or not decl.endswith(" " + name):
            continue
        raw[name] = decl[: -len(name) - 1]
    out = {}
    for name in raw:
        base, hops = raw[name], 0
        while base in raw and hops < 10:
            base, hops = raw[base], hops + 1
        std = BASE.get(base)
        if std is None:
            continue
        if re.search(r"(8|16|32|64)$", name):
            std = SIZED.get(std, std)
        out[name] = std
    return out


def std_types(sig, tmap):
    for base in sorted(BASE, key=len, reverse=True):
        sig = re.sub(rf"\b{base}\b", BASE[base], sig) if " " in base else sig
    return re.sub(r"\b[A-Za-z_]\w*\b", lambda m: tmap.get(m.group(0), m.group(0)), sig)


def rom_elf(target, rev):
    root = os.environ.get("IDF_TOOLS_PATH") or os.path.expanduser("~/.espressif")
    hits = sorted(glob.glob(os.path.join(root, "tools", "esp-rom-elfs", "*", f"{target}_rev{rev}_rom.elf")))
    if not hits:
        raise SystemExit(f"ROM ELF for {target} rev{rev} not found under {root}/tools/esp-rom-elfs")
    return hits[-1]


def read_table(target, elf, count):
    syms, table_addr = {}, None
    for line in env.run(target, "nm", elf).splitlines():
        p = line.split()
        if len(p) != 3:
            continue
        addr = int(p[0], 16)
        if p[2] == TABLE_SYMBOL:
            table_addr = addr
        if p[1] in "Tt":
            # prefer the rom_-prefixed alias when several names share an address
            if addr not in syms or (p[2].startswith("rom_") and not syms[addr].startswith("rom_")):
                syms[addr] = p[2]
    if table_addr is None:
        raise SystemExit(f"{TABLE_SYMBOL} not in {elf}")
    for line in env.run(target, "readelf", "-SW", elf).splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+PROGBITS\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)", line)
        if not m:
            continue
        start, off, size = int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)
        if start <= table_addr < start + size:
            with open(elf, "rb") as f:
                f.seek(off + table_addr - start)
                words = struct.unpack(f"<{count}I", f.read(4 * count))
            return table_addr, [(w, syms.get(w, "?")) for w in words]
    raise SystemExit("table not inside a PROGBITS section")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("target", nargs="?", default="esp32", choices=sorted(env.TRIPLES))
    ap.add_argument("--revs", default="0,300")
    args = ap.parse_args()
    t = args.target
    ref = env.ref_dir(t)
    with open(os.path.join(ref, "dwarf.json")) as f:
        dw = json.load(f)
    with open(os.path.join(ref, "inventory.json")) as f:
        inv = json.load(f)
    _, slots = find_table(dw)
    tmap = type_map(dw)
    members = {m["offset"]: m for s in dw["structs"].values() for m in s["members"]
               if s["members"] and len(s["members"]) == len(slots) and m["name"] == slots.get(m["offset"])}
    replaced = {slot for e in inv for slot, _ in e["table_stores"]}
    lib_callers = {}
    for e in inv:
        for s in e["rom_table_calls"]:
            lib_callers[s] = lib_callers.get(s, 0) + 1

    revs = args.revs.split(",")
    tables = {}
    for r in revs:
        addr, tables[r] = read_table(t, rom_elf(t, r), len(slots))
    same = all(tables[r] == tables[revs[0]] for r in revs)
    print(f"<!-- table at 0x{addr:08x}, {len(slots)} entries; "
          f"ROM revisions {', '.join(revs)} {'identical' if same else 'DIFFER'} -->")
    print("| # | Offset | ROM function | ROM address | Signature | Replaced | Library call sites |")
    print("|--:|-------:|--------------|-------------|-----------|:--------:|--:|")
    for i, off in enumerate(sorted(slots)):
        w, name = tables[revs[0]][i]
        decl = members[off]["decl"]
        sig = std_types(decl.replace(f"(*{slots[off]})", "", 1).strip(), tmap)
        sig = re.sub(r"\s+\(", " (", sig)
        mark = "yes" if slots[off] in replaced else ""
        print(f"| {i} | {off} | `{name}` | 0x{w:08x} | `{sig}` | {mark} | {lib_callers.get(slots[off], 0)} |")
    print()
    print(f"<!-- replaced: {len(replaced)}; called from library code: {len(lib_callers)} -->")


if __name__ == "__main__":
    main()
