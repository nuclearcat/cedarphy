"""A small Xtensa LX6 interpreter that executes objdump disassembly text.

Instead of decoding instruction bytes, it takes the output of
'objdump -d' for an ELF and interprets mnemonics and operands. That is
enough to run the PHY code of the reference ELF and of the ROM on a
host, with hooks on memory ranges and on function addresses.

Only the instructions the PHY code uses are implemented; anything else
raises.

Register windows
----------------
The sixteen registers a function sees are a window on a ring of 64
physical registers, as on the chip. CALL4/8/12 moves the window by 4,
8 or 12, so the callee's a0..a(15-n) are the caller's a(n)..a15 and
its remaining registers are physical registers nobody has handed it:
they hold whatever was last written there, by an earlier callee at
the same depth or by a frame 64 registers further up or down. RETW
moves the window back, and the caller's a(n)..a15 are then what the
callee left in its a0..a(15-n). Nothing is zeroed.

Window overflow and underflow are not executed as exceptions and the
save areas on the stack are not written, but their effect on register
values is reproduced: the registers a frame owns while it waits for a
callee (its a0..a(n-1)) are kept aside at the call and put back, into
the frame and into the ring, at the return, which is what a spill
followed by a reload does, and equally right when no spill happened.
A deep callee that reuses the physical registers of a frame 64
registers up therefore sees that frame's values, as on the chip.

What this cannot know (Cpu.stale chooses what to do about it):

- what the firmware left in the ring before it called an entry point,
  and in the argument registers beyond the arguments given: the ring
  starts as zeros and keeps, from one call by the host to the next,
  what the previous call left ("real"), or is refilled with
  seed-derived values before every call by the host ("junk");
- what a function that runs in Python (a hook) leaves in its own
  window and below. A hook carries a Residue that lists the registers
  the real function writes; their values are unknown, so they get a
  recognisable marker 0xbadHHHKK (HHH: number of the hook in
  Cpu.residue_names, KK: register of its window). "junk" treats every
  hook as writing everything it may with seed-derived values;
- interrupts and task switches. On the chip an interrupt handler's
  calls overwrite the physical registers beyond the running frame's
  window, and a task switch spills all frames and leaves the ring to
  another task. Stale values survive only while neither happens.

stale = "zero" is the model this interpreter had before: a callee's
registers beyond the handed ones read 0, a hook leaves nothing but its
result, unused argument registers of a call by the host are 0.

With Cpu.stale_log set to a dict, every read of a register that the
running function has neither written nor been handed as a possible
argument is recorded there: (address of the reading instruction,
register) -> [count, last value, who wrote it]. "Handed" follows the
caller: a callee's a2..a7 count as given only if the caller wrote the
matching a(n+2).. itself after its last call, so an argument register
beyond the real arguments shows up when it is read.

Memory nobody wrote
-------------------
The memory counterpart is StaleMemory (Memory.track). It keeps one
state per byte of the ranges it is given: never written since tracking
began, written, or stale. ENTRY makes the new frame stale: the bytes
between the new and the old stack pointer keep their values, as on the
chip, but whatever was written there belongs to an earlier call chain.
A load that touches a byte that is not "written" is recorded with the
address of the loading instruction, the stack offset or the address,
the value and the instruction that stored the byte last. With junk set
the new frame is also filled with seed-derived bytes at every ENTRY,
so two runs that differ only in that show whether such a load reaches
a hardware access or a result.

Limits: a value copied out of a stale slot counts as written where it
lands (the load is reported, the copy is not followed); the register
save areas the window exceptions use are not modelled, so nothing is
ever spilled into a frame; a function that runs in Python reads and
writes memory under the address of the call to it.
"""

import hashlib
import random
import re
import struct

M32 = 0xFFFFFFFF
_LINE = re.compile(r"^([0-9a-f]{8}):\t([0-9a-f ]+?)\s*\t(\S+)(?:\t(.*))?$")
_ADDR = re.compile(r"^([0-9a-f]{8}) <")
RETURN_TO_HOST = 0x0FFFFFF0  # fake return address for calls made by the host
RING = 64                    # physical address registers of the ESP32's LX6
STALE_MODES = ("real", "zero", "junk")

