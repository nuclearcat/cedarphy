"""The reference machine: original library + ROM on a modelled ESP32.

Loads the reference ELF and the PHY part of the ROM into the
interpreter, installs hooks for the firmware functions the library
imports and for the internal-I2C accessors, and records every
peripheral access as a trace.

The peripheral model is deliberately dumb: a register returns the last
value written, or a value derived from its address and a seed if never
written. A few registers have just enough behaviour for the code to make
progress (see Peripherals). The same model is meant to be driven by the
reimplementation, so that the two traces can be compared.

Everything here executes or describes the original; output is analysis
material.
"""

import glob
import hashlib
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402
from emu.xtensa import Cpu, Memory, load_elf, M32  # noqa: E402

MMIO = ((0x3FF00000, 0x3FF80000), (0x60000000, 0x60040000))
ROM_PHY = (0x40002F00, 0x40006800)   # PHY code in ROM
FSW, MRD, MWR, FST = 0x3FF4E0C4, 0x3FF4E0C0, 0x3FF4E148, 0x3FF4E168
USEC = 0x60033C00                    # free-running microsecond counter (MAC block)


class Peripherals:
    """Register store with a trace. See module docstring."""

    def __init__(self, seed):
        self.seed = seed
        self.regs = {}
        self.freq_mem = {}
        self.i2c = {}
        self.trace = []
        self.fixed = {}       # addr -> (mask, value) forced on reads
        self.usec = self._default("reg", USEC)   # advances on reads and delays

    def _default(self, kind, key):
        h = hashlib.sha256(f"{self.seed}:{kind}:{key}".encode()).digest()
        return struct.unpack("<I", h[:4])[0]

    # memory-mapped registers
    def read(self, addr, size=4):
        if addr == USEC:
            self.usec = (self.usec + 9) & M32      # time passes between reads
            v = self.usec
        elif addr == MRD:
            idx = self.regs.get(FSW, 0) & 0xFF
            v = self.freq_mem.get(idx)
            if v is None:
                v = self._default("fmem", idx)
        else:
            v = self.regs.get(addr)
            if v is None:
                v = self._default("reg", addr)
            if addr == FST:
                v &= 0x7FFFFFFF            # never busy
            elif addr == FSW:
                # a started retune completes at once
                v = (v | 0x80000000) if v & 0x100 else (v & 0x7FFFFFFF)
        if addr in self.fixed:
            m, val = self.fixed[addr]
            v = (v & ~m) | (val & m)
        self.trace.append(("R", addr, v))
        return v

    def write(self, addr, size, v):
        if size != 4:
            self.trace.append(("W%d" % size, addr, v))
        else:
            self.trace.append(("W", addr, v))
        if addr == FSW:
            old = self.regs.get(FSW, 0)
            if (v & 0x200) and not (old & 0x200):
                self.freq_mem[v & 0xFF] = self.regs.get(MWR, 0)
        self.regs[addr] = v

    # internal I2C
    def i2c_read(self, block, host, reg):
        key = (block, host, reg)
        v = self.i2c.get(key)
        if v is None:
            v = self._default("i2c", key) & 0xFF
        self.trace.append(("IR", key, v))
        return v

    def i2c_write(self, block, host, reg, data):
        self.trace.append(("IW", (block, host, reg), data & 0xFF))
        self.i2c[(block, host, reg)] = data & 0xFF


def format_trace(trace):
    out = []
    for kind, a, v in trace:
        if kind in ("IR", "IW"):
            out.append(f"{kind} {a[0]:02x}.{a[1]}.{a[2]:02x} {v:02x}")
        elif kind == "D":
            out.append(f"D  {v}")
        elif kind == "C":
            out.append(f"C  {a} {v}")
        else:
            out.append(f"{kind:<2} {a:08x} {v:08x}")
    return "\n".join(out)


