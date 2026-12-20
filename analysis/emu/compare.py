#!/usr/bin/env python3
"""Compare the reimplementation with the original, access by access.

For each seed: fill the original's state with seed-derived bytes, run an
entry point of the original in the interpreter, then run the matching
entry point of src/ (built for the host as a shared library) against an
identical register model, starting from the same state. The two traces
of peripheral accesses and the two final states must be equal.

  analysis/emu/compare.py [--seeds N] [--first-seed K] CASE [ARG...]

CASE is one of the entry points in the CASES table below, or "all"
(every case that has an implementation). Without ARGs, a case that
takes arguments gets seed-derived ones.

Needs gcc. Output is analysis material (it quotes register traffic of
the original).

Options for the register model (--model, see machine.py) default to
what the case names; the run-time cases use none.

Initialisation cases
--------------------
The cases init_full, init_none, init_partial, wakeup and close_rf
describe the initialisation entry points. They start from the state
after boot instead of a random one, pass buffers (the Buf argument
type: ESP-IDF's default init data, a zeroed or a previously exported
calibration structure), and besides traces, result and variables they
compare the buffers marked as outputs and what the model holds after
the run: registers, frequency memory, gain memory, I2C registers.

src/ has no initialisation yet, so these cases have no function of
ours (None in the table) and can only be run with --self, which puts
the original on both sides, on two independent machines:

  compare.py --self --seeds 3 init_full
  compare.py --self --perturb 0x3ff48844:0xff:0x40 init_full   (must differ)

--perturb forces register bits on the second machine only; it shows
that a difference is noticed.

To compare an initialisation of ours later:

1. In the case's row put the name of our function in place of None
   and set "takes state first" as for the other cases. A Buf argument
   is passed to it as a pointer to a host copy of the same bytes.
2. Add to HAL whatever the new code needs from the hardware layer.
   With the "i2c" model option the I2C functions of the HAL already go
   through ROM-table entries 38, 40, 41 and 42 of the machine, as on
   the target (spec/hybrid_link.md), so the original's low-level I2C
   routines run on both sides.
3. Decide how our side gets and returns state. Ours.run() does
   reset, import, call, export through the hybrid map, which fits an
   entry point that starts from the original's variables. If init of
   ours owns variables the map does not cover, extend the map (the
   spec side does that) or list the address ranges that cannot match
   in the case's "ignore" field, with the reason.
4. The original installs its ROM-table replacements inside
   register_chipv7_phy. For our side they are installed on the second
   machine before the call ("boot" state), because the HAL reaches the
   kept ROM entries through the table.
"""

import argparse
import collections
import ctypes as ct
import glob
import hashlib
import os
import random
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402
from emu import buffers  # noqa: E402
from emu.machine import INIT_MODEL, MODEL_OPTIONS, Machine, format_trace, model_options  # noqa: E402

SRC = os.environ.get("CEDAR_SRC") or os.path.join(env.REPO, "src")
OUT = os.path.join(env.REPO, "build", "host")
SCRATCH = 0x3FFC0000  # free RAM in the model, for ROM calls that take pointers

HAL = [  # name, result type, argument types
    ("reg_read", ct.c_uint32, [ct.c_uint32]),
    ("reg_read_raw", ct.c_uint32, [ct.c_uint32]),
    ("reg_write", None, [ct.c_uint32, ct.c_uint32]),
    ("delay_us", None, [ct.c_uint32]),
    ("i2c_read", ct.c_uint8, [ct.c_uint8] * 3),
    ("i2c_write", None, [ct.c_uint8] * 4),
    ("i2c_read_mask", ct.c_uint8, [ct.c_uint8] * 5),
    ("i2c_write_mask", None, [ct.c_uint8] * 6),
    ("rom11_get_data_sat", ct.c_int32, [ct.c_int32] * 3),
    ("rom24_spur_write_one_tone", None, [ct.c_uint8, ct.c_int]),
    ("rom61_set_channel_freq", ct.c_uint16, [ct.c_int8, ct.c_uint8, ct.c_int16]),
    ("rom99_target_power_add_backoff", None, [ct.POINTER(ct.c_uint8), ct.POINTER(ct.c_uint8), ct.c_int16]),
    ("enter_critical", ct.c_uint32, []),
    ("exit_critical", None, [ct.c_uint32]),
    ("rtc_get_xtal", ct.c_int, []),
    ("log", None, [ct.c_char_p]),
    ("set_xpd_sar", None, [ct.c_bool]),
]
CTYPE_NAMES = {ct.c_uint32: "uint32_t", ct.c_uint8: "uint8_t", ct.c_int32: "int32_t", ct.c_int: "int",
               ct.c_uint16: "uint16_t", ct.c_int8: "int8_t", ct.c_int16: "int16_t", ct.c_bool: "_Bool",
               ct.POINTER(ct.c_uint8): "uint8_t *", ct.c_char_p: "const char *", None: "void"}


