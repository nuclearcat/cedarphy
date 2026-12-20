"""Our code as Xtensa instructions, and reports on the time axis.

compare.py normally runs the reimplementation as host code in a shared
library. With --xt it runs it the way the original runs: build() here
compiles src/ for the ESP32 with the Xtensa toolchain (windowed ABI,
-Os, -mlongcalls, the flag family ESP-IDF uses), adds the hardware
layer analysis/emu/xt_hal.c, links the result at addresses the
reference image and the ROM do not use, and disassembles it with
objdump. Image.load() puts it into a Machine beside the original, so
that one interpreter executes both and our entry points call the ROM,
and in hybrid arrangements the original's routines, as code.

What our code imports is resolved, in this order, to
  - the address the reference image has for the same import (the
    firmware functions the original imports, which machine.py replaces
    by Python functions, the compiler's helpers in the ROM, and the
    pointer to the ROM function table);
  - the address the ROM linker scripts of ESP-IDF give (memset);
  - a new address in an unused range, for the harness to hook: the
    hooks of src/cedar_hooks.h and the table install.

The time axis itself is machine.py's (CLOCK, Machine.now()); here are
the reports compare.py prints from two runs with time stamps:
timing_report() and the access patterns of --elapsed.

Output goes to build/xt/ and is not committed; the disassembly there is
of our own code.
"""

import atexit
import collections
import glob
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402
from emu.machine import HOOK_COST, I2C_MASTERS, format_trace  # noqa: E402

OUT = os.path.join(env.REPO, "build", "xt")
HAL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "xt_hal.c")
# Where our image goes. The reference link (extract.py) has code at
# 0x4008xxxx and 0x400dxxxx, placeholders at 0x40098000, data at
# 0x3ffbxxxx and constants at 0x3f40xxxx; compare.py keeps buffers at
# 0x3ffc0000 and 0x3ffd0000..0x3ffd1fff and the stack below 0x3ffe8000.
# Code must stay in 0x40000000..0x7fffffff: a windowed return address
# keeps only the low 30 bits.
TEXT, RODATA, DATA, STUBS = 0x40200000, 0x3F500000, 0x3FFD8000, 0x400A0000
LINK_LD = f"""
MEMORY {{
  xtext (rx) : ORIGIN = {TEXT:#x}, LENGTH = 0x100000
  xrodata (r) : ORIGIN = {RODATA:#x}, LENGTH = 0x100000
  xdata (rw) : ORIGIN = {DATA:#x}, LENGTH = 0x8000
}}
SECTIONS {{
  .text   : {{ *(.literal .literal.* .text .text.*) }} > xtext
  .rodata : {{ *(.rodata .rodata.*) }} > xrodata
  .data   : {{ *(.data .data.*) }} > xdata
  .bss    : {{ *(.bss .bss.* COMMON) }} > xdata
}}
"""
# ESP-IDF v6.1.1 compiles a component with these (its toolchain file
# and project flags), apart from warnings and debug options. The
# optimisation level is the caller's: -Os by default, -Og is what a
# debug configuration of ESP-IDF uses.
CFLAGS = ["-std=gnu17", "-mlongcalls", "-ffunction-sections", "-fdata-sections", "-fstrict-volatile-bitfields",
          "-fno-jump-tables", "-fno-tree-switch-conversion", "-fno-builtin-memcpy", "-fno-builtin-memset",
          "-fno-builtin-bzero", "-Wall"]
# Imports that are taken from the reference image although the ROM
# linker scripts or externals.txt do not list them.
FROM_REFERENCE = ("g_phyFuns",)


