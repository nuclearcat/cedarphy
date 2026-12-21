#!/usr/bin/env python3
"""Direct-call comparison of single calibration routines.

compare.py compares whole entry points. This runs single routines of
spec/cal_rx.md and spec/cal_bt_tx.md: the original at its address in
the reference ELF against ours as Xtensa code (the image compare.py
--xt builds), on two machines that have both completed a full
initialisation by the original with the same seed. Before each call
the same random state is set on both: DC tables (also with halves
above 511), the loopback IQ word, flags bits 10 and 15, the Bluetooth
PA code (table codes and others), the Wi-Fi pair, the detector offset,
the TX DC and capacitor values, buffers, words forced on the parallel
bus, "initialised"; in one call of eight the estimator's power sum is
held high or at zero. Compared after each call: its accesses, the
library's .data and .bss, the buffers and results the routine gives
back, and the model's state. Our side has our table, and a call fails
if code of the original is entered there.

  analysis/emu/direct.py [--seeds A..B] [--calls N] [--only NAME,..] [-v]
  analysis/emu/direct.py --att72

The register model goes by seed: seed modulo 4 picks one of MODELS
(the initialisation model alone, with the calibration models, with
the estimator reading at random, and the calibration models with the
hooked I2C accessors). After a difference the two machines are no
longer in step, so the seed ends there.

Routines (ROUTINES): entries 81, 82, 83, the quietest estimate, entry
84, the retune, one RX DC step, the ordering, the sweep (the mode
ranges an implementation without the unreached modes can be asked
for), the RX DC driver, the RX IQ calibration, the Bluetooth TX power
calibration and the Bluetooth baseband gain by index. Where the two
have different signatures (the original's unused arguments, results
through pointers) each gets its own call.

--att72 answers one question about spec/cal_rx.md 4.7: with the level
probe reading "too strong" every time, which attenuations ROM entry 89
is called with on both sides (48, 48, 48, 72).

CEDAR_SRC selects another source tree, as for compare.py (mutation
checks). Output is analysis material.
"""
import argparse
import collections
import os
import random
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from emu import buffers, xt                      # noqa: E402
from emu import compare as C                     # noqa: E402
from emu.machine import CAL_MODEL, Machine, alias_of, format_trace, model_options   # noqa: E402

M32 = 0xFFFFFFFF
MODELS = ["forced,fold,i2c", "forced,fold,i2c," + CAL_MODEL, "forced,fold,i2c,dcc,det,pbus,est",
          "forced,fold," + CAL_MODEL]
S = 0x3FFB0058
RFDC, BBDC, CHDC = 0x3FFB0120, 0x3FFB0218, 0x3FFB0170
ESTP = 0x3FF460E4
BUF = 0x3FFC0800
RF, C4, EST, FLAG, OUT, CH, F = BUF, BUF + 0x40, BUF + 0x60, BUF + 0x80, BUF + 0xA0, BUF + 0x100, BUF + 0x180
STACK = 0x3FFE8000
EXPORTS = ("cedar_hybrid_export", "cedar_hybrid_export_runtime", "cedar_hybrid_export_tracking",
           "cedar_hybrid_export_init")
PA_CODES = (0x7A, 0x5E, 0x79, 0x17A, 0xFF, 0x4E, 0x30, 0x60, 0x6E, 0x00)


def entry(m, n, *a):
    table = m.mem.read(m.addr["g_phyFuns"], 4)
    return m.cpu.call(m.mem.read(table + 4 * n, 4), *a)