def build():
    """Compile src/ with a glue file that forwards the HAL to callbacks."""
    os.makedirs(OUT, exist_ok=True)
    glue = ["#include <stdint.h>"]
    for name, res, args in HAL:
        rt = CTYPE_NAMES[res]
        params = ", ".join(f"{CTYPE_NAMES[a]} a{i}" for i, a in enumerate(args)) or "void"
        call = ", ".join(f"a{i}" for i in range(len(args)))
        glue.append(f"{rt} (*glue_{name})({params});")
        glue.append(f"{rt} cedar_hal_{name}({params}) {{ {'return ' if res else ''}glue_{name}({call}); }}")
    # the diagnostic print is variadic and has no effect on the hardware
    glue.append("void cedar_hal_printf(const char *fmt, ...) { (void)fmt; }")
    path = os.path.join(OUT, "hal_glue.c")
    with open(path, "w") as f:
        f.write("\n".join(glue) + "\n")
    lib = os.path.join(OUT, "libcedar.so")
    subprocess.run(["gcc", "-std=c11", "-O0", "-g", "-fPIC", "-shared", "-I", SRC, "-o", lib,
                    path, *sorted(glob.glob(os.path.join(SRC, "*.c")))], check=True)
    return lib


def orig_map_fields():
    """Field order and original address of each item in the hybrid map,
    read from the header the implementation provides."""
    with open(os.path.join(SRC, "cedar_hybrid.h")) as f:
        body = re.search(r"struct cedar_orig_map \{(.*?)\};", f.read(), re.S).group(1)
    return [(m.group(1), int(m.group(2), 16))
            for m in re.finditer(r"uint8_t \*(\w+);\s*/\* (0x[0-9a-f]+)", body)]


