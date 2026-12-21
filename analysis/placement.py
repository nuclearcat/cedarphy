#!/usr/bin/env python3
"""Where does the original library ask for its code and data to be put?

Reads the section headers and symbol tables of the archive members
(unpacked by extract.py) and lists, per kind of input section, the
functions and variables in it, by address in the reference ELF. The
kinds matter to a firmware link: ESP-IDF's linker fragments send
".phyiram*" sections of the library to RAM or flash by configuration,
".iram1*" always to RAM, everything else of the library's code to
flash, and all of its data, constants included, to RAM
(components/esp_phy/linker.lf).

  analysis/placement.py [--names] [esp32]

--names prints link names beside the addresses (analysis output: do
not copy private names from it). Without it only addresses, sizes and
the symbol's binding (global or local) are printed.
"""

import argparse
import collections
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402


def kind(section):
    for k in (".phyiram", ".iram1", ".dram1", ".rodata", ".data", ".bss", ".literal", ".text"):
        if section == k or section.startswith(k + "."):
            return k
    return section


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("target", nargs="?", default="esp32")
    ap.add_argument("--names", action="store_true")
    args = ap.parse_args()
    t = args.target
    ref = env.ref_dir(t)
    addr = {}
    with open(os.path.join(ref, "symbols.txt")) as f:
        for line in f:
            p = line.split()
            if len(p) == 4:
                addr.setdefault(p[3], []).append((int(p[0], 16), int(p[1], 16), p[2]))
    rows = collections.defaultdict(list)
    sizes = collections.Counter()
    for obj in sorted(glob.glob(os.path.join(ref, "obj", "*.o"))):
        sec = {}
        for line in env.run(t, "readelf", "-SW", obj).splitlines():
            m = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)\s+(\S+)\s+\S+\s+\S+\s+(\S+)", line)
            if m:
                sec[int(m.group(1))] = m.group(2)
                if m.group(3) in ("PROGBITS", "NOBITS"):
                    sizes[kind(m.group(2))] += int(m.group(4), 16)
        for line in env.run(t, "readelf", "-sW", obj).splitlines():
            p = line.split()
            if len(p) == 8 and p[3] in ("FUNC", "OBJECT") and p[6] != "UND":
                where = "COMMON" if p[6] == "COM" else kind(sec.get(int(p[6]), "?"))
                hits = addr.get(p[7], [])
                a = hits[0][0] if len(hits) == 1 else None
                rows[(where, p[3])].append((a if a is not None else -1, int(p[2]), p[4], p[7]))
    for (where, typ), items in sorted(rows.items()):
        total = sum(i[1] for i in items)
        print(f"{where} {typ}: {len(items)} symbols, {total} bytes")
        for a, size, bind, name in sorted(items):
            at = f"{a:#010x}" if a >= 0 else "(several)"
            print(f"  {at} {size:5d} {bind.lower():6s}" + (f" {name}" if args.names else ""))
    print("section bytes by kind: " + ", ".join(f"{k} {v}" for k, v in sorted(sizes.items())
                                                if not k.startswith(".debug") and not k.startswith(".xt")
                                                and not k.startswith(".rela") and k not in (".comment", ".symtab", ".strtab", ".shstrtab")))


if __name__ == "__main__":
    main()