class Image:
    """A linked build of src/ for the ESP32. syms: our symbols; imports:
    names resolved to an address of the reference image or the ROM;
    stubs: names given a new address, to be hooked."""

    def __init__(self, elf, dis, syms, imports, stubs, flags):
        self.elf, self.dis, self.syms, self.imports, self.stubs, self.flags = elf, dis, syms, imports, stubs, flags

    def load(self, machine, flash=True):
        """Put the image into a Machine. flash: our code counts as
        running from flash on the time axis (False: from RAM)."""
        machine.load_image(self.elf, self.dis, flash)
        cpu, mem = machine.cpu, machine.mem

        def memset(cpu_, a):
            for i in range(a[2]):
                mem.write(a[0] + i, 1, a[1])
            return a[0]

        def missing(name):
            def hook(cpu_, a):
                raise RuntimeError(f"our code called '{name}', which the emulator has no model for")
            return hook

        for name, addr in self.imports.items():
            if name == "memset":
                cpu.func_hooks[addr] = machine.costed(name, memset)
            cpu.names.setdefault(addr, name)
        for name, addr in self.stubs.items():
            cpu.func_hooks[addr] = missing(name)
            cpu.names.setdefault(addr, name)
        machine._starts = None

    def contains(self, pc):
        return TEXT <= pc < TEXT + 0x100000


def _nm(path):
    out = {}
    for line in env.run("esp32", "nm", path).splitlines():
        p = line.split()
        if len(p) == 3:
            out[p[2]] = int(p[0], 16)
    return out


def build(src, defines=(), opt="-Os", target="esp32"):
    """Compile and link src/*.c and the emulator's hardware layer for
    the ESP32. defines: macros of src/cedar_hooks.h, as for the host
    build. Returns an Image; the files are in build/xt/<name>/, where
    the name says how it was built."""
    from extract import rom_symbols

    tag = opt.lstrip("-") + "".join("-" + d[len("CEDAR_USE_HOOK_"):].lower() for d in defines)
    work = os.path.join(OUT, f"{tag}.{os.getpid()}")       # several comparisons may build at once
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    atexit.register(shutil.rmtree, work, True)
    gcc = env.tool(target, "gcc")
    flags = [opt, *CFLAGS, *(f"-D{d}" for d in defines)]
    jobs, objs = [], []
    for c in sorted(glob.glob(os.path.join(src, "*.c"))) + [HAL]:
        obj = os.path.join(work, os.path.basename(c)[:-2] + ".o")
        objs.append(obj)
        jobs.append((c, subprocess.Popen([gcc, *flags, "-I", src, "-c", c, "-o", obj],
                                         stderr=subprocess.PIPE, text=True)))
    for c, job in jobs:
        err = job.communicate()[1]
        if job.returncode:
            raise SystemExit(f"{os.path.basename(gcc)} failed on {c}:\n{err}")

    defined, undefined = set(), set()
    for line in env.run(target, "nm", *objs).splitlines():
        m = re.match(r"^([0-9a-f]+)?\s+([A-Za-z])\s+(\S+)$", line)
        if m:
            (undefined if m.group(2) == "U" else defined).add(m.group(3))
    ref = env.ref_dir(target)
    ref_addr = _nm(os.path.join(ref, "libphy.elf"))
    with open(os.path.join(ref, "externals.txt")) as f:
        shared = {line.split()[-1] for line in f if line.strip() and not line.startswith("#")}
    shared.update(FROM_REFERENCE)
    rom = rom_symbols(target)
    imports, stubs = {}, {}
    for name in sorted(undefined - defined):
        if name in shared and name in ref_addr:
            imports[name] = ref_addr[name]
        elif name in rom:
            imports[name] = rom[name]
        else:
            stubs[name] = STUBS + 16 * len(stubs)
    link_ld = os.path.join(work, "link.ld")
    with open(link_ld, "w") as f:
        f.write(LINK_LD)
        for name, addr in {**imports, **stubs}.items():
            f.write(f"{name} = {addr:#010x};\n")
    elf = os.path.join(work, "cedar.elf")
    libgcc = subprocess.run([gcc, "-mlongcalls", "-print-libgcc-file-name"], capture_output=True, text=True,
                            check=True).stdout.strip()
    env.run(target, "ld", "-o", elf, "-T", link_ld, *objs, libgcc, "-e", "0")
    dis = env.run(target, "objdump", "-d", elf)
    with open(os.path.join(work, "cedar.dis"), "w") as f:
        f.write(dis)
    syms = {k: v for k, v in _nm(elf).items() if k not in imports and k not in stubs}
    # a copy that stays, for reading
    keep = os.path.join(OUT, tag)
    try:
        os.makedirs(keep, exist_ok=True)
        for name in ("cedar.elf", "cedar.dis", "link.ld"):
            shutil.copyfile(os.path.join(work, name), os.path.join(keep, name))
    except OSError:
        pass
    return Image(elf, dis, syms, imports, stubs, flags)


