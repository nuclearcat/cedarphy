#!/usr/bin/env python3
"""What has to exist for a given set of entry points to work.

Starting from the named functions, follows calls inside the library
(direct, through literals, and through ROM-table slots that the library
itself replaces) and reports the reachable set with its code size, the
ROM-table slots used, and the ROM/firmware functions needed.

Reads build/ref/<target>/inventory.json. Output is analysis material.

Calls that ROM code makes back into replaced table slots are not visible
here; --all-replacements adds every replacement to the roots to bound that.
"""

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("roots", nargs="*")
    ap.add_argument("--target", default="esp32", choices=sorted(env.TRIPLES))
    ap.add_argument("--roots-file", help="file with one root per line")
    ap.add_argument("--all-replacements", action="store_true")
    ap.add_argument("--names", action="store_true", help="list reachable functions")
    args = ap.parse_args()

    with open(os.path.join(env.ref_dir(args.target), "inventory.json")) as f:
        inv = {e["name"]: e for e in json.load(f)}
    replaced = {}
    for e in inv.values():
        for slot, fn in e["table_stores"]:
            replaced[slot] = fn

    roots = list(args.roots)
    if args.roots_file:
        with open(args.roots_file) as f:
            roots += [l.strip() for l in f if l.strip() and not l.startswith("#")]
    if args.all_replacements:
        roots += [fn for fn in replaced.values() if fn in inv]
    missing = [r for r in roots if r not in inv]
    if missing:
        print("not library functions: " + " ".join(missing), file=sys.stderr)

    seen, todo = set(), [r for r in roots if r in inv]
    outside, slots = set(), set()
    while todo:
        n = todo.pop()
        if n in seen:
            continue
        seen.add(n)
        e = inv[n]
        for c in e["calls"]:
            if c in inv:
                todo.append(c)
            else:
                outside.add(c)
        for s in e["rom_table_calls"]:
            slots.add(s)
            fn = replaced.get(s)
            if fn in inv:
                todo.append(fn)

    size = sum(inv[n]["size"] for n in seen)
    total = sum(e["size"] for e in inv.values())
    unresolved = sum(inv[n]["indirect_calls"] for n in seen)
    rom_slots = sorted(s for s in slots if s not in replaced)
    lib_slots = sorted(s for s in slots if s in replaced)
    i2c = sorted({(a.get("block"), a.get("host")) for n in seen for a in inv[n]["i2c"]
                  if a.get("block") is not None and a.get("host") is not None})
    mmio = sorted({v for n in seen for v in inv[n]["mmio"]})
    print(f"reachable: {len(seen)} of {len(inv)} functions, {size} of {total} bytes")
    print(f"ROM-table slots used: {len(slots)} ({len(rom_slots)} served by ROM, "
          f"{len(lib_slots)} replaced by the library)")
    print(f"table slots the library replaces in total: {len(replaced)}")
    print(f"outside calls: {' '.join(sorted(outside))}")
    print(f"internal-I2C blocks (block,host): {' '.join(f'(0x{b:02x},{h})' for b, h in i2c)}")
    print(f"distinct peripheral addresses in literals: {len(mmio)}")
    print(f"unresolved indirect calls in the set: {unresolved}")
    if args.names:
        for n in sorted(seen, key=lambda n: inv[n]["addr"]):
            print(f"  0x{inv[n]['addr']:08x} {inv[n]['size']:5d} {n}")


if __name__ == "__main__":
    main()