class Ours:
    """The reimplementation, driven against a Machine's peripheral model."""

    def __init__(self, lib_path, machine):
        self.lib = ct.CDLL(lib_path)
        self.m = machine
        per, cpu = machine.per, machine.cpu
        self.keep = []

        def i2c_rd_mask(b, h, r, msb, lsb):
            return (per.i2c_read(b, h, r) >> lsb) & ((1 << (msb - lsb + 1)) - 1)

        def i2c_wr_mask(b, h, r, msb, lsb, d):
            mask = ((1 << (msb - lsb + 1)) - 1) << lsb
            per.i2c_write(b, h, r, (per.i2c_read(b, h, r) & ~mask) | ((d << lsb) & mask))

        def rom99(out, inp, backoff):
            machine.mem.load(SCRATCH + 16, bytes(inp[i] for i in range(6)))
            cpu.call("rom_target_power_add_backoff", SCRATCH, SCRATCH + 16, backoff)
            for i, b in enumerate(machine.mem.raw(SCRATCH, 6)):
                out[i] = b

        def set_xpd_sar(on):
            # what the library's own weak default does (spec/tx_tracking.md 5)
            v = per.read(0x3FF4880C)
            per.write(0x3FF4880C, 4, (v & ~(3 << 18)) | ((3 << 18) if on else 0))

        def rom_entry(n, *a):
            table = machine.mem.read(machine.addr["g_phyFuns"], 4)
            return cpu.call(machine.mem.read(table + 4 * n, 4), *a)

        if per.i2c_master:
            # as on the target: ROM-table entries 38, 40, 41, 42, which
            # end in the original's low-level routines (spec/hybrid_link.md)
            i2c_rd = lambda b, h, r: rom_entry(38, b, h, r) & 0xFF
            i2c_wr = lambda b, h, r, d: rom_entry(40, b, h, r, d) and None
            i2c_rd_mask = lambda b, h, r, msb, lsb: rom_entry(41, b, h, r, msb, lsb) & 0xFF
            i2c_wr_mask = lambda b, h, r, msb, lsb, d: rom_entry(42, b, h, r, msb, lsb, d) and None
        else:
            i2c_rd = lambda b, h, r: per.i2c_read(b, h, r)
            i2c_wr = lambda b, h, r, d: per.i2c_write(b, h, r, d)

        impl = {
            "reg_read": lambda a: per.read(a),
            "reg_read_raw": lambda a: per.read(a),
            "reg_write": lambda a, v: per.write(a, 4, v),
            "delay_us": lambda us: per.delay(us),
            "i2c_read": i2c_rd,
            "i2c_write": i2c_wr,
            "i2c_read_mask": i2c_rd_mask,
            "i2c_write_mask": i2c_wr_mask,
            "rom11_get_data_sat": lambda v, hi, lo: ct.c_int32(cpu.call("rom_get_data_sat", v, hi, lo)).value,
            "rom24_spur_write_one_tone": lambda k, c: cpu.call("rom_spur_reg_write_one_tone", k, c) and None,
            "rom61_set_channel_freq": lambda ch, xtal, off: rom_entry(61, ch, xtal, off) & 0xFFFF,
            "rom99_target_power_add_backoff": rom99,
            "enter_critical": lambda: 0,
            "exit_critical": lambda level: None,
            "rtc_get_xtal": lambda: 40,
            "log": lambda msg: None,
            "set_xpd_sar": set_xpd_sar,
        }
        for name, res, args in HAL:
            cb = ct.CFUNCTYPE(res, *args)(impl[name])
            self.keep.append(cb)
            ct.c_void_p.in_dll(self.lib, f"glue_{name}").value = ct.cast(cb, ct.c_void_p).value

        self.phy = ct.create_string_buffer(1 << 16)  # larger than the state struct

    def run(self, case, args, state, base, bufs=()):
        """state: bytearray copy of the original's variables, starting at
        address 'base'. Modified in place by the export. bufs: content of
        each Buf argument, in order. Returns what the entry point
        returned (or None) and the buffers as they are afterwards."""
        name, takes_phy, restype = CASES[case].ours, CASES[case].takes_phy, CASES[case].restype
        host = [(ct.c_uint8 * len(b)).from_buffer_copy(b) for b in bufs]
        ptrs_in = iter(host)
        pairs = [(ct.c_void_p, ct.addressof(next(ptrs_in))) if isinstance(t, Buf) else (t, a)
                 for t, a in zip(CASES[case].argtypes, args)]
        argtypes, args = [p[0] for p in pairs], [p[1] for p in pairs]
        fields = orig_map_fields()
        buf = (ct.c_uint8 * len(state)).from_buffer(state)
        ptrs = (ct.c_void_p * len(fields))()
        for i, (_, addr) in enumerate(fields):
            ptrs[i] = ct.addressof(buf) + (addr - base)
        L = self.lib
        fn = getattr(L, name)
        fn.restype = restype
        call_args = [t(a) for t, a in zip(argtypes, args)]
        L.cedar_phy_reset(self.phy)
        L.cedar_hybrid_import(self.phy, ptrs)
        result = fn(self.phy, *call_args) if takes_phy else fn(*call_args)
        L.cedar_hybrid_export(self.phy, ptrs)
        for extra in ("cedar_hybrid_export_runtime", "cedar_hybrid_export_tracking"):
            if hasattr(L, extra):
                getattr(L, extra)(self.phy, ptrs)
        return result, [bytes(h) for h in host]


class Buf:
    """Argument type: pointer to a buffer. fill(seed, model) gives the
    content, 'addr' is where the original's copy lives in the machine,
    'out' says that the content after the run is compared."""

    def __init__(self, label, addr, fill, out=False):
        self.label, self.addr, self.fill, self.out = label, addr, fill, out


_stored_cal = {}