def prepare(m, r):
    """Random state, the same on both machines for the same r."""
    mem = m.mem
    one = 1 if r.random() < 0.85 else 0
    mem.write(0x3FFB0044, 1, one)
    mem.write(0x3FFB0043, 1, one)
    if r.random() < 0.7:
        for i in range(34):
            hi, lo = r.randrange(512), r.randrange(512)
            if r.random() < 0.03:
                hi = r.randrange(0x10000)
            if r.random() < 0.03:
                lo = r.randrange(0x10000)
            mem.write(RFDC + 4 * i, 4, hi << 16 | lo)
        for i in range(4):
            hi, lo = r.randrange(512), r.randrange(512)
            if r.random() < 0.05:
                hi = r.randrange(0x10000)
            if r.random() < 0.05:
                lo = r.randrange(0x10000)
            mem.write(BBDC + 4 * i, 4, hi << 16 | lo)
    if r.random() < 0.7:
        mem.write(S + 76, 2, r.randrange(0x800) if r.random() < 0.9 else r.randrange(0x10000))
    flags = mem.read(S, 4)
    flags = flags & ~0x400 | (0x400 if r.random() < 0.4 else 0)
    flags = flags & ~0x8000 | (0x8000 if r.random() < 0.1 else 0)
    mem.write(S, 4, flags)
    if r.random() < 0.6:
        mem.write(0x3FFB0004, 2, r.choice(PA_CODES) if r.random() < 0.8 else r.randrange(0x10000))
    if r.random() < 0.3:
        mem.write(0x3FFB0008, 2, mem.read(0x3FFB0008, 2) ^ 0x100)
    mem.write(0x3FFB0252, 2, r.choice((0x120, 0x138)))
    if r.random() < 0.5:
        for lo, hi in ((12, 52), (64, 76), (138, 176)):
            for i in range(lo, hi):
                mem.write(S + i, 1, r.randrange(256))
        for i in range(152, 176, 2):          # Bluetooth TX DC words: 9 bits
            mem.write(S + i, 2, r.randrange(512))
        for i in range(12, 52, 2):
            mem.write(S + i, 2, r.randrange(512))
    # buffers
    mem.load(BUF, bytes(r.randrange(256) for _ in range(0x200)))
    # words on the parallel bus (entry 46), so that read-backs vary
    for _ in range(r.randrange(4)):
        entry(m, 46, r.choice((0, 1, 1, 1, 2, 3, 5)), r.choice((1, 2)), r.randrange(512))
    if r.random() < 0.6:
        stages = r.choice((0, 0x20, 0x28, 0x2C, 0x2E, 0x2F, 0x3F))
        entry(m, 46, 1, 2, stages | r.randrange(8) << 6)
    if r.random() < 0.5:
        entry(m, 46, 0, 1, r.choice((0x184, 0x186, 0x18C, 0x1D4, 0x104)))


def dc_pair(r, n=2):
    v = []
    for _ in range(n):
        x = r.randrange(512)
        if r.random() < 0.08:
            x = r.choice((-1, -300, 512, 600, 0x7FFF, 0x8000, 1023))
        v.append(x & 0xFFFF)
    return struct.pack("<%dH" % n, *v)


def rf_list(m, r, bt):
    pick = r.random()
    if pick < 0.6:
        return 0x3FFB0014 if bt else 0x3FFB0020
    if pick < 0.8:
        return 0x3FFB0020 if bt else 0x3FFB0014
    return RF


def with_phy(ox, fn, *args):
    ox.ours("cedar_phy_reset", ox.phy)
    ox.ours("cedar_hybrid_import", ox.phy, ox.map)
    res = ox.ours(fn, ox.phy, *args)
    for e in EXPORTS:
        ox.ours(e, ox.phy, ox.map)
    return res


def raw(m, addr, n):
    return bytes(m.mem.raw(addr, n))


N_CHOICES = (0, 1, 0x3FF, 0x800, 0x7FFF, 0xFFFF)
ROUTINES = collections.OrderedDict()


def routine(name, weight=1):
    def deco(f):
        ROUTINES[name] = (f, weight)
        return f
    return deco


@routine("entry81")
def _(r, a, b, ox):
    en, n = r.randrange(2), r.choice(N_CHOICES + (r.randrange(0x10000),))
    a.cpu.call(0x400D6F80, en, n)
    ox.ours("cedar_rom81_iq_est_enable", en, n)
    return (), ()


