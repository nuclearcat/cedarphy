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
Four of them (dcc, det, pbus, est or estloop; CAL_MODEL) give the
comparators, the detector, the bus read-back and the estimator of the
TX and RX calibrations something to measure: Peripherals,
"Calibration models".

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
from emu.xtensa import Cpu, Memory, Residue, STALE_MODES, StaleMemory, load_elf, M32  # noqa: E402

MMIO = ((0x3FF00000, 0x3FF80000), (0x60000000, 0x60040000))
ROM_DATA = (0x3FFAE000, 0x3FFB0000)  # the ROM's own variables
STACK = (0x3FFE0000, 0x3FFE8100)     # where the interpreter's stack is (Cpu.call)
ROM_PHY = (0x40002F00, 0x40006800)   # PHY code in ROM
ROM_TABLE_PTR = 0x3FFAE0C0           # rom_phyFuns, followed by the table g_phyFuns_instance (esp32.rom.ld)
ROM_TABLE_SLOTS = 106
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
    "dcc": ("dc_comparator", True),      # TX DC comparators with a hidden flip point per word
    "det": ("detector", True),           # detector samples follow tone, capacitors and TX I/Q correction
    "pbus": ("pbus_readback", True),     # parallel bus read-back registers show the forced words
    "est": ("estimator", "vary"),        # baseband estimator results differ at every read
    "estloop": ("estimator", "loop"),    # ... and follow the forced DC words and the RX I/Q correction
}
# The options that stand in for the analogue side of the calibrations
# (Peripherals, "Calibration models"); CAL_MODEL is all of them with
# the closed-loop estimator.
CAL_MODEL = "dcc,det,pbus,estloop"
# Internal I2C registers that hold results of the analogue blocks and
# are never written: the synthesiser's capacitor code, its second
# result and its "search finished" bit, and the RC measurement result
# (spec/cal_synth_rc.md 3.3, 4.1). With "volatile" each read of one of
# them gives the next value of a seed-derived sequence.
VOLATILE_I2C = ((0x62, 1, 5), (0x62, 1, 6), (0x62, 1, 7), (0x6A, 2, 5))
INIT_MODEL = "forced,fold,i2c"           # what the initialisation entry points need

# Registers of the calibration models (labels of spec/cal_tx_dc_iq.md 0,
# spec/cal_rx.md 0, spec/cal_tx_power.md 0, spec/init_defaults.md 3).
PF = 0x3FF46094                          # parallel bus force: [5:2] bus, [14:6] value, [16:15] word, bit 1 strobe
DCC = 0x3FF4E04C                         # TX DC comparators: bit 31 for bus 2, bit 30 for bus 3
TONE1, IQC = 0x3FF460B8, 0x3FF450DC      # test tone generator; TX and RX I/Q correction
SD0 = 0x3FF4E080                         # eight detector samples, stored inverted, 12 bits each
EST, ESTI, ESTQ, ESTP = 0x3FF4607C, 0x3FF460DC, 0x3FF460E0, 0x3FF460E4
IQ_WORDS = (0x3FF46080, 0x3FF46084, 0x3FF46088, 0x3FF4608C)   # correlation words of the estimator
# read-back register -> ((bus, word), shift) of each 9-bit word in it (spec/init_defaults.md 3.5)
PBUS_READBACK = {
    0x3FF460A8: (((0, 1), 9), ((1, 1), 0)),
    0x3FF460AC: (((1, 2), 18), ((2, 1), 9), ((2, 2), 0)),
    0x3FF460B0: (((3, 1), 18), ((3, 2), 9), ((4, 1), 0)),
    0x3FF460B4: (((5, 1), 0),),
}
DET_OFFSET = 0x138                       # detector offset the library uses by default, 1/16 dB (spec/cal_data.md 3)