def stored_cal(seed, model):
    """The calibration structure a full calibration by the original
    leaves, for this seed and model (computed once per process)."""
    if (seed, model) not in _stored_cal:
        m = Machine(seed=seed, **model_options(model))
        m.cpu.max_steps = MAX_STEPS
        m.call("register_chipv7_phy", *buffers.place(m), buffers.MODES["full"])
        _stored_cal[seed, model] = buffers.read_cal(m)
    return _stored_cal[seed, model]


def after_init(m, seed, model):
    """Setup: the original's initialisation from stored calibration."""
    m.call("register_chipv7_phy", *buffers.place(m, cal=stored_cal(seed, model)), buffers.MODES["none"])


MAX_STEPS = 50_000_000   # interpreter limit per machine; a full calibration needs about a million
INIT = Buf("init data", buffers.INIT_ADDR, lambda seed, model: buffers.default_init_data())
CAL_ZERO = Buf("calibration structure", buffers.CAL_ADDR,
               lambda seed, model: bytes(buffers.CAL_DATA_SIZE), out=True)
CAL_STORED = Buf("calibration structure", buffers.CAL_ADDR, stored_cal, out=True)

# One row of CASES. model: model options the case needs. state: "random"
# (seed-derived variables inside the ranges of spec/state.md, ROM table
# installed) or "boot" (variables as linked). setup(machine, seed, model)
# runs on both machines before the compared call. ignore: (first address,
# last address) ranges of the variables left out of the state comparison.
Case = collections.namedtuple("Case", "orig ours takes_phy argtypes restype gen model state setup ignore",
                              defaults=("", "random", None, ()))

U8, I8, INT, BOOL = ct.c_uint8, ct.c_int8, ct.c_int, ct.c_bool
BW = (0, 1, 2, 3, 5)