# -- access patterns ---------------------------------------------------

_PATTERN = """an access pattern is KIND:WHERE[:VALUE[/MASK]][#N]: R, W (register, address in hex), IR, IW
(internal I2C, block.host.register in hex, e.g. IW:6a.2.04) or D (a delay; D:100 is one of 100 us). #N
picks the N-th match (default 1). An I2C pattern also matches the access made through a master's command
word (model option i2c), where a value can be given for IW only."""


class Pattern:
    def __init__(self, text):
        self.text = text
        body, _, nth = text.partition("#")
        self.nth = int(nth) if nth else 1
        p = body.split(":")
        self.kind = p[0].upper()
        try:
            if self.kind not in ("R", "W", "IR", "IW", "D") or self.nth < 1:
                raise ValueError
            self.value = self.mask = None
            value = p[2] if len(p) > 2 else None
            if self.kind == "D":
                self.where, value = None, (p[1] if len(p) > 1 else None)
            elif self.kind in ("IR", "IW"):
                self.where = tuple(int(x, 16) for x in p[1].split("."))
                if len(self.where) != 3:
                    raise ValueError
            else:
                self.where = int(p[1], 16)
            if value:
                v, _, m = value.partition("/")
                self.value = int(v, 0)
                self.mask = int(m, 0) if m else 0xFFFFFFFF
        except (ValueError, IndexError):
            raise SystemExit(f"'{text}': {_PATTERN}")

    def _value_ok(self, v):
        return self.value is None or (v & self.mask) == (self.value & self.mask)

    def matches(self, entry):
        kind, a, v = entry
        if self.kind == "D":
            return kind == "D" and (self.value is None or v == self.value)
        if kind == self.kind and a == self.where:
            return self._value_ok(v)
        if self.kind in ("IR", "IW") and kind == "W" and a in I2C_MASTERS:
            block, host, reg = self.where
            if (a - I2C_MASTERS[0]) // 4 == host and v & 0xFF == block and (v >> 8) & 0xFF == reg \
                    and bool(v >> 24 & 1) == (self.kind == "IW"):
                return self.kind == "IR" or self._value_ok((v >> 16) & 0xFF)
        return False

    def find(self, trace, start=0):
        """Index of the N-th match at or after 'start', or None."""
        left = self.nth
        for i in range(start, len(trace)):
            if self.matches(trace[i]):
                left -= 1
                if not left:
                    return i
        return None


def parse_elapsed(text):
    """'FROM..TO' -> two Patterns. TO is looked for after FROM."""
    a, sep, b = text.partition("..")
    if not sep or not a or not b:
        raise SystemExit(f"--elapsed '{text}': give FROM..TO; {_PATTERN}")
    return Pattern(a), Pattern(b)


# -- reports -----------------------------------------------------------

def _one(entry):
    return format_trace([entry])


WHOLE = ("entry point alone", "whole call")