def _signed(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


class Sequence:
    """Seed-derived numbers for one model: the n-th draw is the same on
    every machine with the same seed, whatever the other models did."""

    def __init__(self, seed, name):
        self.key, self.n = f"{seed}:{name}", 0

    def bits(self, k=32):
        self.n += 1
        h = hashlib.sha256(f"{self.key}:{self.n}".encode()).digest()
        return int.from_bytes(h[:8], "little") & ((1 << k) - 1)

    def randint(self, lo, hi):
        return lo + self.bits(48) % (hi - lo + 1)

    def choice(self, items):
        return items[self.bits(32) % len(items)]

    def chance(self, p):
        return self.bits(32) < p * (1 << 32)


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

    Calibration models. The stock model answers a comparator, the
    detector, the estimator and the bus read-back with constants, so
    every search of a calibration walks one fixed path. These options
    give them an analogue side that is simple, deterministic per seed
    and the same on every machine (a hidden value is derived from the
    seed and what it belongs to; noise is the n-th number of a
    seed-derived sequence per model, Sequence). They model what the
    specifications' meaning notes guess, far enough to make searches
    converge, miss and take their other branches; they are not a
    radio. The forced parallel bus words are always tracked (self.pbus,
    from the stores to the force register) for them.

    dc_comparator: bits 31 and 30 of the TX DC comparator register
        (spec/cal_tx_dc_iq.md 0 and 2) say whether the DC word of bus 2
        and of bus 3 that was forced last (word index of the last
        force on bus 2) is above a hidden flip point. There is one
        flip point per bus, word index and baseband gain word; some
        lie outside 0..511, so that a search runs into either end. On
        one seed in four an answer is wrong one time in ten, each bit
        and each read on its own, so that the reads of one comparison
        can differ.
    detector: the eight detector samples (spec/cal_tx_power.md 1.5)
        follow the test tone: its attenuation, the three TX capacitor
        codes (a hidden best setting), a hidden saturation level, and
        noise; with the supply measurement selected they give a hidden
        supply reading. With the special test signals of the TX I/Q
        measurement (spec/cal_tx_dc_iq.md 5) the signal also follows
        the two TX correction fields against a hidden gain and phase
        error, as the meaning notes of that section read the signals,
        so that the correction search converges on the hidden pair.
    pbus_readback: the four read-back registers of the parallel bus
        (spec/init_defaults.md 3.5) show the words that were forced.
    estimator: "vary" or "loop" (spec/cal_rx.md 0 and 2). "vary": the
        three result registers of the baseband estimator and the four
        correlation words give new values at every read, drawn from
        mixtures that sit around the thresholds of the RX
        calibrations. "loop": the two means are a linear function of
        the forced RX DC words (RF and baseband stage, hidden true
        values per RF gain setting and channel and per stage count,
        a hidden loop gain, noise), the power has a hidden floor and
        spread, and the correlation words follow the RX correction
        fields against a hidden mismatch, so that the searches of the
        RX calibrations converge or fail by seed. "loop" is meant to
        be used with pbus_readback.

    The gain memory is recorded (never read back by the code under
    test): gain_mem[address] is the 64-bit entry, updated per byte lane
    on a store to MC with the strobe (bit 16) set.
    """

    def __init__(self, seed, forced_bits=False, fold_aliases=False, i2c_master=False, i2c_burst=False,
                 defaults="seed", volatile_i2c=False, dc_comparator=False, detector=False,
                 pbus_readback=False, estimator=None):
        if defaults not in ("seed", "zero"):
            raise ValueError("defaults must be 'seed' or 'zero'")
        if estimator not in (None, "vary", "loop"):
            raise ValueError("estimator must be 'vary' or 'loop'")
        self.dc_comparator, self.detector = dc_comparator, detector
        self.pbus_readback, self.estimator = pbus_readback, estimator
        self.models = dc_comparator or detector or pbus_readback or bool(estimator)
        self.pbus = {}        # (bus, word) -> value last forced
        self.dc_word = 1      # word index of the last force on bus 2
        self.dc_flip = {}     # (bus, word, baseband gain word) -> hidden flip point
        self.dc_noise = self.dc_seq = None    # chance of a wrong comparator answer, made at the first use
        self.hidden = {}      # hidden values of the estimator model
        self.det = self.est = None            # hidden parameters, made at the first use
        self.est_pair, self.est_mean, self.iq_words = None, [0, 0], None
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
            elif self.models:
                v = self._model_read(addr, v)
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
        if addr == PF and v & 2:
            bus, word = v >> 2 & 0xF, v >> 15 & 3
            self.pbus[bus, word] = v >> 6 & 0x1FF
            if bus == 2:
                self.dc_word = word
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

    # calibration models (class docstring)
    def _peek(self, addr):
        v = self.regs.get(addr)
        return self._default("reg", addr) if v is None else v

    def _model_read(self, addr, v):
        """What a modelled register reads where the plain model reads v."""
        if addr == DCC and self.dc_comparator:
            if self.dc_noise is None:
                self.dc_noise = Sequence(self.seed, "dcc:parameters").choice((0, 0, 0, 0.1))
                self.dc_seq = Sequence(self.seed, "dcc")
            high = [self._dc_high(2), self._dc_high(3)]
            if self.dc_noise:
                high = [h ^ self.dc_seq.chance(self.dc_noise) for h in high]
            return (v & 0x3FFFFFFF) | high[0] << 31 | high[1] << 30
        if addr in PBUS_READBACK and self.pbus_readback:
            for key, shift in PBUS_READBACK[addr]:
                if key in self.pbus:
                    v = (v & ~(0x1FF << shift)) | self.pbus[key] << shift
            return v
        if SD0 <= addr < SD0 + 32 and self.detector:
            return self._detector_sample((addr - SD0) // 4)
        if self.estimator and addr in (ESTI, ESTQ, ESTP):
            return self._estimate(addr)
        if self.estimator and addr in IQ_WORDS:
            return self._iq_word(IQ_WORDS.index(addr))
        return v

    def _dc_high(self, bus):
        """1 when the DC word of this bus that is being searched is
        above its hidden flip point."""
        key = (bus, self.dc_word, self.pbus.get((1, 2), 0))
        if key not in self.dc_flip:
            s = Sequence(self.seed, f"dcc:{key}")
            self.dc_flip[key] = s.choice((s.randint(0, 511), s.randint(0, 511), s.randint(0, 511), s.randint(0, 511),
                                          s.randint(0, 511), s.randint(200, 300), s.randint(200, 300),
                                          s.randint(200, 300), -3, 600, 0, 511, 2, 509))
        return int(self.pbus.get((bus, self.dc_word), 0) > self.dc_flip[key])

    def _detector_sample(self, i):
        """Sample i of a detector conversion: 2 and 3 carry the signal,
        4 and 5 the reference, 6 and 7 the offset; 0 and 1 are not
        used by the code. Powers in 1/16 dB, attenuation in 0.25 dB."""
        if self.det is None:
            s = Sequence(self.seed, "det:parameters")
            self.det = dict(top=4 * 78 + 4 * 43 + s.choice((s.randint(-80, 80), s.randint(-200, 60), s.randint(-120, 0))),
                            sat=s.choice((240, 280, 304, 320, 360, 480)), soft=s.choice((0, 1, 1)),
                            noise=s.choice((0, 0, 1, 2, 4, 10, 40)), cap=(s.randint(0, 15), s.randint(0, 15), s.randint(0, 7)),
                            vdd=s.choice((3300, 3370, 3378, 3379, 3385, 3450, 2900, 3600)),
                            gain=s.randint(-20, 20), phase=s.randint(-40, 40), seq=Sequence(self.seed, "det"))
        P = self.det
        s = P["seq"]
        if self.i2c.get((0x6B, 2, 9), 0) & 0x80:       # the supply measurement is selected
            d = P["vdd"] + s.randint(-P["noise"], P["noise"])
        else:
            tone = self._peek(TONE1)
            att = -(tone >> 10) & 0xFF
            c1, c2 = self.i2c.get((0x6B, 2, 1), 0), self.i2c.get((0x6B, 2, 2), 0)
            loss = 5 * (abs((c1 & 15) - P["cap"][0]) + abs((c2 & 15) - P["cap"][1]) + abs((c2 >> 4 & 7) - P["cap"][2]))
            p = P["top"] - 4 * att - loss
            knee = P["sat"] - 48
            if p > knee:
                p = min(knee + (p - knee) // 3 if P["soft"] else p, P["sat"])
            p += s.randint(-P["noise"], P["noise"])
            ratio = 2.0 ** ((p - DET_OFFSET) / 48.0)
            if tone & 0x00280000 == 0x00280000:        # the test signals of the TX I/Q measurement
                c = self._peek(IQC)
                gain, phase = _signed(c, 5) - P["gain"], _signed(c >> 5, 6) - P["phase"]
                ratio *= max(0.0, {0: 1 + phase / 128.0, 1: 1 - phase / 128.0, 8: 1 + gain / 64.0}.get(tone >> 24 & 15, 1.0))
            if not tone >> 18 & 1:                     # tone off
                ratio = 0.001
            ref = min(1600.0, 7000.0 / ratio)
            d = (s.bits(12), s.bits(12), 100 + ref * ratio / 2, 100 + ref * ratio / 2,
                 100 + ref / 2, 100 + ref / 2, 100, 100)[i]
        return (~max(0, min(4095, int(d))) & 0xFFF) | s.bits(20) << 12

    def _hidden_pair(self, name, key):
        if (name, key) not in self.hidden:
            s = Sequence(self.seed, f"{name}:{key}")
            self.hidden[name, key] = (s.randint(40, 470), s.randint(40, 470))
        return self.hidden[name, key]

    def _dc_residual(self):
        """The two means the estimator sees with the RX DC words as
        they are forced now: each stage's word against its hidden true
        value, times the gain behind it."""
        P, w = self.est, self.pbus
        stages = bin(w.get((1, 2), 0) & 0x3F).count("1")
        rf = self._hidden_pair("est:rf", (w.get((0, 1), 0) >> 3 & 0xF, self.regs.get(FSW, 0) & 0xFF))
        bb = self._hidden_pair("est:bb", stages)

        def one(arm, bus):
            return int(P["gain"] * (w.get((bus, 1), 0x100) - rf[arm]) * (1 << stages)
                       + (w.get((bus, 2), 0x100) - bb[arm]) * (1 << stages) / 4.0
                       + P["seq"].randint(-P["noise"], P["noise"]))
        return one(0, 2), one(1, 3)

    def _est_parameters(self):
        if self.est is None:
            s = Sequence(self.seed, "est:parameters")
            self.est = dict(noise=s.choice((0, 0, 1, 2, 5, 30)), gain=s.choice((0.5, 1.0, 1.0, 1.7, 3.0)),
                            floor=s.choice((20, 30, 34, 40, 44, 46, 50)), spread=s.choice((0, 2, 6, 15)),
                            iq_gain=s.randint(-20, 20), iq_phase=s.randint(-40, 40), iq_noise=s.choice((0, 0, 1, 3, 10)),
                            level=s.choice((0, 1, 2, 3)), seq=Sequence(self.seed, "est"))
        return self.est

    def _estimate(self, addr):
        """A result register of the estimator: the sum of I or of Q
        with six fraction bits, or the power sum (spec/cal_rx.md 2.3
        divides them by the number of samples)."""
        P = self._est_parameters()
        s, loop = P["seq"], self.estimator == "loop"
        n = (self._peek(EST) >> 2 & 0x7FFF) + 1
        if addr != ESTP:
            arm = int(addr == ESTQ)
            if loop:
                if arm == 0 or self.est_pair is None:
                    self.est_pair = self._dc_residual()
                e = max(-500000, min(500000, self.est_pair[arm]))
            else:
                e = s.choice((0, 0, 1, -1, 2, -2, s.randint(-12, 12), s.randint(-12, 12), s.randint(-60, 60),
                              s.randint(-600, 600), s.randint(-30000, 30000)))
            self.est_mean[arm] = e
            raw = e * n + s.randint(0, n - 1) * (1 if e > 0 else -1 if e < 0 else s.choice((-1, 1)))
            raw = max(-(1 << 25) + 1, min((1 << 25) - 1, raw))
            return (raw << 6 | s.bits(6)) & M32
        if n == 0x400:
            # the level probe of the RX I/Q calibration (spec/cal_rx.md 4.7): too strong, in range, too weak, an edge
            edges = (0x20000, 0xFFF, 0x1000, 0x20001, -5)
            kind = s.choice((P["level"],) * 3 + (0, 1, 2)) if loop else s.choice((0, 1, 1, 2))
            x = (s.randint(0x20001, 0x200000), s.randint(0x1000, 0x20000), s.randint(0, 0xFFF), s.choice(edges))[kind]
            if not loop and s.chance(0.15):
                x = s.choice(edges)
            return (x << 7 | s.bits(7)) & M32
        if loop:
            power = P["floor"] + s.randint(-P["spread"], P["spread"])
        else:
            power = s.choice((s.randint(10, 34), 35, 36, s.randint(36, 44), 44, 45, 46, 47, 48, s.randint(46, 70), 99, 100))
        x = int(2 ** ((power * 16 - 8 + s.randint(0, 15)) / 48.0)) >> 3
        t = (x + self.est_mean[0] ** 2 + self.est_mean[1] ** 2) // 8
        raw = max(-(1 << 31) + 1, min((1 << 31) - 1, t * n + s.randint(0, n - 1)))
        if not loop and s.chance(0.03):
            raw = -s.randint(1, 1 << 30)
        return raw & M32

    def _iq_word(self, k):
        """One of the four correlation words; a new set whenever the
        first is read (ROM entry 85 reads it first, spec/cal_rx.md 4.3)."""
        P = self._est_parameters()
        s, loop = P["seq"], self.estimator == "loop"
        if k == 0 or self.iq_words is None:
            if not loop and s.chance(0.5):
                self.iq_words = ([s.bits(32) if s.chance(0.7) else (s.randint(-5, 5) << 12) & M32 for _ in range(4)]
                                 if s.chance(0.9) else [0] * 4)
            else:
                c = self._peek(IQC)
                noise = P["iq_noise"] if loop else s.choice((0, 1, 4))
                gain = P["iq_gain"] - _signed(c >> 16, 5) + s.randint(-noise, noise)
                phase = _signed(c >> 21, 6) - P["iq_phase"] + s.randint(-noise, noise)
                power = s.randint(600, 1800)
                self.iq_words = [(x << 12) & M32 for x in (power * (256 + gain), phase * power + s.randint(-3, 3),
                                                           phase * power, power * (256 - gain))]
        return self.iq_words[k]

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
    # What the firmware's temperature sensor read answers (the one import
    # whose value comes from hardware). 128 is an arbitrary mid-scale
    # value; compare.py --temperature sets another for both sides.
    temperature = 128

    def __init__(self, target="esp32", seed=0, rom_rev="0", **model):
        """model: the optional features of Peripherals (forced_bits,
        fold_aliases, i2c_master, i2c_burst, defaults, volatile_i2c and
        the calibration models), e.g. from model_options()."""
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
        self.rom_table_image = self.mem.raw(ROM_TABLE_PTR, 4 + 4 * ROM_TABLE_SLOTS)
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
        ext("temprature_sens_read", lambda cpu, a: self.temperature)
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

    def fresh_rom_table(self):
        """Put the ROM function table back as the ROM's data image has
        it (the 106 pointers and the ROM's pointer to them), make the
        library's g_phyFuns point at it, and return its address: the
        table as it is before anybody's install. The address is what
        the ROM's phy_get_romfuncs returns."""
        self.mem.load(ROM_TABLE_PTR, self.rom_table_image)
        table = self.cpu.call("phy_get_romfuncs")
        self.mem.write(self.addr["g_phyFuns"], 4, table)
        return table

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

    # -- memory nobody wrote --------------------------------------------

    def track_stale_memory(self, junk=None):
        """Start recording loads of memory that nothing wrote before
        (xtensa.py, "Memory nobody wrote"): the stack, the library's
        variables and the ROM's. junk: a seed; every new stack frame is
        then filled with bytes derived from it."""
        ranges = [STACK + ("stack",), ROM_DATA + ("ROM data",)]
        ranges += [(a, a + n, name) for name, (a, n) in self.sections.items()]
        self.mem.track = StaleMemory(self.cpu, ranges, junk)
        return self.mem.track

    def stale_memory_report(self, clear=True, static=True):
        """The recorded loads as lines. Stack slots one by one; the
        variables read before anything of this run wrote them as
        address ranges per reading function (static=False leaves them
        out: they hold their link-time values unless an earlier call
        changed them)."""
        def fn(pc):
            r = self.function_range(pc)
            return f"{pc:#x} in {r[0]:#x}..{r[1]:#x}" if r else f"{pc:#x}" if pc is not None else "the host"

        out, never = [], {}
        for (pc, kind, place), (count, value, writer, addr, size, label) in sorted(
                self.mem.track.log.items(), key=lambda kv: (kv[0][0] or 0, kv[0][1], kv[0][2])):
            if label == "stack":
                left = ("left by " + fn(writer)) if writer is not None else "never written in this run"
                out.append(f"stack, {size} bytes at sp{place:+#x} loaded at {fn(pc)}: {count} times, "
                           f"last value {value:#x} at {addr:#x}, {left}")
            else:
                r = self.function_range(pc)
                never.setdefault((label, r), {})[place] = max(size, never.get((label, r), {}).get(place, 0))
        if static:
            for (label, r), cells in sorted(never.items(), key=lambda kv: (kv[0][0], kv[0][1] or (0, 0))):
                runs, last = [], None
                for a in sorted(cells):
                    if last is not None and a <= last:
                        runs[-1][1] = max(runs[-1][1], a + cells[a])
                    else:
                        runs.append([a, a + cells[a]])
                    last = runs[-1][1]
                who = f"{r[0]:#x}..{r[1]:#x}" if r else "the host"
                out.append(f"{label}, not written before in this run, loaded from {who}: "
                           + ", ".join(f"{a:#x}" + (f"..{b - 1:#x}" if b - a > 1 else "") for a, b in runs))
        if clear:
            self.mem.track.log.clear()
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