# case -> (exported symbol of the original, our function, whether ours takes
# the state first, argument types, result type, argument generator)
CASES = {
    "set_channel": ("chip_v7_set_chan_nomac", "cedar_set_channel", True, [U8, U8], None,
                    lambda r: [r.randint(1, 14), r.choice(BW)]),
    "agc_disable": ("disable_wifi_agc", "cedar_agc_disable", False, [], None, None),
    "agc_enable": ("enable_wifi_agc", "cedar_agc_enable", False, [], None, None),
    "hw_switch_off": ("phy_dis_hw_set_freq", "cedar_hw_freq_switch_off", False, [], None, None),
    "hw_switch_on": ("phy_en_hw_set_freq", "cedar_hw_freq_switch_on", True, [], None, None),
    # spec/runtime.md
    "read_hw_noisefloor": ("read_hw_noisefloor", "cedar_read_hw_noisefloor", True, [], INT, None),
    "noise_check_loop": ("noise_check_loop", "cedar_noise_check_loop", True, [INT, INT], None,
                         lambda r: [r.randint(0, 1), r.randint(0, 1)]),
    "bb_wdt_int_enable": ("bb_wdt_int_enable", "cedar_bb_wdt_int_enable", True, [U8], None,
                          lambda r: [r.choice((0, 1, 2, 255))]),
    "bb_wdt_timeout_clear": ("bb_wdt_timeout_clear", "cedar_bb_wdt_timeout_clear", True, [], None, None),
    "ant_dft_cfg": ("ant_dft_cfg", "cedar_ant_dft_cfg", True, [BOOL], None, lambda r: [r.randint(0, 1)]),
    "ant_tx_cfg": ("ant_tx_cfg", "cedar_ant_tx_cfg", True, [U8], None, lambda r: [r.choice((0, 1, 2, 3, 255))]),
    "ant_rx_cfg": ("ant_rx_cfg", "cedar_ant_rx_cfg", True, [BOOL, U8, U8], None,
                   lambda r: [r.randint(0, 1), r.choice((0, 1, 2, 3)), r.choice((0, 1, 2, 3))]),
    "phy_force_wifi_chan": ("phy_force_wifi_chan", "cedar_phy_force_wifi_chan", True, [], None, None),
    "phy_unforce_wifi_chan": ("phy_unforce_wifi_chan", "cedar_phy_unforce_wifi_chan", True, [], None, None),
    "phy_get_fetx_delay": ("phy_get_fetx_delay", "cedar_phy_get_fetx_delay", True, [], ct.c_uint16, None),
    "phy_disable_low_rate": ("phy_disable_low_rate", "cedar_phy_disable_low_rate", True, [], None, None),
    "phy_wifi_enable_set": ("phy_wifi_enable_set", "cedar_phy_wifi_enable_set", True, [U8], None,
                            lambda r: [r.choice((0, 1, 2, 255))]),
    "phy_init_param_set": ("phy_init_param_set", "cedar_phy_init_param_set", True, [U8], None,
                           lambda r: [r.randint(0, 255)]),
    "phy_get_rf_cal_version": ("phy_get_rf_cal_version", "cedar_phy_get_rf_cal_version", True, [], ct.c_uint32, None),
    "phy_set_most_tpw": ("phy_set_most_tpw", "cedar_phy_set_most_tpw", True, [I8], None,
                         lambda r: [r.randint(-20, 100)]),
    "phy_get_most_tpw": ("phy_get_most_tpw", "cedar_phy_get_most_tpw", True, [], I8, None),
    # spec/tx_tracking.md
    "tx_pwctrl_background": ("tx_pwctrl_background", "cedar_tx_pwctrl_background", True, [INT, INT], None,
                             lambda r: [r.randint(0, 1), r.randint(0, 1)]),
    "set_rx_sense": ("set_rx_sense", "cedar_set_rx_sense", True, [INT], None,
                     lambda r: [r.randint(-128, 127)]),
    # spec/init_overview.md. No function of ours yet: --self only (module docstring).
    "init_full": ("register_chipv7_phy", None, True, [INIT, CAL_ZERO, INT], INT,
                  lambda r: [buffers.MODES["full"]], INIT_MODEL, "boot"),
    "init_none": ("register_chipv7_phy", None, True, [INIT, CAL_STORED, INT], INT,
                  lambda r: [buffers.MODES["none"]], INIT_MODEL, "boot"),
    "init_partial": ("register_chipv7_phy", None, True, [INIT, CAL_STORED, INT], INT,
                     lambda r: [buffers.MODES["partial"]], INIT_MODEL, "boot"),
    "wakeup": ("phy_wakeup_init", None, True, [], None, None, INIT_MODEL, "boot", after_init),
    "close_rf": ("phy_close_rf", None, True, [], None, None, INIT_MODEL, "boot", after_init),
}
CASES = {name: Case(*row) for name, row in CASES.items()}


CAL, BOARD = 0x3FFB0058, 0x3FFB01A8  # blocks of spec/state.md


def constrain(m, seed):
    """Bring the random state inside the value ranges of spec/state.md."""
    mem = m.mem

    def mod(addr, n, count=1, base=0):
        for i in range(count):
            mem.write(addr + i, 1, base + mem.read(addr + i, 1) % n)

    mod(CAL + 81, 14, base=1)            # current channel
    mod(CAL + 83, 4)                     # bandwidth configuration
    mod(BOARD + 1, 3)                    # crystal select
    mod(BOARD + 20, 6, 8)                # per-rate levels
    mod(BOARD + 29, 6, 2)                # 11b power indexes
    mem.write(BOARD + 31, 1, (0, 2, 3)[mem.read(BOARD + 31, 1) % 3])  # limit mode
    mod(0x3FFB0045, 6)                   # floor level
    mod(0x3FFB0264, 6, 17)               # level per rate class
    mod(0x3FFB02C0, 28, 11)              # channel data source map
    # Random bytes are almost never zero, which would leave the "flag
    # clear" side of every test unexercised: clear each flag half the time.
    flags = [0x3FFB0040, 0x3FFB0041, 0x3FFB0042, 0x3FFB0043, 0x3FFB0044, 0x3FFB0048,
             0x3FFB0049, 0x3FFB0255, 0x3FFB0257, 0x3FFB02A5, 0x3FFB02A6, 0x3FFB02A7,
             CAL + 82, BOARD + 28, BOARD + 78,
             0x3FFB003E]                 # CCA threshold correction: usually 0
    pick = hashlib.sha256(f"{seed}:flags".encode()).digest()
    for i, addr in enumerate(flags):
        if pick[i] & 1:
            mem.write(addr, 1, 0)
    # TX power tracking (spec/tx_tracking.md): random values almost never
    # pass the measurement gate, so steer towards it on half the seeds.
    if pick[20] & 1:
        mem.write(0x3FFB0256, 1, 1)                  # a measurement is armed
        m.per.fixed[0x3FF4E050] = (0x07000000, 0)    # detector result valid
    if pick[21] & 1:
        mem.write(0x3FFB025F, 1, mem.read(0x3FFB025F, 1) % 6)   # early passes
    if pick[22] & 1:                                 # small error accumulator
        mem.write(CAL + 180, 2, (mem.read(CAL + 180, 2) % 200 - 100) & 0xFFFF)
    rx_max = 30 + mem.read(CAL + 176, 1) % 90
    mem.write(CAL + 176, 1, rx_max)
    mem.write(0x3FFB0012, 1, mem.read(0x3FFB0012, 1) % 29)


