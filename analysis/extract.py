#!/usr/bin/env python3
"""Unpack the original libphy.a and produce reference listings.

Writes to build/ref/<target>/ :
  obj/*.o        archive members
  libphy.elf     all members linked at ESP32-like addresses, ROM symbols
                 resolved from the esp_rom linker scripts
  libphy.dis     disassembly of libphy.elf
  symbols.txt    nm -S -n of libphy.elf
  externals.txt  symbols the library needs that neither it nor ROM provide

The linked ELF is only for reading and for tools (gdb, objdump); addresses
of non-ROM externals are placeholders.
"""

import argparse
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402

# Placement used for the reference link. Regions mirror the ESP32 memory map
# so that calls and literals stay in range; exact addresses are arbitrary.
LINK_LD = """
MEMORY {
  iram (rx) : ORIGIN = 0x40080000, LENGTH = 0x18000
  stub (rx) : ORIGIN = 0x40098000, LENGTH = 0x08000
  irom (rx) : ORIGIN = 0x400d0000, LENGTH = 0x100000
  dram (rw) : ORIGIN = 0x3ffb0000, LENGTH = 0x20000
  drom (r)  : ORIGIN = 0x3f400000, LENGTH = 0x100000
}
SECTIONS {
  .iram   : { *(.iram1 .iram1.* .phyiram .phyiram.*) } > iram
  .text   : { *(.literal .literal.* .text .text.*) } > irom
  .rodata : { *(.rodata .rodata.*) } > drom
  .data   : { *(.data .data.* .dram1 .dram1.*) } > dram
  .bss    : { *(.bss .bss.* COMMON) } > dram
}
"""

STUB_BASE = 0x40098000


def rom_symbols(target):
    syms = {}
    d = env.rom_ld_dir(target)
    for name in sorted(os.listdir(d)):
        if not name.endswith(".ld"):
            continue
        with open(os.path.join(d, name)) as f:
            for m in re.finditer(r"^\s*(?:PROVIDE\s*\(\s*)?(\w+)\s*=\s*(0x[0-9a-fA-F]+)", f.read(), re.M):
                syms.setdefault(m.group(1), int(m.group(2), 16))
    return syms


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("target", nargs="?", default="esp32", choices=sorted(env.TRIPLES))
    ap.add_argument("--pin", action="store_true", help="record the library hash in ref/<target>/")
    args = ap.parse_args()
    t = args.target

    lib = env.blob(t)
    actual, expected = env.check_pin(t)
    if args.pin:
        pin_dir = os.path.join(env.REPO, "ref", t)
        os.makedirs(pin_dir, exist_ok=True)
        with open(os.path.join(pin_dir, "libphy.a.sha256"), "w") as f:
            f.write(f"{actual}  libphy.a\n")
        print(f"pinned {actual}")
    elif expected is None:
        print("warning: no pinned hash; run with --pin", file=sys.stderr)
    elif actual != expected:
        raise SystemExit(
            f"libphy.a hash mismatch\n  have     {actual}\n  expected {expected}\n"
            "The docs in this repo describe the pinned version."
        )

    out = env.ref_dir(t)
    obj = os.path.join(out, "obj")
    shutil.rmtree(obj, ignore_errors=True)
    os.makedirs(obj)
    cwd = os.getcwd()
    os.chdir(obj)
    try:
        env.run(t, "ar", "x", lib)
    finally:
        os.chdir(cwd)
    members = sorted(os.listdir(obj))

    # Externals: undefined in the archive as a whole.
    defined, undefined = set(), set()
    for line in env.run(t, "nm", lib).splitlines():
        m = re.match(r"^([0-9a-f]+)?\s+([A-Za-z])\s+(\S+)$", line)
        if not m:
            continue
        (undefined if m.group(2) == "U" else defined).add(m.group(3))
    external = sorted(undefined - defined)
    rom = rom_symbols(t)
    from_rom = [s for s in external if s in rom]
    stubs = [s for s in external if s not in rom]

    with open(os.path.join(out, "externals.txt"), "w") as f:
        f.write("# resolved by ROM linker scripts\n")
        for s in from_rom:
            f.write(f"rom  0x{rom[s]:08x} {s}\n")
        f.write("# must be provided by the rest of the firmware\n")
        for s in stubs:
            f.write(f"ext  {s}\n")

    link_ld = os.path.join(out, "link.ld")
    with open(link_ld, "w") as f:
        f.write(LINK_LD)
        for s in from_rom:
            f.write(f"{s} = 0x{rom[s]:08x};\n")
        for i, s in enumerate(stubs):
            f.write(f"{s} = 0x{STUB_BASE + 16 * i:08x};\n")

    elf = os.path.join(out, "libphy.elf")
    env.run(t, "ld", "-o", elf, "-T", link_ld, "--whole-archive", lib,
            "--no-whole-archive", "-e", "0", "--no-relax")

    with open(os.path.join(out, "libphy.dis"), "w") as f:
        f.write(env.run(t, "objdump", "-d", elf))
    with open(os.path.join(out, "symbols.txt"), "w") as f:
        f.write(env.run(t, "nm", "-S", "-n", elf))

    print(f"{t}: {len(members)} objects, {len(from_rom)} ROM externals, "
          f"{len(stubs)} other externals -> {os.path.relpath(out, env.REPO)}")


if __name__ == "__main__":
    main()
