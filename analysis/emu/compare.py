#!/usr/bin/env python3
"""Compare the reimplementation with the original, access by access.

For each seed: fill the original's state with seed-derived bytes, run an
entry point of the original in the interpreter, then run the matching
entry point of src/ (built for the host as a shared library) against an
identical register model, starting from the same state. The two traces
of peripheral accesses and the two final states must be equal.

  analysis/emu/compare.py [--seeds N] [--first-seed K] CASE [ARG...]

Cases: set_channel CH BW | agc_disable | agc_enable | hw_switch_off |
       hw_switch_on | max_tx_power P

Needs gcc. Output is analysis material (it quotes register traffic of
the original).
"""

import argparse
import ctypes as ct
import glob
import hashlib
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402
from emu.machine import Machine, format_trace  # noqa: E402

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
]
CTYPE_NAMES = {ct.c_uint32: "uint32_t", ct.c_uint8: "uint8_t", ct.c_int32: "int32_t", ct.c_int: "int",
               ct.c_uint16: "uint16_t", ct.c_int8: "int8_t", ct.c_int16: "int16_t",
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

        def rom_entry(n, *a):
            table = machine.mem.read(machine.addr["g_phyFuns"], 4)
            return cpu.call(machine.mem.read(table + 4 * n, 4), *a)

        impl = {
            "reg_read": lambda a: per.read(a),
            "reg_read_raw": lambda a: per.read(a),
            "reg_write": lambda a, v: per.write(a, 4, v),
            "delay_us": lambda us: (per.trace.append(("D", None, us)), setattr(per, "usec", (per.usec + us) & 0xFFFFFFFF)) and None,
            "i2c_read": lambda b, h, r: per.i2c_read(b, h, r),
            "i2c_write": lambda b, h, r, d: per.i2c_write(b, h, r, d),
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
        }
        for name, res, args in HAL:
            cb = ct.CFUNCTYPE(res, *args)(impl[name])
            self.keep.append(cb)
            ct.c_void_p.in_dll(self.lib, f"glue_{name}").value = ct.cast(cb, ct.c_void_p).value

        self.phy = ct.create_string_buffer(1 << 16)  # larger than the state struct

    def run(self, case, args, state, base):
        """state: bytearray copy of the original's variables, starting at
        address 'base'. Modified in place by the export."""
        fields = orig_map_fields()
        buf = (ct.c_uint8 * len(state)).from_buffer(state)
        ptrs = (ct.c_void_p * len(fields))()
        for i, (_, addr) in enumerate(fields):
            ptrs[i] = ct.addressof(buf) + (addr - base)
        L = self.lib
        L.cedar_phy_reset(self.phy)
        L.cedar_hybrid_import(self.phy, ptrs)
        if case == "set_channel":
            L.cedar_set_channel(self.phy, ct.c_uint8(args[0]), ct.c_uint8(args[1]))
        elif case == "agc_disable":
            L.cedar_agc_disable()
        elif case == "agc_enable":
            L.cedar_agc_enable()
        elif case == "hw_switch_off":
            L.cedar_hw_freq_switch_off()
        elif case == "hw_switch_on":
            L.cedar_hw_freq_switch_on(self.phy)
        elif case == "max_tx_power":
            L.cedar_set_max_tx_power(self.phy, ct.c_int8(args[0]))
        L.cedar_hybrid_export(self.phy, ptrs)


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
    mem.write(0x3FFB003E, 1, 0)          # CCA threshold correction: never set
    # Random bytes are almost never zero, which would leave the "flag
    # clear" side of every test unexercised: clear each flag half the time.
    flags = [0x3FFB0040, 0x3FFB0041, 0x3FFB0042, 0x3FFB0043, 0x3FFB0044, 0x3FFB0048,
             0x3FFB0049, 0x3FFB0255, 0x3FFB0257, 0x3FFB02A5, 0x3FFB02A6, 0x3FFB02A7,
             CAL + 82, BOARD + 28, BOARD + 78]
    pick = hashlib.sha256(f"{seed}:flags".encode()).digest()
    for i, addr in enumerate(flags):
        if pick[i] & 1:
            mem.write(addr, 1, 0)
    rx_max = 30 + mem.read(CAL + 176, 1) % 90
    mem.write(CAL + 176, 1, rx_max)
    mem.write(0x3FFB0012, 1, mem.read(0x3FFB0012, 1) % 29)


ORIG_ENTRY = {  # case -> exported symbol of the original, or None when it has none
    "set_channel": "chip_v7_set_chan_nomac",
    "agc_disable": "disable_wifi_agc",
    "agc_enable": "enable_wifi_agc",
    "hw_switch_off": "phy_dis_hw_set_freq",
    "hw_switch_on": "phy_en_hw_set_freq",
}


def one_seed(lib, case, args, seed, verbose):
    flags_addr = 0x3FFB0058  # calibration-done flags (spec/state.md)

    def prepare():
        m = Machine(seed=seed)
        m.randomise_state(seed)
        constrain(m, seed)
        m.install_rom_table()
        # "Synthesiser data prepared": set on three seeds of four, so that
        # the ROM retune path used before that point is exercised too.
        flags = m.mem.read(flags_addr, 4)
        m.mem.write(flags_addr, 4, (flags & ~0x10) if seed % 4 == 0 else (flags | 0x10))
        m.per.trace.clear()
        return m

    a = prepare()
    base = a.sections[".data"][0]
    end = a.sections[".bss"][0] + a.sections[".bss"][1]
    state = bytearray(a.mem.raw(base, end - base))

    a.call(ORIG_ENTRY[case], *args)
    t_orig = list(a.per.trace)
    s_orig = a.mem.raw(base, end - base)

    b = prepare()
    Ours(lib, b).run(case, args, state, base)
    t_ours = list(b.per.trace)

    ok = True
    if t_orig != t_ours:
        ok = False
        n = next((i for i, (x, y) in enumerate(zip(t_orig, t_ours)) if x != y), min(len(t_orig), len(t_ours)))
        print(f"seed {seed}: traces differ at access {n} (original {len(t_orig)}, ours {len(t_ours)})")
        if verbose:
            lo_i = max(0, n - 4)
            fo = format_trace(t_orig[lo_i:n + 4]).splitlines()
            fu = format_trace(t_ours[lo_i:n + 4]).splitlines()
            for i in range(max(len(fo), len(fu))):
                mark = ">>" if lo_i + i == n else "  "
                print(f"  {mark} {fo[i] if i < len(fo) else '':<28} | {fu[i] if i < len(fu) else ''}")
    diffs = [base + i for i in range(len(state)) if state[i] != s_orig[i]]
    if diffs:
        ok = False
        runs = []
        for d in diffs:
            if runs and d == runs[-1][1] + 1:
                runs[-1][1] = d
            else:
                runs.append([d, d])
        print(f"seed {seed}: final state differs in {len(diffs)} bytes: "
              + ", ".join(f"{x:#x}" if x == y else f"{x:#x}..{y:#x}" for x, y in runs[:12]))
    return ok, len(t_orig)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("case", choices=sorted(ORIG_ENTRY))
    ap.add_argument("args", nargs="*", type=lambda s: int(s, 0))
    ap.add_argument("--seeds", type=int, default=20)
    ap.add_argument("--first-seed", type=int, default=1)
    ap.add_argument("-v", "--verbose", action="store_true", help="show the accesses around the first difference")
    args = ap.parse_args()

    lib = build()
    passed = 0
    for seed in range(args.first_seed, args.first_seed + args.seeds):
        try:
            ok, n = one_seed(lib, args.case, args.args, seed, args.verbose)
        except Exception as e:  # interpreter limits, unsupported paths
            print(f"seed {seed}: not run: {e}")
            continue
        passed += ok
    print(f"{args.case} {args.args}: {passed} of {args.seeds} seeds identical")
    sys.exit(0 if passed == args.seeds else 1)


if __name__ == "__main__":
    main()