@routine("entry82")
def _(r, a, b, ox):
    a.cpu.call(0x400D7028)
    ox.ours("cedar_rom82_iq_est_disable")
    return (), ()


@routine("entry83", 2)
def _(r, a, b, ox):
    en, n = r.randrange(2), r.choice(N_CHOICES + (r.randrange(0x10000),))
    a.cpu.call(0x400D7078, en, n, OUT)
    ox.ours("cedar_rom83_dc_iq_est", en, n, OUT)
    return (raw(a, OUT, 12),), (raw(b, OUT, 12),)


@routine("quietest", 3)
def _(r, a, b, ox):
    n = r.choice((0x800, 0x800, 100, 4000, 0xFFFF))
    a.cpu.call(0x400D7418, n, r.randrange(256), OUT)
    ox.ours("cedar_est_quietest", n, OUT)
    return (raw(a, OUT, 12),), (raw(b, OUT, 12),)


@routine("entry84", 4)
def _(r, a, b, ox):
    c = dc_pair(r, 4)
    n, d = r.choice((4000, 0x800, 100)), r.choice((10, 0, 3))
    p1, p2 = (r.randrange(2), r.randrange(2)) if r.random() < 0.2 else (0, 0)
    for m in (a, b):
        m.mem.load(C4, c)
    a.cpu.call(0x400D7120, n, C4, d, p1, p2)
    ox.ours("cedar_rom84_pbus_rx_dco_cal", n, C4, d, p1, p2)
    return (raw(a, C4, 8),), (raw(b, C4, 8),)


@routine("retune")
def _(r, a, b, ox):
    ch = r.randint(1, 14)
    a.cpu.call(0x400DB1D8, ch)
    with_phy(ox, "cedar_rx_dc_retune", ch)
    return (), ()


@routine("step", 6)
def _(r, a, b, ox):
    mode, n = r.choice((0, 0, 1, 1, 2, 3, 7)), r.choice((0x800, 0x800, 0x800, 200))
    c = dc_pair(r)
    for m in (a, b):
        m.mem.load(C4, c)
    a.cpu.call(0x400D7498, r.randrange(2), mode, n, C4, EST, FLAG)
    res = ox.ours("cedar_rx_dc_step", mode, n, C4)
    return (raw(a, C4, 4), a.mem.read(FLAG, 1)), (raw(b, C4, 4), res & 0xFF)


@routine("order", 3)
def _(r, a, b, ox):
    words = b"".join(struct.pack("<I", r.randrange(512) << 16 | r.randrange(512)
                                 | (r.randrange(128) << 9 if r.random() < 0.1 else 0)) for _ in range(14))
    kind = r.randrange(6)
    pool = ((0, 1, 2), (0, 2), (0,), (1,), (0, 0, 0, 1), (0, 1, 2, 3, 200))[kind]
    flags = bytes(r.choice(pool) for _ in range(14))
    for m in (a, b):
        m.mem.load(CH, words)
        m.mem.load(F, flags)
    a.cpu.call(0x400D0C34, CH, F)
    ox.ours("cedar_rx_dc_order", CH, F)
    return (raw(a, CH, 56),), (raw(b, CH, 56),)


@routine("sweep", 3)
def _(r, a, b, ox):
    bt = r.randrange(2)
    # a Wi-Fi range without mode 2 would order flags nobody wrote; modes 3 and up are not implemented
    m0, m1 = r.choice(((0, 3), (1, 3), (2, 3)) if not bt else ((0, 1), (0, 2), (0, 3), (1, 2), (1, 3), (2, 3), (1, 1), (2, 1)))
    n_rf = r.choice((1, 2, 5, 9, 9, 12))
    rf = rf_list(a, r, bt)
    for k, v in enumerate((CHDC, n_rf, r.randrange(256), r.randrange(256))):
        a.mem.write(STACK + 4 * k, 4, v)
    a.cpu.call(0x400D0D20, bt, m0, m1, rf, RFDC, BBDC)
    with_phy(ox, "cedar_rx_dc_sweep", bt, m0, m1, rf, n_rf)
    return (), ()