# Instructions whose register operands are all read. For everything else
# the first operand, when it is an address register, is written and the
# other register operands are read. A conditional move writes its
# destination only when its condition holds.
_ALL_READ = frozenset((
    "s32i", "s32i.n", "s8i", "s16i", "ssl", "ssr", "ssa8l", "ssa8b", "jx", "loop", "loopnez", "loopgtz",
    "callx4", "callx8", "callx12", "retw", "retw.n",
    "beqz", "beqz.n", "bnez", "bnez.n", "bltz", "bgez",
    "beq", "bne", "blt", "bge", "bltu", "bgeu", "bany", "bnone", "ball", "bnall", "bbc", "bbs",
    "beqi", "bnei", "blti", "bgei", "bltui", "bgeui", "bbci", "bbsi"))
_COND_MOVE = frozenset(("moveqz", "movnez", "movltz", "movgez"))
_NO_USE = ([], [])
CALLS = {"call4": 4, "call8": 8, "call12": 12, "callx4": 4, "callx8": 8, "callx12": 12}


def reg_use(op, ops):
    """(registers read, registers written) by one instruction, as lists
    of register numbers. A call reads its target register only: what
    it passes on is the callee's business. retw reads a0."""
    regs = [(i, o[1]) for i, o in enumerate(ops) if isinstance(o, tuple) and o[0] == "r"]
    if op in ("retw", "retw.n"):
        return [0], []
    if op == "entry":
        return [], [1]
    if op in _ALL_READ:
        return [n for _, n in regs], []
    if op in _COND_MOVE:      # the destination is written only if the condition holds
        return [n for _, n in regs[1:]], [regs[0][1]]
    if regs and regs[0][0] == 0:
        return [n for _, n in regs[1:]], [regs[0][1]]
    return [n for _, n in regs], []


class Residue:
    """What a function that runs in Python leaves in the registers, as
    far as it is known. Its a0 (return address) and a1 (the caller's
    stack pointer minus 'frame') are always written, a2 (and a3 of a
    64-bit result) is the result.
    writes: further registers of its window it writes with values the
        model does not know; a number above 15 is a register of the
        frames it calls (16 + k: register k of a callee called with
        CALL8 is 8 + k).
    deep: it calls on into code that is not modelled; everything it may
        write (a2..a15 and two more windows) is taken as written.
    source: where the list comes from, for the reader."""

    def __init__(self, frame=32, writes=(), deep=False, source=""):
        self.frame, self.writes, self.deep, self.source = frame, tuple(writes), deep, source


UNKNOWN_CALLEE = Residue(deep=True, source="nothing known: taken as writing everything")
_DEEP = range(2, 40)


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
        self.track = None  # a StaleMemory, when loads of memory nobody wrote are recorded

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
        t = self.track
        if t is not None and t.lo <= addr < t.hi:
            t.read(addr, size, v)
        return v

    def write(self, addr, size, v):
        addr &= M32
        h = self._hook(addr)
        if h:
            h[3](addr, size, v & ((1 << (8 * size)) - 1))
            return
        for i in range(size):
            self._wb(addr + i, v >> (8 * i))
        t = self.track
        if t is not None and t.lo <= addr < t.hi:
            t.write(addr, size)

    def raw(self, addr, size):
        return bytes(self._rb(addr + i) for i in range(size))