class Machine:
    def __init__(self, target="esp32", seed=0, rom_rev="0"):
        self.target = target
        ref = env.ref_dir(target)
        self.per = Peripherals(seed)
        self.mem = Memory()
        for lo, hi in MMIO:
            self.mem.add_hook(lo, hi, self.per.read, self.per.write)
        self.cpu = Cpu(self.mem)

        root = os.environ.get("IDF_TOOLS_PATH") or os.path.expanduser("~/.espressif")
        rom = sorted(glob.glob(os.path.join(root, "tools", "esp-rom-elfs", "*", f"{target}_rev{rom_rev}_rom.elf")))[-1]
        load_elf(self.mem, rom)
        self.cpu.load_disassembly(env.run(target, "objdump", "-d", rom,
                                          f"--start-address={ROM_PHY[0]:#x}", f"--stop-address={ROM_PHY[1]:#x}"))
        rom_syms = dict(self.cpu.symbols)
        elf = os.path.join(ref, "libphy.elf")
        load_elf(self.mem, elf)
        with open(os.path.join(ref, "libphy.dis")) as f:
            self.cpu.symbols = {}
            self.cpu.load_disassembly(f.read())
        self.lib_syms = dict(self.cpu.symbols)
        self.cpu.symbols.update({k: v for k, v in rom_syms.items() if k not in self.cpu.symbols})
        # addresses of all symbols, including data and externals
        self.addr = {}
        for line in env.run(target, "nm", elf).splitlines():
            p = line.split()
            if len(p) == 3:
                self.addr[p[2]] = int(p[0], 16)
        self.sections = {}
        for line in env.run(target, "readelf", "-SW", elf).splitlines():
            p = line.replace("[", " ").replace("]", " ").split()
            if len(p) > 5 and p[1] in (".data", ".bss"):
                self.sections[p[1]] = (int(p[3], 16), int(p[5], 16))
        self._hooks()

    # -- hooks ---------------------------------------------------------

    def _hooks(self):
        c, per, t = self.cpu, self.per, self.per.trace

        def ext(name, fn):
            c.func_hooks[self.addr[name]] = fn

        ext("esp_dport_access_reg_read", lambda cpu, a: self.mem.read(a[0], 4))
        def delay(cpu, a):
            t.append(("D", None, a[0]))
            per.usec = (per.usec + a[0]) & M32

        ext("ets_delay_us", delay)
        ext("phy_enter_critical", lambda cpu, a: 0)
        ext("phy_exit_critical", lambda cpu, a: 0)
        ext("phy_printf", lambda cpu, a: 0)
        ext("rtc_get_xtal", lambda cpu, a: 40)
        ext("temprature_sens_read", lambda cpu, a: 128)
        ext("memcpy", self._memcpy)

        # compiler runtime in ROM: soft float and 64-bit division
        def dbl(lo, hi):
            return struct.unpack("<d", struct.pack("<II", lo, hi))[0]

        def undbl(v):
            return struct.unpack("<II", struct.pack("<d", v))

        def flt(w):
            return struct.unpack("<f", struct.pack("<I", w))[0]

        def unflt(v):
            return struct.unpack("<I", struct.pack("<f", v))[0]

        def divdi3(cpu, a):
            n = (a[1] << 32 | a[0])
            d = (a[3] << 32 | a[2])
            n = n - (1 << 64) if n >> 63 else n
            d = d - (1 << 64) if d >> 63 else d
            q = abs(n) // abs(d)
            q = -q if (n < 0) != (d < 0) else q
            return (q & M32, (q >> 32) & M32)

        ext("__floatunsidf", lambda cpu, a: undbl(float(a[0])))
        ext("__divdf3", lambda cpu, a: undbl(dbl(a[0], a[1]) / dbl(a[2], a[3])))
        ext("__truncdfsf2", lambda cpu, a: unflt(dbl(a[0], a[1])))
        ext("__divsf3", lambda cpu, a: unflt(flt(a[0]) / flt(a[1])))
        ext("__divdi3", divdi3)

        def rd(cpu, a):
            return per.i2c_read(a[0] & 0xFF, a[1] & 0xFF, a[2] & 0xFF)

        def wr(cpu, a):
            per.i2c_write(a[0] & 0xFF, a[1] & 0xFF, a[2] & 0xFF, a[3])

        def rd_mask(cpu, a):
            msb, lsb = a[3] & 0xFF, a[4] & 0xFF
            v = per.i2c_read(a[0] & 0xFF, a[1] & 0xFF, a[2] & 0xFF)
            return (v >> lsb) & ((1 << (msb - lsb + 1)) - 1)

        def wr_mask(cpu, a):
            msb, lsb = a[3] & 0xFF, a[4] & 0xFF
            mask = ((1 << (msb - lsb + 1)) - 1) << lsb
            old = per.i2c_read(a[0] & 0xFF, a[1] & 0xFF, a[2] & 0xFF)
            per.i2c_write(a[0] & 0xFF, a[1] & 0xFF, a[2] & 0xFF, (old & ~mask) | ((a[5] << lsb) & mask))

        for name, fn in (("rom_i2c_readReg", rd), ("rom_i2c_writeReg", wr),
                         ("rom_i2c_readReg_Mask", rd_mask), ("rom_i2c_writeReg_Mask", wr_mask)):
            c.func_hooks[c.symbols[name]] = fn

    def _memcpy(self, cpu, a):
        for i in range(a[2]):
            self.mem.write(a[0] + i, 1, self.mem.read(a[1] + i, 1))
        return a[0]

    # -- state ---------------------------------------------------------

    def randomise_state(self, seed):
        """Fill the library's variables with seed-derived bytes."""
        for name, (addr, size) in self.sections.items():
            if name == ".bss":
                data = hashlib.shake_256(f"{seed}:{name}".encode()).digest(size)
                self.mem.load(addr, data)

    def poke(self, addr, data):
        self.mem.load(addr, bytes(data))

    def install_rom_table(self):
        """Run the library routine that fetches the ROM table and installs
        its replacements (found as the function with the most table stores)."""
        with open(os.path.join(env.ref_dir(self.target), "inventory.json")) as f:
            inv = json.load(f)
        best = max(inv, key=lambda e: len(e["table_stores"]))
        self.cpu.call(best["addr"])

    def call(self, name, *args):
        return self.cpu.call(name, *args)
