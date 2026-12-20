"""A small Xtensa LX6 interpreter that executes objdump disassembly text.

Instead of decoding instruction bytes, it takes the output of
'objdump -d' for an ELF and interprets mnemonics and operands. That is
enough to run the PHY code of the reference ELF and of the ROM on a
host, with hooks on memory ranges and on function addresses.

Windowed calls are modelled with a Python stack of register frames, so
there is no window overflow to handle. Only the instructions the PHY
code uses are implemented; anything else raises.
"""

import re
import struct

M32 = 0xFFFFFFFF
_LINE = re.compile(r"^([0-9a-f]{8}):\t([0-9a-f ]+?)\s*\t(\S+)(?:\t(.*))?$")
_ADDR = re.compile(r"^([0-9a-f]{8}) <")
RETURN_TO_HOST = 0x0FFFFFF0  # fake return address for calls made by the host


class EmuError(Exception):
    pass


def s32(v):
    v &= M32
    return v - (1 << 32) if v & 0x80000000 else v


def f32(bits):
    return struct.unpack("<f", struct.pack("<I", bits & M32))[0]


def f32bits(value):
    try:
        return struct.unpack("<I", struct.pack("<f", value))[0]
    except OverflowError:
        return 0x7F800000 if value > 0 else 0xFF800000


def _parse_ops(text):
    ops = []
    if not text:
        return ops
    # l32r prints "target <sym> (value <sym>)": keep only the target
    text = re.sub(r"\s*\([0-9a-f]+(?: <[^>]*>)?\)\s*$", "", text)
    for tok in text.split(","):
        tok = tok.strip()
        m = _ADDR.match(tok)
        if m:
            ops.append(int(m.group(1), 16))
        elif re.fullmatch(r"a\d+", tok):
            ops.append(("r", int(tok[1:])))
        elif re.fullmatch(r"[fb]\d+|[a-z_]+\d*", tok):
            ops.append(("x", tok))
        else:
            try:
                ops.append(int(tok, 0))
            except ValueError:
                ops.append(("x", tok))
    return ops


class Memory:
    """Sparse little-endian memory with access hooks on address ranges."""

    PAGE = 12

    def __init__(self):
        self.pages = {}
        self.hooks = []  # (lo, hi, read_fn, write_fn)

    def add_hook(self, lo, hi, read_fn, write_fn):
        self.hooks.append((lo, hi, read_fn, write_fn))

    def _hook(self, addr):
        for h in self.hooks:
            if h[0] <= addr < h[1]:
                return h
        return None

    def load(self, addr, data):
        for i, b in enumerate(data):
            self._wb(addr + i, b)

    def _rb(self, addr):
        p = self.pages.get(addr >> self.PAGE)
        return p[addr & 0xFFF] if p else 0

    def _wb(self, addr, v):
        p = self.pages.get(addr >> self.PAGE)
        if p is None:
            p = self.pages[addr >> self.PAGE] = bytearray(1 << self.PAGE)
        p[addr & 0xFFF] = v & 0xFF

    def read(self, addr, size):
        addr &= M32
        h = self._hook(addr)
        if h:
            return h[2](addr, size) & ((1 << (8 * size)) - 1)
        v = 0
        for i in range(size):
            v |= self._rb(addr + i) << (8 * i)
        return v

    def write(self, addr, size, v):
        addr &= M32
        h = self._hook(addr)
        if h:
            h[3](addr, size, v & ((1 << (8 * size)) - 1))
            return
        for i in range(size):
            self._wb(addr + i, v >> (8 * i))

    def raw(self, addr, size):
        return bytes(self._rb(addr + i) for i in range(size))


def load_elf(mem, path):
    """Copy the allocated PROGBITS sections of a 32-bit LE ELF into memory."""
    with open(path, "rb") as f:
        data = f.read()
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    for i in range(shnum):
        _, typ, flags, addr, off, size = struct.unpack_from("<IIIIII", data, shoff + i * shentsize)
        if typ == 1 and addr and size:  # PROGBITS placed at an address
            mem.load(addr, data[off:off + size])