class StaleMemory:
    """Loads of memory that nothing wrote before (module docstring,
    "Memory nobody wrote").

    ranges: (first, end, label) of the memory to watch; the label
        "stack" marks the range in which ENTRY makes frames stale.
    log: (address of the load, kind, place) -> [count, last value,
        address of the instruction that stored there last or None,
        last address]. kind is "stale" (stack, written before the frame
        began), "never" (not written since tracking began); place is
        the offset from the stack pointer for the stack and the address
        otherwise.
    on_read: when set, fn(addr, size, value, writer) for every load in
        a watched range outside the stack, whatever its state; writer
        is what tag() returned when the byte was stored, or None.
    tag: what to remember with a store; the default is the address of
        the storing instruction."""

    NEVER, LIVE, STALE = 0, 1, 2
    _AGE = bytes([0, 2, 2]) + bytes(range(3, 256))
    _LIVE = {n: bytes([1]) * n for n in (1, 2, 4)}

    def __init__(self, cpu, ranges, junk=None):
        self.cpu = cpu
        self.ranges = sorted(ranges)
        self.lo, self.hi = self.ranges[0][0], max(r[1] for r in self.ranges)
        self.stack = next(((lo, hi) for lo, hi, label in self.ranges if label == "stack"), (0, 0))
        self.shadow = {}
        self.writer = {}
        self.log = {}
        self.on_read = None
        self.tag = lambda: cpu.pc
        self.junk = random.Random(f"stale memory {junk}") if junk is not None else None

    def label(self, addr):
        for lo, hi, label in self.ranges:
            if lo <= addr < hi:
                return label
        return None

    def _page(self, addr):
        p = self.shadow.get(addr >> 12)
        if p is None:
            p = self.shadow[addr >> 12] = bytearray(4096)
        return p

    def write(self, addr, size):
        p, off = self._page(addr), addr & 0xFFF
        if off + size <= 4096:
            p[off:off + size] = self._LIVE.get(size) or bytes([1]) * size
        else:
            for i in range(size):
                self._page(addr + i)[(addr + i) & 0xFFF] = 1
        tag = self.tag()
        for i in range(size):
            self.writer[addr + i] = tag

    def read(self, addr, size, value):
        p, off = self.shadow.get(addr >> 12), addr & 0xFFF
        live = p is not None and off + size <= 4096 and p[off:off + size] == self._LIVE.get(size)
        in_stack = self.stack[0] <= addr < self.stack[1]
        if self.on_read is not None and not in_stack and self.label(addr):
            self.on_read(addr, size, value, self.writer.get(addr))
        if live:
            return
        label = self.label(addr)
        if label is None:
            return
        states = [self._page(addr + i)[(addr + i) & 0xFFF] for i in range(size)]
        if all(s == self.LIVE for s in states):
            return
        kind = "stale" if self.STALE in states else "never"
        bad = next(i for i, s in enumerate(states) if s != self.LIVE)
        place = (addr - self.cpu.r[1]) if in_stack else addr
        e = self.log.setdefault((self.cpu.pc, kind, place), [0, 0, None, 0, size, label])
        e[0] += 1
        e[1], e[2], e[3] = value, self.writer.get(addr + bad), addr

    def enter(self, new_sp, old_sp):
        """ENTRY: the frame new_sp..old_sp begins."""
        lo, hi = max(new_sp, self.stack[0]), min(old_sp, self.stack[1])
        if lo >= hi:
            return
        if self.junk is not None:
            self.cpu.mem.load(lo, self.junk.randbytes(hi - lo))
        a = lo
        while a < hi:
            b = min(hi, (a | 0xFFF) + 1)
            p = self._page(a)
            p[a & 0xFFF:(b - 1 & 0xFFF) + 1] = p[a & 0xFFF:(b - 1 & 0xFFF) + 1].translate(self._AGE)
            a = b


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
        self.code = {}        # addr -> (mnemonic, ops, length, in flash)
        self.symbols = {}     # name -> addr
        self.names = {}       # addr -> name
        self.func_hooks = {}  # addr -> fn(cpu, args) -> result or None
        self.frames = []
        self.r = [0] * 16
        self.ring = [0] * RING  # physical registers; the window in use lives in self.r
        self.wb = 0             # ring index of a0 of the running frame
        self.stale = "real"     # one of STALE_MODES, see the module docstring
        self.residue = {}       # addr of a hooked function -> Residue
        self.residue_names = [] # hooks that have left markers, by number
        self.junk_seed = 0
        self.junk_count = 0
        self.depth = 0          # calls by the host in progress
        self.stale_log = None   # when a dict: reads of registers not written here, see docstring
        self.defined = 0xFFFF   # bit k: a(k) was written or handed over in the running frame
        self.writer = [None] * RING   # with stale_log: who wrote each physical register last
        self._uses = {}
        self.sar = 0
        self.f = [0] * 16     # float registers, as raw single-precision bits
        self.lbeg = self.lend = None
        self.lcount = 0
        self.steps = 0
        self.flash_steps = 0  # of those, instructions marked "in flash" when loaded
        self.flash_lines = None   # when a set: the 32-byte lines of flash code executed (cache model)
        self.watch = {}       # addr of a function -> label: time its calls (spans)
        self.spans = []       # (label, snapshot at the call, snapshot at the return)
        self.snapshot = None  # fn() -> what a span records at each end
        self._open = []       # spans in progress: (label, depth of host calls, frames, snapshot)
        self.max_steps = 5_000_000
        self.cover = None     # set of executed addresses, when not None
        self.edges = None     # set of (address, next address) of taken paths, when not None (branch coverage)
        self.on_call = None   # fn(target address, depth), for call tracing
        self.pc = None        # address of the instruction being executed

    # -- loading -------------------------------------------------------

    def load_disassembly(self, text, flash=(), symbols=True):
        """flash: (first, end) address ranges of code that the chip runs
        from flash through the cache, not from RAM or ROM; such
        instructions are counted in flash_steps as well. symbols: enter
        the function names into self.symbols (for call by name)."""
        for line in text.splitlines():
            m = _LINE.match(line)
            if m:
                addr = int(m.group(1), 16)
                length = len(m.group(2).replace(" ", "")) // 2
                slow = any(lo <= addr < hi for lo, hi in flash)
                self.code[addr] = (m.group(3), _parse_ops(m.group(4)), length, slow)
            elif line.endswith(">:"):
                a, name = line[:-2].split(" <")
                if symbols:
                    self.symbols.setdefault(name, int(a, 16))
                self.names.setdefault(int(a, 16), name)

    def hook(self, target, fn, residue=None):
        addr = self.symbols[target] if isinstance(target, str) else target
        self.func_hooks[addr] = fn
        if residue is not None:
            self.residue[addr] = residue

    # -- registers nobody set ------------------------------------------

    def _junk(self):
        self.junk_count += 1
        h = hashlib.sha256(f"{self.junk_seed}:junk:{self.junk_count}".encode()).digest()
        return struct.unpack("<I", h[:4])[0]

    def _after_hook(self, target, r, n, ret, res):
        """Leave in the registers what the real function behind a hook
        would: r is the caller's window, n the size of the call."""
        d = self.residue.get(target, UNKNOWN_CALLEE)
        junk = self.stale == "junk"
        name = self.names.get(target) or f"{target:#x}"
        if name not in self.residue_names:
            self.residue_names.append(name)
        tag = self.residue_names.index(name)
        ring, base = self.ring, self.wb + n
        track = self.stale_log is not None

        def put(k, v):
            if n + k < 16:
                r[n + k] = v & M32
            else:
                ring[(base + k) % RING] = v & M32
            if track:
                self.writer[(base + k) % RING] = "hook " + name

        put(0, ret)
        put(1, r[1] - d.frame)
        results = 0 if res is None else 2 if isinstance(res, tuple) else 1
        for k in (_DEEP if d.deep or junk else d.writes):
            if 2 <= k < 2 + results:
                continue
            put(k, self._junk() if junk else 0xBAD00000 | (tag & 0xFFF) << 8 | (k & 0xFF))
        if track:
            for k in range(results):
                self.writer[(base + 2 + k) % RING] = "result of " + name
            # the caller owns a0..a(n-1); of the rest only a result is "set"
            self.defined = self.defined & ((1 << n) - 1) | ((1 << results) - 1) << (n + 2)

    def _note_stale(self, pc, k, value):
        e = self.stale_log.setdefault((pc, k), [0, 0, None])
        e[0] += 1
        e[1] = value
        e[2] = self.writer[(self.wb + k) % RING]

    # -- running -------------------------------------------------------

    def call(self, target, *args, sp=0x3FFE8000):
        """Call a function with up to six arguments and return its result."""
        addr = self.symbols[target] if isinstance(target, str) else target
        saved = (self.r, self.frames, self.lbeg, self.lend, self.lcount, self.wb, self.defined)
        given = len(args)
        args = [a & M32 for a in args] + [0] * (6 - len(args))
        hook = self.func_hooks.get(addr)
        if not self.depth:
            self._open = []      # a call that was abandoned leaves spans open
        label = self.watch.get(addr) if self.watch else None
        if label is not None:
            snap = self.snapshot()
        if hook:
            result = hook(self, args)
        else:
            # Start in the callee's own frame, as after a call8.
            ring = self.ring
            if self.stale == "zero":
                if self.depth:   # below the interrupted frame, not on top of it
                    sp = (self.r[1] - 0x100) & ~0xF
                self.r = [RETURN_TO_HOST | (2 << 30), sp] + args + [0] * 8
            else:
                if self.depth:
                    # called from host code that a hook runs (the compared
                    # implementation calling a ROM function): as if that code
                    # had a CALL8 frame of its own below the interrupted one
                    for i in range(16):
                        ring[(self.wb + i) % RING] = self.r[i]
                    self.wb = (self.wb + 16) % RING
                    sp = (self.r[1] - 0x100) & ~0xF
                else:
                    self.wb = 0
                    if self.stale == "junk":
                        ring[:] = [self._junk() for _ in range(RING)]
                        if self.stale_log is not None:
                            self.writer = ["the firmware, before the call"] * RING
                base = self.wb
                # argument registers the host did not set and a8..a15: what is there
                self.r = ([RETURN_TO_HOST | (2 << 30), sp] + args[:given]
                          + [ring[(base + i) % RING] for i in range(2 + given, 16)])
            self.defined = (1 << (2 + given)) - 1
            self.frames = []
            self.lbeg = self.lend = None
            self.lcount = 0
            self.depth += 1
            try:
                self._run(addr)
            finally:
                self.depth -= 1
            result = self.r[2]
            if self.stale != "zero":
                for i in range(16):
                    ring[(self.wb + i) % RING] = self.r[i]
        if label is not None:
            self.spans.append((label, snap, self.snapshot()))
        self.r, self.frames, self.lbeg, self.lend, self.lcount, self.wb, self.defined = saved
        return (result or 0) & M32

    def _run(self, pc):
        r = None
        mem = self.mem
        ring = self.ring
        zero = self.stale == "zero"
        track = self.stale_log is not None
        uses = self._uses
        watch = self.watch
        lines = self.flash_lines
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
            op, o, length, slow = ins
            if slow:
                self.flash_steps += 1
                if lines is not None:
                    lines.add(pc >> 5)
            nxt = pc + length
            r = self.r
            g = lambda k: r[o[k][1]]
            if track:
                u = uses.get(pc)
                if u is None:
                    u = uses[pc] = reg_use(op, o)
                for k in u[0]:
                    if not self.defined >> k & 1:
                        self._note_stale(pc, k, r[k])
                if op in _COND_MOVE:
                    c = r[o[2][1]]
                    if not {"moveqz": c == 0, "movnez": c != 0, "movltz": c >> 31 == 1, "movgez": c >> 31 == 0}[op]:
                        u = _NO_USE
                for k in u[1]:
                    self.defined |= 1 << k
                    self.writer[(self.wb + k) % RING] = pc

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
            elif op == "ssa8l":
                self.sar = (g(0) & 3) * 8
            elif op == "ssa8b":
                self.sar = 32 - (g(0) & 3) * 8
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
            elif op in ("loopnez", "loopgtz"):
                if g(0) == 0 or (op == "loopgtz" and s32(g(0)) < 0):
                    nxt = o[1]
                else:
                    self.lcount = (g(0) - 1) & M32
                    self.lbeg, self.lend = nxt, o[1]
            elif op in ("call8", "callx8", "call4", "callx4", "call12", "callx12"):
                n = int(re.sub(r"\D", "", op))
                target = g(0) if op.startswith("callx") else o[0]
                hook = self.func_hooks.get(target)
                if self.on_call:
                    self.on_call(target, len(self.frames))
                ret = (nxt & 0x3FFFFFFF) | ((n // 4) << 30)
                label = watch.get(target) if watch else None
                if hook:
                    if label is not None:
                        snap = self.snapshot()
                    res = hook(self, [r[n + 2 + i] for i in range(6)])
                    if label is not None:
                        self.spans.append((label, snap, self.snapshot()))
                    if isinstance(res, tuple):       # 64-bit result: low, high
                        r[n + 2], r[n + 3] = res[0] & M32, res[1] & M32
                    elif res is not None:
                        r[n + 2] = res & M32
                    if not zero:
                        self._after_hook(target, r, n, ret, res)
                else:
                    r[n] = ret
                    if label is not None:
                        self._open.append((label, self.depth, len(self.frames), self.snapshot()))
                    self.frames.append((r, n, self.lbeg, self.lend, self.lcount, self.defined,
                                        [self.writer[(self.wb + i) % RING] for i in range(n)] if track else None))
                    self.lbeg = self.lend = None
                    self.lcount = 0
                    if zero:
                        new = r[n:] + [0] * n
                    else:
                        wb = self.wb
                        for i in range(16):
                            ring[(wb + i) % RING] = r[i]
                        wb = self.wb = (wb + n) % RING
                        new = r[n:] + [ring[(wb + i) % RING] for i in range(16 - n, 16)]
                    if track:
                        self.writer[self.wb] = self.writer[(self.wb + 1) % RING] = pc
                        self.defined = self.defined >> n | 3
                    self.r = new
                    self.pending_sp = r[1]
                    nxt = target
            elif op == "entry":
                # callee stack pointer derives from the caller's a1
                old_sp = self.pending_sp if self.frames else r[1]
                r[o[0][1]] = (old_sp - o[1]) & M32
                if mem.track is not None:
                    mem.track.enter((old_sp - o[1]) & M32, old_sp)
            elif op in ("retw", "retw.n"):
                ret = r[0]
                if not self.frames:
                    if (ret & 0x3FFFFFFF) != RETURN_TO_HOST:
                        raise EmuError("return with empty frame stack")
                    return  # back to the host; result is in a2
                caller, n, self.lbeg, self.lend, self.lcount, cdef, tags = self.frames.pop()
                if self._open and self._open[-1][2] == len(self.frames) and self._open[-1][1] == self.depth:
                    label, _, _, snap = self._open.pop()
                    self.spans.append((label, snap, self.snapshot()))
                if not zero:
                    wb = self.wb
                    for i in range(16):
                        ring[(wb + i) % RING] = r[i]
                    wb = self.wb = (wb - n) % RING
                    for i in range(n):          # what a reload after a spill puts back
                        ring[(wb + i) % RING] = caller[i]
                if track:
                    if tags and not zero:
                        for i in range(n):
                            self.writer[(self.wb + i) % RING] = tags[i]
                    # the caller's own registers, and a result if the callee made one
                    self.defined = cdef & ((1 << n) - 1) | (self.defined & 0xC) << n
                caller[n:] = r[:16 - n]
                self.r = caller
                nxt = (ret & 0x3FFFFFFF) | (pc & 0xC0000000)
            else:
                raise EmuError(f"unimplemented instruction '{op}' at {pc:#010x} ({self.where(pc)})")

            # Zero-overhead loop: the loop-back belongs to falling into
            # LEND, not to arriving there. A taken branch or jump whose
            # target is LEND leaves the loop (compilers exit a counted
            # loop early that way, and may have reused the loop's own
            # registers by then); only the instruction just before LEND,
            # completing without a transfer, goes back to LBEG. A taken
            # branch to the very next instruction is not told apart
            # from falling through; no assembler emits one.
            if nxt == self.lend and self.lcount and nxt == pc + length:
                self.lcount -= 1
                nxt = self.lbeg
            if self.edges is not None:
                self.edges.add((pc, nxt))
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