@routine("driver", 3)
def _(r, a, b, ox):
    bt, n_rf = r.randrange(2), r.choice((3, 9, 9, 12))
    rf = rf_list(a, r, bt)
    a.cpu.call(0x400D1330, bt, r.getrandbits(32), rf, r.randrange(256), r.getrandbits(32), n_rf)
    with_phy(ox, "cedar_rx_dc_calibrate", bt, rf, n_rf)
    return (), ()


@routine("rxiq", 3)
def _(r, a, b, ox):
    bt, tone = (r.randrange(2), r.choice((128, 64, -128 & 0xFFFF)))
    a.cpu.call(0x400D08EC, bt, tone, OUT, 0)
    with_phy(ox, "cedar_rx_iq_calibrate", bt, tone, OUT, 0)
    return (raw(a, OUT, 8),), (raw(b, OUT, 8),)


@routine("bttxpower", 4)
def _(r, a, b, ox):
    a.cpu.call(0x400D87E0, r.getrandbits(32))
    with_phy(ox, "cedar_bt_tx_power_calibrate")
    return (), ()


@routine("bbgain")
def _(r, a, b, ox):
    i = r.choice((0, 1, 2, 3, 7, 0xFFFF))
    return (a.cpu.call(0x400D1618, i) & 0xFFFF,), (ox.ours("cedar_bt_bb_gain", i) & 0xFFFF,)


def machines(image, seed, model):
    pair = []
    for _ in range(2):
        m = Machine(seed=seed, **model_options(model))
        m.cpu.max_steps = 4_000_000_000
        m.call("register_chipv7_phy", *buffers.place(m, init=buffers.default_init_data()), buffers.MODES["full"])
        pair.append(m)
    a, b = pair
    ox = C.OursXt(image, b, table_ours=True)
    return a, b, ox


def spy89(m, log):
    table = m.mem.read(m.addr["g_phyFuns"], 4)
    real = m.mem.read(table + 4 * 89, 4)

    def hook(cpu, args):
        log.append(args[1] & 0xFF)
        return cpu.call(real, *args[:3])
    m.cpu.func_hooks[0x0E000F00] = hook
    m.mem.write(table + 4 * 89, 4, 0x0E000F00)