Run = collections.namedtuple("Run", "result trace state bufs model")


def differences(seed, case, args, a, b, base, names, verbose):
    """Print how run b differs from run a. Returns True if it does not."""
    ok = True
    c = CASES[case]
    if c.restype is not None:
        mask = (1 << (8 * ct.sizeof(c.restype))) - 1
        if (a.result & mask) != (int(b.result) & mask):
            ok = False
            print(f"seed {seed}: args {args}: result {a.result & mask:#x} ({names[0]}), "
                  f"{int(b.result) & mask:#x} ({names[1]})")
    if os.environ.get("CEDAR_TRACE_LEN"):
        print(f"seed {seed}: args {args}: {len(a.trace)} accesses")
    if a.trace != b.trace:
        ok = False
        n = next((i for i, (x, y) in enumerate(zip(a.trace, b.trace)) if x != y), min(len(a.trace), len(b.trace)))
        print(f"seed {seed}: traces differ at access {n} ({names[0]} {len(a.trace)}, {names[1]} {len(b.trace)})")
        if verbose:
            lo_i = max(0, n - 4)
            fo = format_trace(a.trace[lo_i:n + 4]).splitlines()
            fu = format_trace(b.trace[lo_i:n + 4]).splitlines()
            for i in range(max(len(fo), len(fu))):
                mark = ">>" if lo_i + i == n else "  "
                print(f"  {mark} {fo[i] if i < len(fo) else '':<28} | {fu[i] if i < len(fu) else ''}")

    def byte_runs(x, y, origin, skip=()):
        diffs = [origin + i for i in range(len(x)) if x[i] != y[i]
                 and not any(lo <= origin + i <= hi for lo, hi in skip)]
        runs = []
        for d in diffs:
            if runs and d == runs[-1][1] + 1:
                runs[-1][1] = d
            else:
                runs.append([d, d])
        return len(diffs), ", ".join(f"{p:#x}" if p == q else f"{p:#x}..{q:#x}" for p, q in runs[:12])

    n, where = byte_runs(a.state, b.state, base, c.ignore)
    if n:
        ok = False
        print(f"seed {seed}: final state differs in {n} bytes: {where}")
    bufs = [t for t in c.argtypes if isinstance(t, Buf)]
    for t, x, y in zip(bufs, a.bufs, b.bufs):
        n, where = byte_runs(x, y, 0) if t.out else (0, "")
        if n:
            ok = False
            print(f"seed {seed}: {t.label} differs in {n} bytes, at offsets {where}")
    for part in a.model:
        x, y = a.model[part], b.model[part]
        keys = sorted((k for k in x.keys() | y.keys() if x.get(k) != y.get(k)), key=repr)
        if keys:
            ok = False

            def show(k):
                return f"{k:#x}" if isinstance(k, int) else "%02x.%d.%02x" % k
            print(f"seed {seed}: model state differs: {part} in {len(keys)} places: "
                  + ", ".join(show(k) for k in keys[:12]))
    return ok


