#!/usr/bin/env python3
"""Which library symbols does a real firmware build use?

Given an ESP-IDF build directory (containing <project>.map and
<project>.elf) for the pinned target, lists

  - every symbol defined by libphy.a that some other linked object
    imports, with the importing objects;
  - how many of the library's functions survive section garbage
    collection in the final image.

The first list is the interface a replacement must export for that
firmware. Output is printed; redirect it under build/ if you keep it.
"""

import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build_dir")
    ap.add_argument("--target", default="esp32", choices=sorted(env.TRIPLES))
    args = ap.parse_args()
    t, bd = args.target, os.path.abspath(args.build_dir)

    maps = glob.glob(os.path.join(bd, "*.map"))
    if len(maps) != 1:
        raise SystemExit(f"expected one .map file in {bd}")
    with open(maps[0], errors="replace") as f:
        mapf = f.read()
    elf = maps[0][:-4] + ".elf"

    defined, functions = set(), set()
    for line in env.run(t, "nm", env.blob(t)).splitlines():
        p = line.split()
        if len(p) == 3 and p[1] in "TDBRCW":
            defined.add(p[2])
        if len(p) == 3 and p[1] in "Tt":
            functions.add(p[2])

    linked = set()
    for m in re.finditer(r"^\s*\S*?\s+0x[0-9a-f]+\s+0x[0-9a-f]+\s+(\S+\.a)\((\S+?)\)$", mapf, re.M):
        linked.add((os.path.basename(m.group(1)), m.group(2)))

    users = {}
    for lib in sorted(set(re.findall(r"^LOAD (\S+\.a)$", mapf, re.M))):
        path = lib if os.path.isabs(lib) else os.path.join(bd, lib)
        base = os.path.basename(path)
        if base == "libphy.a" or not os.path.exists(path):
            continue
        member = None
        for line in env.run(t, "nm", path, check=False).splitlines():
            if line.endswith(":"):
                member = line[:-1]
                continue
            p = line.split()
            if len(p) == 2 and p[0] == "U" and p[1] in defined and (base, member) in linked:
                users.setdefault(p[1], set()).add(f"{base}({member})")

    in_elf = set()
    for line in env.run(t, "nm", elf).splitlines():
        p = line.split()
        if len(p) == 3:
            in_elf.add(p[2])

    print(f"{len(users)} library symbols imported by other linked objects:")
    for s in sorted(users, key=lambda s: (sorted(users[s])[0], s)):
        print(f"  {s:28s} {' '.join(sorted(users[s]))}")
    print(f"{len(functions & in_elf)} of {len(functions)} library functions are in the final image")


if __name__ == "__main__":
    main()