def att72(image):
    """RX IQ calibration with the probe always reading "too strong":
    the attenuations entry 89 is called with, on both sides."""
    a, b, ox = machines(image, 1, "forced,fold,i2c,pbus")
    logs = ([], [])
    for m, log in zip((a, b), logs):
        m.per.force(0x3FF460E4, M32, 0x7FFFFF00)
        spy89(m, log)
    ta, tb = len(a.per.trace), len(b.per.trace)
    a.cpu.call(0x400D08EC, 0, 128, OUT, 0)
    with_phy(ox, "cedar_rx_iq_calibrate", 0, 128, OUT, 0)
    print("attenuation passed to entry 89 for i = 0..3, probe always too strong: original", logs[0], "ours", logs[1],
          "traces equal:", a.per.trace[ta:] == b.per.trace[tb:])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", default="1..4")
    ap.add_argument("--calls", type=int, default=60)
    ap.add_argument("--only", default="")
    ap.add_argument("--att72", action="store_true")
    ap.add_argument("-v", action="store_true")
    args = ap.parse_args()
    image = xt.build(C.SRC, [], "-Os")
    if args.att72:
        return att72(image)
    lo, hi = (int(x) for x in args.seeds.split(".."))
    names = [n for n in ROUTINES if not args.only or n in args.only.split(",")]
    weights = [ROUTINES[n][1] for n in names]
    total = collections.Counter()
    same = collections.Counter()
    held = collections.Counter()
    accesses = 0
    for seed in range(lo, hi + 1):
        model = MODELS[seed % len(MODELS)]
        a, b, ox = machines(image, seed, model)
        base = a.sections[".data"][0]
        end = a.sections[".bss"][0] + a.sections[".bss"][1]
        for k in range(args.calls):
            name = random.Random(f"{seed}:{k}:pick").choices(names, weights)[0]
            for m in (a, b):
                prepare(m, random.Random(f"{seed}:{k}:state"))
            # one call in eight with the estimator's power sum held high (a signal on the
            # air through every estimate; the level probe always "too strong") or at zero
            level = random.Random(f"{seed}:{k}:level").choice((None,) * 14 + (0x7FFFFF00, 0))
            if level is not None:
                for m in (a, b):
                    m.per.force(ESTP, M32, level)
            ta, tb = len(a.per.trace), len(b.per.trace)
            ox.orig_code_run.clear()
            before = (a.mem.read(0x3FFB0004, 2), a.mem.read(0x3FFB0008, 2), a.mem.read(0x3FFB000A, 2), a.mem.read(S, 4))
            try:
                ra, rb = ROUTINES[name][0](random.Random(f"{seed}:{k}:args"), a, b, ox)
            except Exception as e:
                print(f"seed {seed} call {k} {name}: not run: {type(e).__name__}: {e}")
                break
            total[name] += 1
            if level is not None:
                held[name] += 1
                for m in (a, b):
                    for key in (ESTP, alias_of(ESTP)):
                        m.per.fixed.pop(key, None)
            xa, xb = a.per.trace[ta:], b.per.trace[tb:]
            accesses += len(xa)
            why = []
            if xa != xb:
                n = next((i for i, (x, y) in enumerate(zip(xa, xb)) if x != y), min(len(xa), len(xb)))
                why.append(f"traces differ at access {n} (original {len(xa)}, ours {len(xb)})")
                if args.v:
                    fo = format_trace(xa[max(0, n - 4):n + 4]).splitlines()
                    fu = format_trace(xb[max(0, n - 4):n + 4]).splitlines()
                    for i in range(max(len(fo), len(fu))):
                        print(f"     {fo[i] if i < len(fo) else '':<28} | {fu[i] if i < len(fu) else ''}")
            if ra != rb:
                why.append(f"results differ: {ra} | {rb}")
            sa, sb = raw(a, base, end - base), raw(b, base, end - base)
            if sa != sb:
                d = [base + i for i in range(len(sa)) if sa[i] != sb[i]]
                why.append("state differs at " + ", ".join(f"{x:#x}" for x in d[:10]) + f" ({len(d)} bytes)")
                if args.v:
                    print("     before: bt pa %#x, pair %#x %#x, flags %#x" % before)
                    print("     after: " + ", ".join(f"{x:#x}: {sa[x - base]:02x} | {sb[x - base]:02x}" for x in d[:10])
                          + f"; S[138] {a.mem.read(S + 138, 1)} | {b.mem.read(S + 138, 1)}")
            ma, mb = a.per.model_state(), b.per.model_state()
            if ma != mb:
                why.append("model state differs: " + ", ".join(p for p in ma if ma[p] != mb[p]))
            if ox.orig_code_run:
                why.append("code of the original entered on our side: " + ", ".join(sorted(ox.orig_code_run)))
            if why:
                print(f"seed {seed} ({model}) call {k} {name}: " + "; ".join(why))
                break          # the two machines are no longer in step
            same[name] += 1
    for n in names:
        print(f"{n}: {same[n]} of {total[n]} calls identical ({held[n]} with the power sum held)")
    print(f"total: {sum(same.values())} of {sum(total.values())} calls identical, {accesses} accesses compared")
    sys.exit(0 if same == total else 1)


if __name__ == "__main__":
    main()