def one_seed(lib, case, args, seed, verbose, model=None, self_check=False, perturb=()):
    flags_addr = 0x3FFB0058  # calibration-done flags (spec/state.md)
    c = CASES[case]
    model = c.model if model is None else model
    bufs = [t for t in c.argtypes if isinstance(t, Buf)]
    content = [t.fill(seed, model) for t in bufs]

    def prepare(ours=False, perturb=()):
        m = Machine(seed=seed, **model_options(model))
        m.cpu.max_steps = MAX_STEPS
        for addr, mask, value in perturb:
            m.per.force(addr, mask, value)
        if c.state == "random":
            m.randomise_state(seed)
            constrain(m, seed)
            m.install_rom_table()
            # "Synthesiser data prepared": set on three seeds of four, so that
            # the ROM retune path used before that point is exercised too.
            flags = m.mem.read(flags_addr, 4)
            m.mem.write(flags_addr, 4, (flags & ~0x10) if seed % 4 == 0 else (flags | 0x10))
        if c.setup:
            c.setup(m, seed, model)
        elif ours and c.state == "boot":
            m.install_rom_table()     # the HAL needs the table (module docstring, 4)
        for t, data in zip(bufs, content):
            m.poke(t.addr, data)
        m.per.clear_trace()
        return m

    def original(m):
        addrs = iter(t.addr for t in bufs)
        vals = iter(args)
        full = [next(addrs) if isinstance(t, Buf) else next(vals) for t in c.argtypes]
        result = m.call(c.orig, *full)
        return Run(result, list(m.per.trace), m.mem.raw(base, end - base),
                   [m.mem.raw(t.addr, len(d)) for t, d in zip(bufs, content)], m.per.model_state())

    a = prepare()
    base = a.sections[".data"][0]
    end = a.sections[".bss"][0] + a.sections[".bss"][1]
    state = bytearray(a.mem.raw(base, end - base))

    if not args and c.gen:
        args = c.gen(random.Random(seed))
    run_a = original(a)
    if self_check:
        run_b = original(prepare(perturb=perturb))
        names = ("original", "second run")
    else:
        b = prepare(ours=True)
        vals = iter(args)
        full = [None if isinstance(t, Buf) else next(vals) for t in c.argtypes]
        result, out = Ours(lib, b).run(case, full, state, base, content)
        run_b = Run(result, list(b.per.trace), state, out, b.per.model_state())
        names = ("original", "ours")
    return differences(seed, case, args, run_a, run_b, base, names, verbose), len(run_a.trace)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("case", choices=sorted(CASES) + ["all"])
    ap.add_argument("args", nargs="*", type=lambda s: int(s, 0))
    ap.add_argument("--seeds", type=int, default=20)
    ap.add_argument("--first-seed", type=int, default=1)
    ap.add_argument("-v", "--verbose", action="store_true", help="show the accesses around the first difference")
    ap.add_argument("--model", metavar="LIST",
                    help="model features instead of the case's own: comma-separated from "
                    + ", ".join(MODEL_OPTIONS) + "; '' for none")
    ap.add_argument("--self", dest="self_check", action="store_true",
                    help="run the original on both sides (two machines); needs no implementation")
    ap.add_argument("--perturb", action="append", default=[], metavar="ADDR:MASK:VALUE",
                    help="with --self: force these register bits on the second machine (repeatable)")
    args = ap.parse_args()
    if args.perturb and not args.self_check:
        ap.error("--perturb needs --self")
    perturb = [tuple(int(x, 0) for x in p.split(":")) for p in args.perturb]

    if args.case == "all":
        cases = [c for c in sorted(CASES) if args.self_check or CASES[c].ours]
    else:
        cases = [args.case]
        if not args.self_check and not CASES[args.case].ours:
            sys.exit(f"{args.case}: no implementation to compare yet; --self runs the original against itself")
    lib = None if args.self_check else build()
    failed = 0
    for case in cases:
        passed = 0
        for seed in range(args.first_seed, args.first_seed + args.seeds):
            try:
                ok, n = one_seed(lib, case, args.args, seed, args.verbose, args.model, args.self_check, perturb)
            except Exception as e:  # interpreter limits, unsupported paths
                print(f"seed {seed}: not run: {type(e).__name__}: {e}")
                continue
            passed += ok
        print(f"{case} {args.args or ''}: {passed} of {args.seeds} seeds identical")
        failed += passed != args.seeds
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
