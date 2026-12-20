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

Optional model features, all off by default (MODEL_OPTIONS below; the
reasons are in spec/init_overview.md section 7). They are needed to run
the initialisation entry points and change the traces of everything
else, so comparisons that were made without them stay as they were.

Registers nobody set (xtensa.py, "Register windows"): the functions
hooked here run in Python, so what the real ones leave in the
registers is declared per hook in HOOK_RESIDUE, with where each list
comes from. STALE holds the mode and per-hook replacements that every
Machine made afterwards uses (set_stale(); --stale and --residue of
trace_orig.py and compare.py).

Everything here executes or describes the original; output is analysis
material.
"""

import bisect
import glob
import hashlib
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402
from emu.xtensa import Cpu, Memory, Residue, STALE_MODES, load_elf, M32  # noqa: E402

MMIO = ((0x3FF00000, 0x3FF80000), (0x60000000, 0x60040000))
ROM_PHY = (0x40002F00, 0x40006800)   # PHY code in ROM
FSW, MRD, MWR, FST = 0x3FF4E0C4, 0x3FF4E0C0, 0x3FF4E148, 0x3FF4E168
USEC = 0x60033C00                    # free-running microsecond counter (MAC block)
MC, MD = 0x3FF45034, 0x3FF45038      # gain memory control and data (spec/glossary.md)
I2C_MASTERS = range(0x3FF4E000, 0x3FF4E014, 4)   # command word of internal I2C master 'host'
ALIAS = (0x60000000, 0x60040000, 0x3FF40000)     # second bus view of the peripherals

# Bits that waits without a time-out poll (spec/init_overview.md 7,
# "Register behaviour needed to run to completion"): address, mask, value.
FORCED_BITS = (
    [(0x3FF460A0, 1 << 31, 0)]                         # parallel bus force: not busy
    + [(a, 1 << 25, 0) for a in I2C_MASTERS]           # I2C master: not busy
    + [(0x3FF4E050, 7 << 24, 0),                       # detector / supply conversion done
       (0x3FF4E04C, 1 << 24, 1 << 24),                 # TX DC comparator ready
       (0x3FF4607C, 1 << 31, 1 << 31),                 # estimator done
       (0x60033CB8, 3 << 13, 0)]                       # MAC protection idle
)

# name on a command line -> Peripherals keyword
MODEL_OPTIONS = {
    "forced": ("forced_bits", True),     # the six busy/done bits above
    "fold": ("fold_aliases", True),      # 0x6000xxxx stored and traced as 0x3ff4xxxx
    "i2c": ("i2c_master", True),         # I2C through the master command words
    "burst": ("i2c_burst", True),        # hooked accessors, but direct command-word writes land
    "zero": ("defaults", "zero"),        # never-written registers read 0, not seed values
    "volatile": ("volatile_i2c", True),  # four measurement results read differently every time
}
# Internal I2C registers that hold results of the analogue blocks and
# are never written: the synthesiser's capacitor code, its second
# result and its "search finished" bit, and the RC measurement result
# (spec/cal_synth_rc.md 3.3, 4.1). With "volatile" each read of one of
# them gives the next value of a seed-derived sequence.
VOLATILE_I2C = ((0x62, 1, 5), (0x62, 1, 6), (0x62, 1, 7), (0x6A, 2, 5))
INIT_MODEL = "forced,fold,i2c"           # what the initialisation entry points need


# What the functions behind the hooks leave in the registers of their
# own window, besides return address, stack pointer and result
# (xtensa.Residue). The values are not known to the model: a register
# listed here reads as a marker afterwards. Lists marked "read" were
# taken from the instructions of the function; the firmware ones are
# those of ESP-IDF v6.1.1 as compiled for tests/idf_app with its
# default configuration and can differ in another build, which is why
# set_stale() can replace any of them.
_FW = "read in the test firmware (ESP-IDF v6.1.1, default configuration)"
_ROM = "read in the ROM"
_LIBGCC = "assumed from the register use of the compiler's helper: a leaf that works in its low registers"
_CRITICAL = (8, 9, 10, 16, 17, 18, 19, 20, 21, 24, 25, 26, 27, 28, 29, 32, 33, 34, 35, 36, 40, 41, 42, 48, 49)
HOOK_RESIDUE = {
    # a leaf: the value of register 0x3ff40078 goes to a8 and the saved
    # interrupt level to a9. Without the DPORT workaround (single core,
    # or chip revision 3 only) the function is one load and writes neither.
    "esp_dport_access_reg_read": Residue(32, (8, 9), source=_FW),
    # a2 becomes the tick count to wait, a3 the start count; it calls a
    # leaf that returns the cycle counter (CALL8: its a0..a2 are a8..a10)
    "ets_delay_us": Residue(32, (2, 3, 8, 9, 10), source=_ROM),
    # both go on into the operating system's critical section code, three
    # calls deep. The lists are every register that any instruction of the
    # function and of what it calls can write (the assertion paths
    # included), so some are marked that a normal run leaves alone.
    # Registers 22 and 23 are in neither list.
    "phy_enter_critical": Residue(32, _CRITICAL + (11, 12, 13, 14, 15), source=_FW + ", with its callees"),
    "phy_exit_critical": Residue(32, _CRITICAL, source=_FW + ", with its callees"),
    "phy_printf": Residue(80, deep=True, source=_FW + ": calls on into the C library"),
    "rtc_get_xtal": Residue(32, (8, 9), source=_FW),
    # a3..a5 and a8, a10 itself; esp_dport_access_reg_read and ets_delay_us
    # below it (CALL8) write its a10, a11, a16..a18
    "temprature_sens_read": Residue(32, (3, 4, 5, 8, 9, 10, 11, 16, 17, 18), source=_FW),
    "memcpy": Residue(16, (3, 4, 5, 6, 7, 8, 9, 11), source=_ROM + " (a2 is kept: it is the result)"),
    "__divdi3": Residue(32, (4, 5, 8, 9, 10, 11, 12, 13, 14, 15), source=_ROM),
    "__divdf3": Residue(16, (4, 5, 6, 7, 8, 9, 10, 11), source=_ROM),
    "__floatunsidf": Residue(16, (4, 5, 6, 7), source=_LIBGCC),
    "__truncdfsf2": Residue(16, (3, 4, 5, 6, 7), source=_ROM),
    "__divsf3": Residue(16, (3, 4, 5, 6, 7, 8, 9, 10), source=_LIBGCC),
}
# The four internal-I2C accessors of the ROM, when hooked: the real
# ones go on through the ROM table into the library's low-level I2C
# routines, several calls deep. Their residue is not modelled; the
# model option "i2c" runs them as code instead, and is what to use
# when a stale register downstream of an I2C access matters.
I2C_RESIDUE = Residue(32, deep=True, source="not modelled: use the model option i2c to run the accessors as code")

STALE = {"mode": "real", "residue": {}}   # what a new Machine uses; see set_stale()

# The time axis (Machine.now()). An estimate, for comparing the two
# sides of a comparison and for seeing what an access sequence costs;
# not a cycle-accurate model. Time is the sum of
#   - instructions executed outside flash (ROM, code linked for RAM)
#     times "cpi" cycles, at "mhz" MHz;
#   - instructions executed in flash times cpi * "flash";
#   - "miss_us" for every 32-byte line of flash code executed for the
#     first time since the cache model was reset (0: no cache model);
#   - for a function that runs in Python (HOOK_COST), its estimated
#     instruction count, as if it ran from RAM;
#   - programmed delays in full;
#   - "i2c_us" for every internal I2C transaction (a command stored in
#     a master's command word, or one access by a hooked accessor).
# The defaults are nominal, not fitted to a measurement: the CPU clock
# of ESP-IDF's default configuration, a typical average for this core,
# no flash penalty, and no time for an I2C transaction because that
# time is not known (analysis/README.md, step 8). --clock of
# trace_orig.py and compare.py replaces any of them.
CLOCK = {"mhz": 160.0, "cpi": 1.5, "flash": 1.0, "miss_us": 0.0, "i2c_us": 0.0}

# Instructions a function hooked in Python would have cost, roughly.
# Both sides of a comparison call the same hooks, so only a difference
# in how often they are called shows. A callable gets the arguments.
HOOK_COST = {
    "esp_dport_access_reg_read": 20,     # interrupt lock, a dummy bus read, the load, unlock
    "ets_delay_us": 12,                  # besides the delay itself
    "phy_enter_critical": 60,
    "phy_exit_critical": 40,
    "phy_printf": 0,                     # not modelled: both sides print the same
    "rtc_get_xtal": 10,
    "temprature_sens_read": 100,
    # the ROM's two routines, run in the interpreter for 0 to 1312 bytes: within a few
    # instructions of these lines for aligned pointers, up to 17 more for unaligned ones
    "memcpy": lambda a: 16 + 5 * a[2] // 8,
    "memset": lambda a: 16 + 5 * a[2] // 16,
    "__divdi3": 150, "__divdf3": 150, "__floatunsidf": 30, "__truncdfsf2": 40, "__divsf3": 80,
}
I2C_HOOK_COST = 120                      # one of the four ROM accessors, when it is a hook


def set_clock(text):
    """'cpi=1.8,i2c_us=20' -> CLOCK, for every Machine made afterwards."""
    for item in filter(None, (text or "").split(",")):
        key, _, value = item.partition("=")
        if key not in CLOCK:
            raise SystemExit(f"--clock: unknown parameter '{key}'; known: {', '.join(CLOCK)}")
        CLOCK[key] = float(value)


def set_stale(mode="real", residue=()):
    """Choose how registers nobody set are modelled by every Machine made
    from now on. mode: xtensa.STALE_MODES. residue: strings NAME=LIST
    replacing the entry of HOOK_RESIDUE for an imported function, LIST
    being register numbers of its window separated by commas, 'none'
    (writes nothing but its result) or 'deep' (may write everything)."""
    if mode not in STALE_MODES:
        raise SystemExit(f"unknown --stale mode '{mode}'; known: {', '.join(STALE_MODES)}")
    table = {}
    for item in residue:
        name, _, what = item.partition("=")
        if name not in HOOK_RESIDUE:
            raise SystemExit(f"--residue: no hooked function '{name}'; known: {', '.join(HOOK_RESIDUE)}")
        old = HOOK_RESIDUE[name]
        if what == "deep":
            table[name] = Residue(old.frame, deep=True, source="command line")
        else:
            regs = () if what in ("", "none") else tuple(int(k.lstrip("a")) for k in what.split(","))
            table[name] = Residue(old.frame, regs, source="command line")
    STALE["mode"], STALE["residue"] = mode, table


def model_options(text):
    """'forced,fold' -> keyword arguments for Machine / Peripherals."""
    out = {}
    for name in filter(None, (text or "").split(",")):
        if name not in MODEL_OPTIONS:
            raise SystemExit(f"unknown model option '{name}'; known: {', '.join(MODEL_OPTIONS)}")
        key, value = MODEL_OPTIONS[name]
        out[key] = value
    return out


def alias_of(addr):
    """The other bus view of a peripheral address, or None."""
    lo, hi, base = ALIAS
    if lo <= addr < hi:
        return addr - lo + base
    if base <= addr < base + (hi - lo):
        return addr - base + lo
    return None


class Peripherals:
    """Register store with a trace. See module docstring.

    forced_bits: the busy/done bits of FORCED_BITS read as the waits
        need them.
    fold_aliases: an address in 0x60000000..0x6003ffff is turned into
        its 0x3ff4xxxx form before it is stored and traced, so both views
        are one cell. The microsecond counter exists at 0x60033c00 only
        and keeps that address.
    i2c_master: a store to an I2C master command word performs the
        access on the modelled I2C registers (bit 24 set: write; clear:
        the register's value appears in bits [23:16]); bit 25 (busy)
        reads 0. Machine then leaves the ROM accessors unhooked, so the
        library's own low-level routines run and I2C traffic appears in
        the trace as R/W of the command words, not as IR/IW.
    i2c_burst: for use without i2c_master. The four accessors stay
        hooked (IR/IW in the trace), but a write command that the code
        stores straight into a command word also reaches the modelled
        I2C register, so a later IR sees it.
    defaults: "seed" or "zero", what a register, frequency memory word
        or I2C register that was never written reads as.
    volatile_i2c: the I2C registers of VOLATILE_I2C return a new
        seed-derived value at every read (the n-th read of a register
        gives the same value on every machine with the same seed), so
        that capacitor codes differ from frequency to frequency and
        waits end after different numbers of rounds.

    The gain memory is recorded (never read back by the code under
    test): gain_mem[address] is the 64-bit entry, updated per byte lane
    on a store to MC with the strobe (bit 16) set.
    """

    def __init__(self, seed, forced_bits=False, fold_aliases=False, i2c_master=False, i2c_burst=False,
                 defaults="seed", volatile_i2c=False):
        if defaults not in ("seed", "zero"):
            raise ValueError("defaults must be 'seed' or 'zero'")
        self.seed = seed
        self.fold_aliases = fold_aliases
        self.i2c_master = i2c_master
        self.i2c_burst = i2c_burst
        self.volatile = dict.fromkeys(VOLATILE_I2C, 0) if volatile_i2c else {}   # key -> reads so far
        self.defaults = defaults
        self.regs = {}
        self.freq_mem = {}
        self.gain_mem = {}
        self.i2c = {}
        self.trace = []
        self.origins = None   # when a list: one entry per trace entry, from self.where()
        self.where = None
        self.stamps = None    # when a list: one entry per trace entry, from self.clock() (Machine.stamp)
        self.clock = None
        self.delay_us = 0     # programmed delays so far
        self.i2c_count = 0    # internal I2C transactions so far
        self.fixed = {}       # addr -> (mask, value) forced on reads
        if forced_bits:
            for addr, mask, value in FORCED_BITS:
                self.force(addr, mask, value)
        self.usec = self._default("reg", USEC)   # advances on reads and delays

    def _default(self, kind, key):
        if self.defaults == "zero":
            return 0
        h = hashlib.sha256(f"{self.seed}:{kind}:{key}".encode()).digest()
        return struct.unpack("<I", h[:4])[0]

    def force(self, addr, mask, value):
        """Make the masked bits of a register read as 'value', through
        either bus view of it."""
        for a in (addr, alias_of(addr)):
            if a is not None:
                m0, v0 = self.fixed.get(a, (0, 0))
                self.fixed[a] = (m0 | mask, (v0 & ~mask) | (value & mask))

    def record(self, kind, a, v):
        self.trace.append((kind, a, v))
        if self.origins is not None:
            self.origins.append(self.where() if self.where else None)
        if self.stamps is not None:
            self.stamps.append(self.clock())

    def clear_trace(self):
        self.trace.clear()
        if self.origins is not None:
            self.origins.clear()
        if self.stamps is not None:
            self.stamps.clear()

    def model_state(self):
        """What the model holds besides the trace, for comparing two runs."""
        return {"registers": dict(self.regs), "frequency memory": dict(self.freq_mem),
                "gain memory": dict(self.gain_mem), "I2C registers": dict(self.i2c)}

    def _canon(self, addr):
        if self.fold_aliases and ALIAS[0] <= addr < ALIAS[1] and addr != USEC:
            return addr - ALIAS[0] + ALIAS[2]
        return addr

    def _i2c_value(self, key):
        if key in self.volatile:
            self.volatile[key] += 1
            h = hashlib.sha256(f"{self.seed}:volatile:{key}:{self.volatile[key]}".encode()).digest()
            return h[0]
        v = self.i2c.get(key)
        if v is None:
            v = self._default("i2c", key) & 0xFF
        return v

    # memory-mapped registers
    def read(self, addr, size=4):
        addr = self._canon(addr)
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
            elif self.i2c_master and addr in I2C_MASTERS:
                v &= ~(1 << 25)            # a command completes at once
        if addr in self.fixed:
            m, val = self.fixed[addr]
            v = (v & ~m) | (val & m)
        self.record("R", addr, v)
        return v

    def write(self, addr, size, v):
        addr = self._canon(addr)
        if size != 4:
            self.record("W%d" % size, addr, v)
        else:
            self.record("W", addr, v)
        if addr == FSW:
            old = self.regs.get(FSW, 0)
            if (v & 0x200) and not (old & 0x200):
                self.freq_mem[v & 0xFF] = self.regs.get(MWR, 0)
        elif addr == MC and v & 0x10000:
            entry, data = self.gain_mem.get((v >> 8) & 0xFF, 0), self.regs.get(MD, 0)
            for lane in range(8):
                if v >> lane & 1:
                    shift = 8 * lane
                    entry = (entry & ~(0xFF << shift)) | ((data >> (shift & 31) & 0xFF) << shift)
            self.gain_mem[(v >> 8) & 0xFF] = entry
        elif (self.i2c_master or self.i2c_burst) and addr in I2C_MASTERS and size == 4:
            self.i2c_count += 1
            key = (v & 0xFF, (addr - I2C_MASTERS[0]) // 4, (v >> 8) & 0xFF)
            if v & (1 << 24):
                self.i2c[key] = (v >> 16) & 0xFF
            elif self.i2c_master:
                v = (v & 0xFF00FFFF) | (self._i2c_value(key) << 16)
        self.regs[addr] = v

    def delay(self, us):
        self.record("D", None, us)
        self.usec = (self.usec + us) & M32
        self.delay_us += us

    # internal I2C
    def i2c_read(self, block, host, reg):
        key = (block, host, reg)
        v = self._i2c_value(key)
        self.record("IR", key, v)
        self.i2c_count += 1
        return v

    def i2c_write(self, block, host, reg, data):
        self.i2c_count += 1
        self.record("IW", (block, host, reg), data & 0xFF)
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
    def __init__(self, target="esp32", seed=0, rom_rev="0", **model):
        """model: the optional features of Peripherals (forced_bits,
        fold_aliases, i2c_master, i2c_burst, defaults), e.g. from model_options()."""
        self.target = target
        ref = env.ref_dir(target)
        self.per = Peripherals(seed, **model)
        self.mem = Memory()
        for lo, hi in MMIO:
            self.mem.add_hook(lo, hi, self.per.read, self.per.write)
        self.cpu = Cpu(self.mem)
        self.cpu.stale = STALE["mode"]
        self.cpu.junk_seed = seed
        self.cpu.snapshot = self.snapshot
        self.clock = dict(CLOCK)
        self.hook_instr = 0      # estimated instructions of the functions that ran in Python
        if self.clock["miss_us"]:
            self.cpu.flash_lines = set()

        root = os.environ.get("IDF_TOOLS_PATH") or os.path.expanduser("~/.espressif")
        rom = sorted(glob.glob(os.path.join(root, "tools", "esp-rom-elfs", "*", f"{target}_rev{rom_rev}_rom.elf")))[-1]
        load_elf(self.mem, rom)
        self.cpu.load_disassembly(env.run(target, "objdump", "-d", rom,
                                          f"--start-address={ROM_PHY[0]:#x}", f"--stop-address={ROM_PHY[1]:#x}"))
        rom_syms = dict(self.cpu.symbols)
        elf = os.path.join(ref, "libphy.elf")
        load_elf(self.mem, elf)
        self.sections = {}
        # Where the library's code runs from on the chip, by section: the
        # reference link (extract.py) puts the sections the library names
        # for RAM into .iram and all other code into .text, which a
        # firmware places in flash.
        self.flash = []
        for line in env.run(target, "readelf", "-SW", elf).splitlines():
            p = line.replace("[", " ").replace("]", " ").split()
            if len(p) > 5 and p[1] in (".data", ".bss"):
                self.sections[p[1]] = (int(p[3], 16), int(p[5], 16))
            elif len(p) > 5 and p[1] == ".text":
                self.flash.append((int(p[3], 16), int(p[3], 16) + int(p[5], 16)))
        with open(os.path.join(ref, "libphy.dis")) as f:
            self.cpu.symbols = {}
            self.cpu.load_disassembly(f.read(), flash=self.flash)
        self.lib_syms = dict(self.cpu.symbols)
        self.cpu.symbols.update({k: v for k, v in rom_syms.items() if k not in self.cpu.symbols})
        # addresses of all symbols, including data and externals
        self.addr = {}
        for line in env.run(target, "nm", elf).splitlines():
            p = line.split()
            if len(p) == 3:
                self.addr[p[2]] = int(p[0], 16)
        self._hooks()

    # -- hooks ---------------------------------------------------------

    def _hooks(self):
        c, per = self.cpu, self.per

        def ext(name, fn):
            c.func_hooks[self.addr[name]] = self.costed(name, fn)
            c.residue[self.addr[name]] = STALE["residue"].get(name) or HOOK_RESIDUE[name]
            c.names.setdefault(self.addr[name], name)

        ext("esp_dport_access_reg_read", lambda cpu, a: self.mem.read(a[0], 4))
        ext("ets_delay_us", lambda cpu, a: per.delay(a[0]))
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

        if per.i2c_master:
            return      # the ROM accessors and what they call run as code
        for name, fn in (("rom_i2c_readReg", rd), ("rom_i2c_writeReg", wr),
                         ("rom_i2c_readReg_Mask", rd_mask), ("rom_i2c_writeReg_Mask", wr_mask)):
            c.func_hooks[c.symbols[name]] = self.costed(name, fn, I2C_HOOK_COST)
            c.residue[c.symbols[name]] = I2C_RESIDUE

    def costed(self, name, fn, cost=None):
        """fn as a hook that also adds the function's estimated
        instruction count (HOOK_COST) to the time axis."""
        cost = HOOK_COST.get(name, 0) if cost is None else cost
        if not cost:
            return fn

        def hook(cpu, a):
            self.hook_instr += cost(a) if callable(cost) else cost
            return fn(cpu, a)
        return hook

    # -- time ----------------------------------------------------------

    def instructions(self):
        """Instructions executed so far, with the estimates for the
        functions that ran in Python."""
        return self.cpu.steps + self.hook_instr

    def now(self):
        """Estimated time since the machine was made, in microseconds
        (CLOCK says what is counted)."""
        c, k = self.cpu, self.clock
        cycles = (c.steps - c.flash_steps + self.hook_instr + c.flash_steps * k["flash"]) * k["cpi"]
        t = cycles / k["mhz"] + self.per.delay_us + self.per.i2c_count * k["i2c_us"]
        if c.flash_lines is not None:
            t += len(c.flash_lines) * k["miss_us"]
        return t

    def stamp(self):
        """What is recorded with every traced access once track_time()
        was called: time, instructions with estimates, of those in flash."""
        return (self.now(), self.instructions(), self.cpu.flash_steps)

    def snapshot(self):
        """What a timed span records at each end (Cpu.watch): time,
        instructions with estimates, of those in flash, I2C
        transactions, delays, accesses traced."""
        return (self.now(), self.instructions(), self.cpu.flash_steps, self.per.i2c_count,
                self.per.delay_us, len(self.per.trace))

    def track_time(self):
        """Record the time of every traced access from now on (stamp()):
        per.stamps, parallel to per.trace. The cache model, if on,
        starts cold."""
        self.per.stamps = [None] * len(self.per.trace)
        self.per.clock = self.stamp
        if self.cpu.flash_lines is not None:
            self.cpu.flash_lines.clear()

    def load_image(self, elf, disassembly, flash=True):
        """Add a second program to the machine: the sections of 'elf' and
        its objdump text. flash: whether its code counts as running
        from flash on the time axis. Its symbols do not become callable
        by name; the caller keeps their addresses."""
        load_elf(self.mem, elf)
        ranges = []
        if flash:
            for line in env.run(self.target, "readelf", "-SW", elf).splitlines():
                p = line.replace("[", " ").replace("]", " ").split()
                if len(p) > 5 and p[1] == ".text":
                    ranges.append((int(p[3], 16), int(p[3], 16) + int(p[5], 16)))
        self.cpu.load_disassembly(disassembly, flash=ranges, symbols=False)
        self._starts = None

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

    # -- registers nobody set ------------------------------------------

    def track_stale(self):
        """Start recording reads of registers that the reading function
        neither wrote nor was handed (xtensa.py, Cpu.stale_log)."""
        self.cpu.stale_log = {}

    def stale_report(self, clear=True):
        """The recorded reads as lines: where, which register, how often,
        the last value seen, and who had written the register."""
        def fn(pc):
            r = self.function_range(pc)
            return f"{pc:#x} in {r[0]:#x}..{r[1]:#x}" if r else f"{pc:#x}"

        out = []
        for (pc, k), (count, value, writer) in sorted(self.cpu.stale_log.items()):
            who = "nobody since reset" if writer is None else fn(writer) if isinstance(writer, int) else writer
            out.append(f"a{k} read at {fn(pc)}: {count} times, last value {value:#x}, left by {who}")
        if clear:
            self.cpu.stale_log.clear()
        return out

    # -- where an access came from -------------------------------------

    def track_origins(self):
        """Record, with every trace entry, the address of the instruction
        that was executing (for a hooked import: the call to it). The
        list is per.origins, parallel to per.trace."""
        self.per.origins = [None] * len(self.per.trace)
        self.per.where = lambda: self.cpu.pc

    def function_range(self, pc):
        """(first, last) address of the function that contains pc, taken
        from the symbols of the disassembly; None outside the code."""
        if pc is None:
            return None
        if getattr(self, "_starts", None) is None:
            self._starts = sorted(self.cpu.names)
        i = bisect.bisect_right(self._starts, pc) - 1
        if i < 0:
            return None
        lo = self._starts[i]
        hi = self._starts[i + 1] if i + 1 < len(self._starts) else lo + 1
        while hi - 1 not in self.cpu.code and hi > lo + 1:
            hi -= 1     # drop literal pools and padding before the next symbol
        return lo, hi - 1