def timing_report(seed, names, a, b, top=10, elapsed=(), out=print):
    """a, b: runs with .trace, .stamps and .spans (compare.Run). Prints

    - the time of each part. The parts are the spans the second run
      recorded (calls of our calibrations, hooks, the state exchange).
      A part's time on either side is measured between accesses, from
      the first access the part made to the first access after it, so
      that the same stretch of the trace is timed on both sides; code a
      part runs before its first access counts for what came before.
      The last two columns are the second run's own figures for the
      calls themselves. The two "whole" rows are taken at the calls on
      both sides;
    - the requested elapsed times;
    - the 'top' largest differences in the time between consecutive
      accesses, over the part of the traces that is identical."""
    n = next((i for i, (x, y) in enumerate(zip(a.trace, b.trace)) if x != y), min(len(a.trace), len(b.trace)))
    sa, sb = a.stamps, b.stamps
    rows = collections.OrderedDict()
    for label, s0, s1 in b.spans or ():
        if label in WHOLE:
            continue
        row = rows.setdefault(label, [0, 0, 0.0, 0, 0.0, 0, 0.0, 0])
        row[0] += 1
        row[6] += s1[0] - s0[0]
        row[7] += s1[1] - s0[1]
        i0, i1 = s0[5], min(s1[5], n - 1)
        if i0 < i1:
            row[1] += s1[5] - i0
            for k, s in ((2, sa), (4, sb)):
                row[k] += s[i1][0] - s[i0][0]
                row[k + 1] += s[i1][1] - s[i0][1]
    out(f"seed {seed}: time per part ({names[0]} | {names[1]}, between the same accesses: instructions, us; "
        f"then {names[1]} by its calls)")
    out(f"  {'part':<18} {'calls':>5} {'accesses':>8} | {'instr':>9} {'us':>10} | {'instr':>9} {'us':>10} {'diff us':>9}"
        f" | {'instr':>9} {'us':>10}")
    for label, r in rows.items():
        between = (f"{r[3]:9d} {r[2]:10.1f} | {r[5]:9d} {r[4]:10.1f} {r[4] - r[2]:+9.1f}" if r[1]
                   else f"{'':9} {'':10} | {'':9} {'':10} {'':9}")
        out(f"  {label:<18} {r[0]:5d} {r[1]:8d} | {between} | {r[7]:9d} {r[6]:10.1f}")
    whole = [{label: (s1[1] - s0[1], s1[0] - s0[0], s1[2] - s0[2], s1[3] - s0[3], s1[4] - s0[4])
              for label, s0, s1 in run.spans or () if label in WHOLE} for run in (a, b)]
    for label in WHOLE:
        if label in whole[0] and label in whole[1]:
            x, y = whole[0][label], whole[1][label]
            out(f"  {label:<18} {'':5} {'':8} | {x[0]:9d} {x[1]:10.1f} | {y[0]:9d} {y[1]:10.1f} {y[1] - x[1]:+9.1f} |"
                f"   in flash {x[2]} | {y[2]}, I2C {x[3]} | {y[3]}, delays {x[4]} | {y[4]} us")
    for frm, to in elapsed:
        cells = []
        for run in (a, b):
            i = frm.find(run.trace)
            j = to.find(run.trace, i + 1) if i is not None else None
            cells.append(None if j is None else (run.stamps[j][0] - run.stamps[i][0],
                                                 run.stamps[j][1] - run.stamps[i][1], i, j))
        text = ", ".join(f"{name} not found" if c is None
                         else f"{name} {c[0]:.2f} us, {c[1]} instructions (accesses {c[2]}..{c[3]})"
                         for name, c in zip(names, cells))
        diff = f", difference {cells[1][0] - cells[0][0]:+.2f} us" if None not in cells else ""
        out(f"seed {seed}: elapsed {frm.text}..{to.text}: {text}{diff}")
    if not top or n < 2:
        return
    gap = lambda s, i: s[i][0] - s[i - 1][0]
    gaps = sorted(range(1, n), key=lambda i: -abs(gap(sb, i) - gap(sa, i)))[:top]
    out(f"seed {seed}: over {n} identical accesses {names[0]} takes {sa[n - 1][0] - sa[0][0]:.1f} us, "
        f"{names[1]} {sb[n - 1][0] - sb[0][0]:.1f} us; largest differences between consecutive accesses "
        f"(access, {names[0]} us, {names[1]} us, difference):")
    for i in gaps:
        da, db = gap(sa, i), gap(sb, i)
        out(f"  {i:7d}  {_one(a.trace[i - 1]):<24} -> {_one(a.trace[i]):<24} {da:9.2f} {db:9.2f} {db - da:+9.2f}")


def hook_cost_note():
    return ", ".join(f"{k} {v if not callable(v) else 'by size'}" for k, v in HOOK_COST.items())