class Cpu:
    def __init__(self, mem):
        self.mem = mem
        self.code = {}        # addr -> (mnemonic, ops, length)
        self.symbols = {}     # name -> addr
        self.names = {}       # addr -> name
        self.func_hooks = {}  # addr -> fn(cpu, args) -> result or None
        self.frames = []
        self.r = [0] * 16
        self.sar = 0
        self.f = [0] * 16     # float registers, as raw single-precision bits
        self.lbeg = self.lend = None
        self.lcount = 0
        self.steps = 0
        self.max_steps = 5_000_000
        self.cover = None     # set of executed addresses, when not None
        self.on_call = None   # fn(target address, depth), for call tracing
        self.pc = None        # address of the instruction being executed

    # -- loading -------------------------------------------------------

    def load_disassembly(self, text):
        for line in text.splitlines():
            m = _LINE.match(line)
            if m:
                addr = int(m.group(1), 16)
                length = len(m.group(2).replace(" ", "")) // 2
                self.code[addr] = (m.group(3), _parse_ops(m.group(4)), length)
            elif line.endswith(">:"):
                a, name = line[:-2].split(" <")
                self.symbols.setdefault(name, int(a, 16))
                self.names.setdefault(int(a, 16), name)

    def hook(self, target, fn):
        addr = self.symbols[target] if isinstance(target, str) else target
        self.func_hooks[addr] = fn

    # -- running -------------------------------------------------------

    def call(self, target, *args, sp=0x3FFE8000):
        """Call a function with up to six arguments and return its result."""
        addr = self.symbols[target] if isinstance(target, str) else target
        saved = (self.r, self.frames, self.lbeg, self.lend, self.lcount)
        args = [a & M32 for a in args] + [0] * (6 - len(args))
        hook = self.func_hooks.get(addr)
        if hook:
            result = hook(self, args)
        else:
            # Start in the callee's own frame, as after a call8.
            self.r = [RETURN_TO_HOST | (2 << 30), sp] + args + [0] * 8
            self.frames = []
            self.lbeg = self.lend = None
            self.lcount = 0
            self._run(addr)
            result = self.r[2]
        self.r, self.frames, self.lbeg, self.lend, self.lcount = saved
        return (result or 0) & M32

    def _run(self, pc):
        r = None
        mem = self.mem
        while True:
            ins = self.code.get(pc)
            if ins is None:
                raise EmuError(f"no instruction at {pc:#010x} ({self.where(pc)}); called from "
                               + " < ".join(self.backtrace()))
            self.steps += 1
            self.pc = pc
            if self.cover is not None:
                self.cover.add(pc)
            if self.steps > self.max_steps:
                raise EmuError(f"step limit reached at {pc:#010x} ({self.where(pc)})")
            op, o, length = ins
            nxt = pc + length
            r = self.r
            g = lambda k: r[o[k][1]]

            def setr(k, v):
                r[o[k][1]] = v & M32

            if op in ("nop", "nop.n", "memw", "extw", "isync", "rsync", "esync", "dsync"):
                pass
            elif op == "l32r":
                setr(0, mem.read(o[1], 4))
            elif op in ("movi", "movi.n"):
                setr(0, o[1])
            elif op in ("mov.n", "mov"):
                setr(0, g(1))
            elif op in ("l32i", "l32i.n"):
                setr(0, mem.read(g(1) + o[2], 4))
            elif op == "l8ui":
                setr(0, mem.read(g(1) + o[2], 1))
            elif op == "l16ui":
                setr(0, mem.read(g(1) + o[2], 2))
            elif op == "l16si":
                v = mem.read(g(1) + o[2], 2)
                setr(0, v - 0x10000 if v & 0x8000 else v)
            elif op in ("s32i", "s32i.n"):
                mem.write(g(1) + o[2], 4, g(0))
            elif op == "s8i":
                mem.write(g(1) + o[2], 1, g(0))
            elif op == "s16i":
                mem.write(g(1) + o[2], 2, g(0))
            elif op in ("add", "add.n"):
                setr(0, g(1) + g(2))
            elif op in ("addi", "addi.n", "addmi"):
                setr(0, g(1) + o[2])
            elif op in ("addx2", "addx4", "addx8"):
                setr(0, (g(1) << {"2": 1, "4": 2, "8": 3}[op[4]]) + g(2))
            elif op == "sub":
                setr(0, g(1) - g(2))
            elif op in ("subx2", "subx4", "subx8"):
                setr(0, (g(1) << {"2": 1, "4": 2, "8": 3}[op[4]]) - g(2))
            elif op == "neg":
                setr(0, -g(1))
            elif op == "abs":
                setr(0, abs(s32(g(1))))
            elif op == "and":
                setr(0, g(1) & g(2))
            elif op == "or":
                setr(0, g(1) | g(2))
            elif op == "xor":
                setr(0, g(1) ^ g(2))
            elif op == "extui":
                setr(0, (g(1) >> o[2]) & ((1 << o[3]) - 1))
            elif op == "sext":
                bit = o[2]
                v = g(1) & ((1 << (bit + 1)) - 1)
                setr(0, v - (1 << (bit + 1)) if v >> bit else v)
            elif op == "slli":
                setr(0, g(1) << o[2])
            elif op == "srli":
                setr(0, g(1) >> o[2])
            elif op == "srai":
                setr(0, s32(g(1)) >> o[2])
            elif op == "ssl":
                self.sar = 32 - (g(0) & 31)
            elif op == "ssr":
                self.sar = g(0) & 31
            elif op == "ssai":
                self.sar = o[0] & 31
            elif op == "sll":
                setr(0, g(1) << (32 - self.sar))
            elif op == "srl":
                setr(0, g(1) >> self.sar)
            elif op == "sra":
                setr(0, s32(g(1)) >> self.sar)
            elif op == "src":
                setr(0, ((g(1) << 32) | g(2)) >> self.sar)
            elif op == "mull":
                setr(0, g(1) * g(2))
            elif op == "muluh":
                setr(0, (g(1) * g(2)) >> 32)
            elif op == "mulsh":
                setr(0, (s32(g(1)) * s32(g(2))) >> 32)
            elif op == "mul16u":
                setr(0, (g(1) & 0xFFFF) * (g(2) & 0xFFFF))
            elif op == "mul16s":
                a, b = g(1) & 0xFFFF, g(2) & 0xFFFF
                a = a - 0x10000 if a & 0x8000 else a
                b = b - 0x10000 if b & 0x8000 else b
                setr(0, a * b)
            elif op in ("quos", "rems"):
                a, b = s32(g(1)), s32(g(2))
                if b == 0:
                    raise EmuError(f"division by zero at {pc:#010x}")
                q = abs(a) // abs(b)
                if (a < 0) != (b < 0):
                    q = -q
                setr(0, q if op == "quos" else a - q * b)
            elif op in ("quou", "remu"):
                if g(2) == 0:
                    raise EmuError(f"division by zero at {pc:#010x}")
                setr(0, g(1) // g(2) if op == "quou" else g(1) % g(2))
            elif op == "min":
                setr(0, min(s32(g(1)), s32(g(2))))
            elif op == "max":
                setr(0, max(s32(g(1)), s32(g(2))))
            elif op == "minu":
                setr(0, min(g(1), g(2)))
            elif op == "maxu":
                setr(0, max(g(1), g(2)))
            elif op == "nsau":
                setr(0, 32 - g(1).bit_length())
            elif op == "moveqz":
                if g(2) == 0:
                    setr(0, g(1))
            elif op == "movnez":
                if g(2) != 0:
                    setr(0, g(1))
            elif op == "movltz":
                if s32(g(2)) < 0:
                    setr(0, g(1))
            elif op == "movgez":
                if s32(g(2)) >= 0:
                    setr(0, g(1))
            elif op == "wfr":
                self.f[int(o[0][1][1:])] = g(1)
            elif op == "rfr":
                setr(0, self.f[int(o[1][1][1:])])
            elif op == "lsi":
                self.f[int(o[0][1][1:])] = mem.read(g(1) + o[2], 4)
            elif op == "ssi":
                mem.write(g(1) + o[2], 4, self.f[int(o[0][1][1:])])
            elif op in ("add.s", "sub.s", "mul.s"):
                a, b = f32(self.f[int(o[1][1][1:])]), f32(self.f[int(o[2][1][1:])])
                v = a + b if op == "add.s" else a - b if op == "sub.s" else a * b
                self.f[int(o[0][1][1:])] = f32bits(v)
            elif op in ("float.s", "ufloat.s"):
                v = s32(g(1)) if op == "float.s" else g(1)
                self.f[int(o[0][1][1:])] = f32bits(v / (1 << o[2]))
            elif op in ("trunc.s", "utrunc.s"):
                v = f32(self.f[int(o[1][1][1:])]) * (1 << o[2])
                if v != v:  # NaN
                    v = 0
                lo, hi = (0, M32) if op == "utrunc.s" else (-(1 << 31), (1 << 31) - 1)
                setr(0, int(max(lo, min(hi, v))))
            elif op == "j":
                nxt = o[0]
            elif op == "jx":
                nxt = g(0)
            elif op in ("beqz", "beqz.n"):
                if g(0) == 0:
                    nxt = o[1]
            elif op in ("bnez", "bnez.n"):
                if g(0) != 0:
                    nxt = o[1]
            elif op == "bltz":
                if s32(g(0)) < 0:
                    nxt = o[1]
            elif op == "bgez":
                if s32(g(0)) >= 0:
                    nxt = o[1]
            elif op in ("beq", "bne", "blt", "bge", "bltu", "bgeu", "bany", "bnone", "ball", "bnall", "bbc", "bbs"):
                a, b = g(0), g(1)
                if {
                    "beq": a == b, "bne": a != b,
                    "blt": s32(a) < s32(b), "bge": s32(a) >= s32(b),
                    "bltu": a < b, "bgeu": a >= b,
                    "bany": (a & b) != 0, "bnone": (a & b) == 0,
                    "ball": (~a & b) & M32 == 0, "bnall": (~a & b) & M32 != 0,
                    "bbc": not (a >> (b & 31)) & 1, "bbs": bool((a >> (b & 31)) & 1),
                }[op]:
                    nxt = o[2]
            elif op in ("beqi", "bnei", "blti", "bgei", "bltui", "bgeui", "bbci", "bbsi"):
                a, b = g(0), o[1]
                if {
                    "beqi": s32(a) == b, "bnei": s32(a) != b,
                    "blti": s32(a) < b, "bgei": s32(a) >= b,
                    "bltui": a < (b & M32), "bgeui": a >= (b & M32),
                    "bbci": not (a >> (b & 31)) & 1, "bbsi": bool((a >> (b & 31)) & 1),
                }[op]:
                    nxt = o[2]
            elif op == "loop":
                self.lcount = (g(0) - 1) & M32
                self.lbeg, self.lend = nxt, o[1]
            elif op in ("call8", "callx8", "call4", "callx4", "call12", "callx12"):
                n = int(re.sub(r"\D", "", op))
                target = g(0) if op.startswith("callx") else o[0]
                hook = self.func_hooks.get(target)
                if self.on_call:
                    self.on_call(target, len(self.frames))
                if hook:
                    res = hook(self, [r[n + 2 + i] for i in range(6)])
                    if isinstance(res, tuple):       # 64-bit result: low, high
                        r[n + 2], r[n + 3] = res[0] & M32, res[1] & M32
                    elif res is not None:
                        r[n + 2] = res & M32
                else:
                    r[n] = (nxt & 0x3FFFFFFF) | ((n // 4) << 30)
                    self.frames.append((r, n, self.lbeg, self.lend, self.lcount))
                    self.lbeg = self.lend = None
                    self.lcount = 0
                    new = r[n:] + [0] * n
                    self.r = new
                    self.pending_sp = r[1]
                    nxt = target
            elif op == "entry":
                # callee stack pointer derives from the caller's a1
                r[o[0][1]] = (self.pending_sp - o[1]) & M32 if self.frames else (r[1] - o[1]) & M32
            elif op in ("retw", "retw.n"):
                ret = r[0]
                if not self.frames:
                    if (ret & 0x3FFFFFFF) != RETURN_TO_HOST:
                        raise EmuError("return with empty frame stack")
                    return  # back to the host; result is in a2
                caller, n, self.lbeg, self.lend, self.lcount = self.frames.pop()
                caller[n:] = r[:16 - n]
                self.r = caller
                nxt = (ret & 0x3FFFFFFF) | (pc & 0xC0000000)
            else:
                raise EmuError(f"unimplemented instruction '{op}' at {pc:#010x} ({self.where(pc)})")

            if self.lend is not None and nxt == self.lend and self.lcount:
                self.lcount -= 1
                nxt = self.lbeg
            pc = nxt

    def backtrace(self):
        out = []
        for f in reversed(self.frames):
            out.append(self.where(f[0][f[1]] & 0x3FFFFFFF | 0x40000000))
        return out

    def where(self, pc):
        best = None
        for a, n in self.names.items():
            if a <= pc and (best is None or a > best[0]):
                best = (a, n)
        return f"{best[1]}+{pc - best[0]:#x}" if best else "?"
