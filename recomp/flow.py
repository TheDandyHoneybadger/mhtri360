"""Where the guest's registers live in the C.

A function's registers are local variables, which the host's compiler can keep in its own registers. What passes from
one function to another is worked out for the whole program:

- the registers that a function reads before it writes them are its parameters, or, when there are too many or only a
  call by address could want them, are in the context;
- r14-r31 and f14-f31 that a function saves on entry and restores before it returns are its own: the saves are left out;
- its result is what a caller reads after a call: r3 or f1 is returned, the rest goes through the context.

A call by address, to the host or from it follows the console's calling convention, all in the context.
Sets of registers are numbers, with emit.py's bits; LR has one more, for the search only.
"""
from __future__ import annotations

import re
from collections import deque
from functools import lru_cache

import emit
from emit import CA, CR, CTR, F, P, bits, branch_target, condition, effects, linked, sext, simple

LR = 1 << 106
R1 = 1 << 1
LOW = (1 << 14) - 1
NONVOLATILE = (0xFFFFFFFF ^ LOW) | (0xFFFFFFFF ^ LOW) << F | (0xFFFFFFFF ^ LOW) << P | 7 << CR + 2
EVERY = (1 << 106) - 1 & ~emit.CONSTANT
VOLATILE = EVERY & ~NONVOLATILE & ~R1
RESULTS = 1 << 3 | 1 << 4 | 1 << F + 1 | 1 << P + 1
_args = lambda first, last, at=0: ((1 << last + 1) - (1 << first)) << at
BY_ADDRESS = _args(3, 12) | _args(1, 8, F) | _args(1, 8, P) | 1 << CR + 1   # what a call by address may want
TO_HOST = _args(3, 10) | _args(1, 8, F)
SMALL = 14
GPRS = [1, *range(3, 13), 0]
FPRS = [*range(F + 1, F + 14), *range(P + 1, P + 14)]
HOST = re.compile(r"\b(rt_fault|rt_unimplemented|rt_syscall|rt_call|RT_LOOP|rt_mfspr|rt_mtspr|rt_small_data)\(c\b")
LOCAL = re.compile(r"\bc->(r\[(?!2\]|13\])|f\[|ps1\[|cr\[|ca\b|ctr\b|so\b)")
# They leave by a jump into a handler, or belong to the debugger, which isn't there: nothing comes back from them with
# registers changed. Taken at their word they would put every function that could reach them on its guard.
NO_RETURN = re.compile(r"^(ExPPC_LongJump|ExPPC_ThrowHandler|__throw$|TRK(Save|Restore)Extended|TRKLoadContext|InitMetroTRK)")
HELPER = re.compile(r"^_*(save|rest)(gpr|fpr)_(\d+)$")

_effects = lru_cache(1 << 18)(lambda w, small: tuple(x & ~emit.CONSTANT if i < 2 else x for i, x in enumerate(effects(w, small))))


@lru_cache(1 << 18)
def to_local(s: str) -> str:
    s = HOST.sub(r"\1(@", LOCAL.sub(r"l.\1", s))
    return re.sub(r"\(c([,)])", r"(&l\1", s).replace("(@", "(c")


def names(m: int):
    while m:
        low = m & -m
        yield low.bit_length() - 1
        m ^= low


def place(n: int) -> str:
    if n < F:
        return f"r[{n}]"
    if n < P:
        return f"f[{n - F}].d"
    if n < CR:
        return f"ps1[{n - P}].d"
    return f"cr[{n - CR}]" if n < CR + 8 else "ca" if n == CR + 8 else "ctr"


def param(n: int) -> tuple[str, str]:
    return ("uint32_t", f"r{n}") if n < F else ("double", f"f{n - F}" if n < P else f"p{n - P}")


class Call:
    """kind: u a unit, h one that the host replaces, a by address, x unknown: it may use any register."""
    __slots__ = ("kind", "unit", "text")

    def __init__(self, kind, unit=None, text=""):
        self.kind, self.unit, self.text = kind, unit, text


class Insn:
    __slots__ = ("pc", "w", "kind", "to", "cond", "use", "put", "special", "small")


class Unit:
    """The code that is reached from one entry."""

    def __init__(self, flow: "Flow", entry: int):
        p = flow.p
        self.entry, self.start = entry, p.entries.get(entry, entry)
        self.words = p.code[self.start]
        self.end = self.start + 4 * len(self.words)
        self.insns: dict[int, Insn] = {}
        self.callers: set[Unit] = set()
        self.private = self.sealed = self.keep = self.live = self.weak = self.after = self.may = 0
        self.kept_lr: set[int] = set()
        self.dropped: dict[int, int] = {}
        self.uses_lr = self.loops = self.small = False
        self.again = False          # it calls itself, or what calls it
        self.hardware = 0           # the general registers that may hold a hardware register's address
        self.stamp = 0

    def build(self, flow: "Flow") -> None:
        leaders, todo = {self.entry}, [self.entry]
        while todo:
            pc = todo.pop()
            while pc not in self.insns:
                n = self.insns[pc] = flow.decode(self, pc)
                if n.kind == "goto" or n.kind == "switch":
                    leaders.update(n.to if n.kind == "switch" else (n.to,))
                    todo += n.to if n.kind == "switch" else (n.to,)
                    if n.kind == "goto" and n.to <= pc:
                        self.loops = True
                if n.w >> 26 == 31 and bits(n.w, 21, 30) == 146 and n.kind == "n":
                    self.loops = True
                if n.kind in ("goto", "ret", "tail", "switch"):
                    if not n.cond:
                        break
                    leaders.add(pc + 4)
                pc += 4
        self.order = sorted(self.insns)
        self.labels = leaders
        self.blocks: dict[int, list[Insn]] = {}
        self.next: dict[int, list[int]] = {}
        block = []
        for pc in self.order:
            n = self.insns[pc]
            if pc in leaders:
                block = self.blocks[pc] = []
                at = pc
            block.append(n)
            out = []
            if n.kind == "goto":
                out.append(n.to)
            elif n.kind == "switch":
                out += n.to
            if n.kind == "n" or n.kind == "call" or n.cond:
                out.append(pc + 4)
            self.next[at] = out
        self.calls = [n.to.unit for n in self.insns.values() if n.kind in ("call", "tail") and n.to.kind == "u"]


class Flow:
    def __init__(self, program):
        self.p = program
        p = program
        self.helpers = {e: h for e in {**dict.fromkeys(p.code), **p.entries} if (h := self.helper_at(e))}
        self.units = {e: Unit(self, e) for e in sorted(set(p.code) | set(p.entries))}
        for u in self.units.values():
            u.build(self)
        for u in self.units.values():
            u.hardware = self.hardware_in(u)
            for k in u.calls:
                k.callers.add(u)
        self.so = any(n.special and (n.w >> 26 == 31) and bits(n.w, 21, 30) not in (339, 533, 661)
                      for u in self.units.values() if p.names[u.start] not in p.replaced for n in u.insns.values())
        self.unlike: set[str] = set()   # those that the host was to do, but someone reads more from them than their result
        self.wanted: set[Unit] = set()  # the small functions that were written out since this was emptied
        self.base = {r: v for r in (2, 13) if (v := self.small_data(r)) is not None}
        self.find_private()
        self.worst = self.exposed()
        self.find_written()
        self.find_live()
        for u in self.units.values():
            self.convention(u)
        self.find_circles()
        for u in self.units.values():
            # small enough to be written out where it is called: what is left of it is less than the call
            u.small = (len(u.insns) <= SMALL and not u.loops and p.names[u.start] not in p.native and not u.uses_lr and u.order[0] == u.entry
                       and all(n.kind in ("n", "ret", "goto") and not n.special and n.pc not in p.linked for n in u.insns.values()))
        saving = [u for u in self.units.values() if u.private & NONVOLATILE or u.sealed or u.keep & NONVOLATILE]
        self.kept = sum(1 for u in saving if not u.sealed and not u.keep & NONVOLATILE), len(saving)
        for u in self.units.values():
            # with what it only hands on: the result of a call by address, an argument that its callee looks for in the context
            u.local = u.own | u.params | (1 << u.result if u.result is not None else 0)
            for k in u.calls:
                u.local |= k.params | (1 << k.result if k.result is not None else 0)

    # ---- the code ----
    def hardware_in(self, u: Unit) -> int:
        """The registers that are ever given the upper half of a hardware register's address in this function, and what is
        worked out from them. The SDK's own functions pass such addresses around: there it may be any."""
        p, found = self.p, 0
        if p.minus == "" and any(a <= u.entry < b for a, b in p.hardware):
            return 0xFFFFFFFF
        while True:
            old = found
            for n in u.insns.values():
                op = n.w >> 26
                if n.kind != "n":
                    continue
                if op == 15 and n.pc not in p.linked and 0xC800 <= n.w & 0xFFFF < 0xCE00 or n.use & found and op in (14, 15, 24, 25, 31) and not (
                        op == 31 and bits(n.w, 21, 30) in emit.MEM_X):
                    found |= n.put & 0xFFFFFFFF
                elif op in (36, 37) and bits(n.w, 11, 15) == 1 and found >> bits(n.w, 6, 10) & 1 and n.pc not in u.dropped:
                    return 0xFFFFFFFF       # put away on the stack
            if found == old:
                return found

    @staticmethod
    def is_near(u: Unit, w: int) -> bool:
        a, b = bits(w, 11, 15), bits(w, 16, 20)
        return not (u.hardware >> a & 1 or w >> 26 in (4, 31) and u.hardware >> b & 1)

    def helper_at(self, e: int):
        """(save?, first bit, first register, {register: place from r11}) of the compiler's helpers for many registers."""
        p = self.p
        start = p.entries.get(e, e)
        words = p.code[start][(e - start) // 4:]
        out, save = {}, None
        for w in words[:20]:
            if w == 0x4E800020:
                return (save, out) if out and max(out) % 32 == 31 else None
            op = w >> 26
            if op not in (32, 36, 50, 54) or bits(w, 11, 15) != 11 or save not in (None, op in (36, 54)):
                return None
            save = op in (36, 54)
            out[bits(w, 6, 10) + (F if op >= 50 else 0)] = sext(w & 0xFFFF, 16)
        return None

    @staticmethod
    def helper_named(name: str):
        m = HELPER.match(name)
        if not m:
            return None
        f, first = m[2] == "fpr", int(m[3])
        return m[1] == "save", {i + (F if f else 0): (-8 if f else -4) * (32 - i) for i in range(first, 32)}

    def small_data(self, reg: int):
        """The base's value, when one place alone in the program sets it: lis, then ori or addi to itself."""
        found, high = set(), None
        for u in self.units.values():
            for pc in u.order:
                w = u.insns[pc].w
                op, d, a = w >> 26, bits(w, 6, 10), bits(w, 11, 15)
                if op == 15 and d == reg and not a:
                    high = (w & 0xFFFF) << 16
                elif high is not None and (op == 24 and a == d == reg or op == 14 and a == d == reg):
                    found.add(high | w & 0xFFFF if op == 24 else (high + sext(w & 0xFFFF, 16)) & 0xFFFFFFFF)
                    high = None
                elif d == reg and op in (14, 7, 8, 12, 13) or a == reg and 20 <= op <= 29:
                    return None
        return found.pop() if len(found) == 1 else None

    def callee(self, t: int) -> Call:
        p = self.p
        if t in self.units:
            if t in p.names and p.names[t] in p.replaced:
                return Call("h", None, p.symbol(t))
            return Call("u", self.units[t])
        return Call("a", None, f"rt_call(c, {p.at(t)});")   # no function is there: the host says so when it comes to it

    def decode(self, u: Unit, pc: int) -> Insn:
        p, n = self.p, Insn()
        n.pc, n.to, n.cond, n.use, n.put, n.special, n.small, n.kind = pc, None, "", 0, 0, False, False, "n"
        if pc >= u.end:
            n.w, n.kind, n.to = 0, "tail", self.callee(pc)
            return n
        w = n.w = u.words[(pc - u.start) // 4]
        op, link = w >> 26, w & 1
        kind = p.linked.get(pc)
        if kind is not None:
            if op == 18:
                n.kind = "call" if link else "tail"
                name = p.imports.get(pc)
                n.to = Call("a" if name and not self.helper_named(name) and not name.endswith("_x") else "x", None,
                            f"rt_call(c, rt_branch_target(rt_mem_word({p.at(pc)}), {p.at(pc)}));")
                n.to.unit = self.helper_named(name) if name else None
                return n
            n.small = kind == p.SDA21
            n.use, n.put, n.special = _effects(w, n.small)
            return n
        xo = bits(w, 21, 30)
        t = p.target(w, pc)
        if t is None and not (op == 19 and xo in (16, 528)):
            n.use, n.put, n.special = _effects(w, False)
            return n
        if op != 18:
            n.cond = condition(w)
            bo = bits(w, 6, 10)
            if not bo & 4:
                n.use = n.put = CTR
            if not bo & 16:
                n.use |= 1 << CR + (bits(w, 11, 15) >> 2)
        if t is not None:
            if not link and u.start <= t < u.end:
                n.kind, n.to = "goto", t
            else:
                n.kind, n.to = "call" if link else "tail", self.callee(t)
        elif xo == 16 and not link:
            n.kind = "ret"
        else:
            reg = "lr" if xo == 16 else "ctr"
            n.use |= CTR if xo == 528 else 0
            u.uses_lr |= xo == 16
            text = f"rt_call(c, {'c->lr' if xo == 16 else 'l.ctr'} & ~3u);"
            inner = p.inner.get(u.start)
            if link or not inner or xo == 16:
                n.kind, n.to = "call" if link else "tail", Call("a", None, text)
            else:
                n.kind, n.to = "switch", sorted(inner)
        return n

    # ---- registers that a function saves and restores ----
    def save_of(self, n: Insn, helper):
        """({register: place}, base register, save?) when the instruction could save or restore r14-r31, f14-f31."""
        if helper:
            return helper[1], 11, helper[0]
        w, op = n.w, n.w >> 26
        d, a = bits(w, 6, 10), bits(w, 11, 15)
        if n.kind != "n" or d < 14 or not a or n.small:
            return None
        if op in (32, 36, 50, 54):
            return {d + (F if op >= 50 else 0): sext(w & 0xFFFF, 16)}, a, op in (36, 54)
        if op in (46, 47):
            at = sext(w & 0xFFFF, 16)
            return {i: at + 4 * (i - d) for i in range(d, 32)}, a, op == 47
        if op in (56, 60) and not w >> 12 & 15:
            return {d + P: sext(w & 0xFFF, 12)}, a, op == 60
        return None

    def helper(self, n: Insn):
        if n.kind == "call" and not n.cond:
            if n.to.kind == "x" and n.to.unit:
                return n.to.unit
            t = n.to.unit.entry if n.to.kind == "u" else None
            return self.helpers.get(t)
        return None

    def privacy(self, u: Unit) -> tuple[int, int]:
        """Finds the saves; returns the callers' registers that the function may leave changed, and those that it uses."""
        slots: dict[int, set[int]] = {}
        entry = {u.entry: (0, ((1, 0),))}
        state, todo = dict(entry), deque([u.entry])
        frame = any(bits(n.w, 6, 10) == bits(n.w, 11, 15) == 1 and (n.w >> 26 == 37 or n.w >> 26 == 31 and bits(n.w, 21, 30) == 183)
                    for n in u.insns.values())
        guard = NONVOLATILE | R1 | LR
        helper = {n.pc: h for n in u.insns.values() if n.kind == "call" and (h := self.helper(n))}
        exits = read = 0
        saves: list = []
        own_lr: set[int] = set()
        late_lr = False

        def pair_by_index(n: Insn, sym):
            """psq_stx and psq_lx at a number in a register, as in a frame too large for psq_st."""
            w = n.w
            d, a, b, xo = bits(w, 6, 10), bits(w, 11, 15), bits(w, 16, 20), bits(w, 25, 30)
            if w >> 26 != 4 or xo not in (6, 7) or bits(w, 21, 24) or d < 14 or not a or CONST + b not in sym:
                return None
            return {d + P: sym[CONST + b]}, a, xo == 7

        CONST = 1000        # sym: a register's distance from r1 at entry; CONST + the register: its value

        def run(at: int, final: bool):
            nonlocal exits, read, late_lr
            dirty, sym = state[at]
            sym = dict(sym)
            for n in u.blocks[at]:
                h = helper.get(n.pc)
                s = self.save_of(n, h) or pair_by_index(n, sym)
                pair = not h and n.w >> 26 in (4, 56, 60)
                if s and s[1] in sym:
                    regs, base = s[0], sym[s[1]]
                    if s[2]:
                        good = all(not dirty >> r & 1 for r in regs)
                        if good:
                            for r, off in regs.items():
                                slots.setdefault(r, set()).add(base + off)
                            if final:
                                saves.append((n.pc, regs))
                            if h:
                                dirty |= LR
                            if pair and final and dirty >> bits(n.w, 6, 10) + F & 1:
                                read |= 1 << bits(n.w, 6, 10) + F
                            continue
                    elif all(slots.get(r) == {base + off} for r, off in regs.items()):
                        for r in regs:
                            dirty &= ~(1 << r)
                            if pair:
                                dirty |= 1 << r - P + F
                            elif F <= r < P:    # lfd leaves the other half undefined: SDK code saves no more (PSMTXConcat)
                                dirty &= ~(1 << r - F + P)
                            sym.pop(r, None)
                        if final:
                            saves.append((n.pc, regs))
                        if h:
                            dirty |= LR
                        continue
                w, op = n.w, n.w >> 26
                use, put = n.use, n.put
                if n.kind in ("call", "tail"):
                    if n.to.kind == "x":
                        use |= NONVOLATILE
                        put |= NONVOLATILE | R1
                    elif n.to.kind == "u":
                        put |= n.to.unit.keep
                        use |= n.to.unit.live & NONVOLATILE
                    if n.kind == "call":
                        put |= LR
                if final:
                    read |= use & ~dirty & NONVOLATILE
                if n.kind == "n":
                    d, a = bits(w, 6, 10), bits(w, 11, 15)
                    if op == 31 and bits(w, 21, 30) == 339 and (bits(w, 16, 20) << 5 | a) == 8 and final:
                        if dirty & LR or d:
                            late_lr = True
                        else:
                            own_lr.add(n.pc)
                    if op == 31 and bits(w, 21, 30) == 467 and (bits(w, 16, 20) << 5 | a) == 8:
                        dirty |= LR
                    new = None
                    if op == 14 and not a and not n.small and n.pc not in self.p.linked:
                        new = (CONST + d, sext(w & 0xFFFF, 16))
                    elif op == 14 and a and a in sym:
                        new = (d, sym[a] + sext(w & 0xFFFF, 16))
                    elif op == 37 and a == 1 and 1 in sym:
                        new = (1, sym[1] + sext(w & 0xFFFF, 16))
                    elif op == 31 and bits(w, 21, 30) == 444 and d == bits(w, 16, 20) and d in sym:
                        new = (a, sym[d])
                    elif op == 32 and a == 1 and not w & 0xFFFF and frame:
                        new = (d, 0)
                    for r in names(put & 0xFFFFFFFF):
                        sym.pop(r, None)
                        sym.pop(CONST + r, None)
                    if new:
                        sym[new[0]] = new[1]
                        if new[0] == 1:
                            put &= ~R1
                elif n.kind in ("call", "tail"):
                    for r in list(sym):
                        if r >= CONST or r < 14 and r != 1 or put >> r & 1:
                            sym.pop(r)
                dirty |= put & guard
                if n.kind in ("ret", "tail"):
                    exits |= dirty | (0 if sym.get(1) == 0 else R1)
                elif n.kind == "switch":
                    exits |= dirty | (0 if sym.get(1) == 0 else R1)
            return dirty, tuple(sorted(sym.items()))

        while todo:
            at = todo.popleft()
            dirty, sym = run(at, False)
            for t in u.next[at]:
                if t not in state:
                    state[t] = (dirty, sym)
                else:
                    d0, s0 = state[t]
                    new = (d0 | dirty, s0 if s0 == sym else tuple(x for x in s0 if x in sym))
                    if new == state[t]:
                        continue
                    state[t] = new
                if t not in todo:
                    todo.append(t)
        exits = read = 0
        for at in state:
            run(at, True)
        bad = (exits | read) & NONVOLATILE | sum(1 << r for r, s in slots.items() if len(s) > 1)
        for n in u.insns.values():       # what a callee takes or leaves in them goes through the context
            if n.kind in ("call", "tail") and n.pc not in helper:
                bad |= NONVOLATILE if n.to.kind == "x" else (n.to.unit.live | n.to.unit.keep) & NONVOLATILE if n.to.kind == "u" else 0
        saved = 0
        for _, regs in saves:
            for r in regs:
                saved |= 1 << r
        changed = True
        while changed:
            changed = False
            for _, regs in saves:
                m = 0
                for r in regs:
                    m |= 1 << r | (1 << r - P + F if r >= P else 0)
                if m & bad and m & ~bad:
                    bad |= m
                    changed = True
        u.dropped = {pc: 1 for pc, regs in saves if not any(bad >> r & 1 for r in regs)}
        u.own_lr = own_lr
        u.uses_lr |= late_lr
        written = 0
        for n in u.insns.values():
            if n.pc not in u.dropped:
                written |= n.put
        u.private = (written & NONVOLATILE | R1) & ~bad & ~(exits & R1)
        # saved and put back, but a callee uses them: they pass through the context, and callers see nothing of it
        u.sealed = bad & ~exits & ~read
        return exits & (NONVOLATILE | R1), read

    def find_private(self) -> None:
        todo = deque(self.units.values())
        waiting = set(todo)
        while todo:
            u = todo.popleft()
            waiting.discard(u)
            keep, live = self.privacy(u)
            if NO_RETURN.match(self.p.names[u.start]):
                keep = live = 0
            keep, live = keep | u.keep, live | u.live
            if (keep, live) != (u.keep, u.live):
                u.keep, u.live = keep, live
                for k in u.callers - waiting:
                    waiting.add(k)
                    todo.append(k)

    def exposed(self, most: int = 40) -> list[str]:
        """The functions that break the convention by themselves, those that the most others suffer from first."""
        out = []
        for u in self.units.values():
            own = u.keep | u.live
            for n in u.insns.values():
                if n.kind in ("call", "tail"):
                    own &= ~((n.to.unit.keep | n.to.unit.live) if n.to.kind == "u" else NONVOLATILE if n.to.kind == "x" else 0)
            if own and u.entry not in self.helpers:
                seen, todo = {u}, [u]
                while todo:
                    for k in todo.pop().callers:
                        if k not in seen and (k.keep | k.live | k.sealed) & own:
                            seen.add(k)
                            if (k.keep | k.live) & own:
                                todo.append(k)
                regs = " ".join(place(r).replace("[", "").replace("]", "") for r in names(own))
                out.append((len(seen) - 1, f"{self.p.names[u.start]}: {len(seen) - 1} others, {regs[:120]}"))
        return [s for n, s in sorted(out, key=lambda x: -x[0])[:most] if n]

    def find_circles(self) -> None:
        """The functions that may call themselves: any depth of calls goes through one of them, or through rt_call."""
        def calls(u):
            return iter({n.to.unit for n in u.insns.values() if n.kind in ("call", "tail") and n.to.kind == "u"})

        at, low, held, on = {}, {}, [], set()
        for first in self.units.values():
            if first in at:
                continue
            at[first] = low[first] = len(at)
            held.append(first)
            on.add(first)
            path = [(first, calls(first))]
            while path:
                u, rest = path[-1]
                k = next(rest, None)
                if k is None:
                    path.pop()
                    if path:
                        low[path[-1][0]] = min(low[path[-1][0]], low[u])
                    if low[u] == at[u]:
                        ring = held[held.index(u):] if held[-1] is not u else [u]
                        del held[-len(ring):]
                        on.difference_update(ring)
                        if len(ring) > 1:
                            for k in ring:
                                k.again = True
                elif k is u:
                    u.again = True
                elif k not in at:
                    at[k] = low[k] = len(at)
                    held.append(k)
                    on.add(k)
                    path.append((k, calls(k)))
                elif k in on:
                    low[u] = min(low[u], at[k])

    # ---- what a function may change ----
    def find_written(self) -> None:
        for u in self.units.values():
            u.own = u.may = 0
            for n in u.insns.values():
                if n.pc in u.dropped:
                    continue
                u.own |= n.use | n.put
                u.may |= n.put
                if n.kind in ("call", "tail", "switch"):
                    u.may |= 0 if n.kind != "switch" and n.to.kind == "u" else EVERY if n.kind != "switch" and n.to.kind == "x" else VOLATILE
            u.may &= ~(u.private | u.sealed)
            u.live = 0
        todo = deque(self.units.values())
        while todo:
            u = todo.popleft()
            for k in u.callers:
                new = u.may & ~(k.private | k.sealed | k.may)
                if new:
                    k.may |= new
                    todo.append(k)

    # ---- what it reads, and what is read after it ----
    def before(self, u: Unit, n: Insn, live: int, weak: int, note=None) -> tuple[int, int]:
        """What is live before a call, from what is after."""
        k = n.to
        if k.kind == "u":
            k = k.unit
            if note and live & k.may & ~k.after:
                note(k, live & k.may)
            first = (live & ~k.may | k.live, weak & ~k.may | k.weak)
        elif k.kind == "x":
            first = (EVERY, 0)
        else:
            first = (live & ~VOLATILE, BY_ADDRESS if k.kind == "a" else TO_HOST)
        if n.cond:
            first = (first[0] | live, first[1] | weak)
        return first[0] | n.use, first[1]

    def at_exit(self, u: Unit) -> tuple[int, int]:
        live = (u.after | NONVOLATILE) & u.may | u.sealed
        return live, RESULTS & u.may & ~live

    def through(self, u: Unit, at: int, live: int, weak: int, note=None, seen=None) -> tuple[int, int]:
        done = self.at_exit(u)
        for n in reversed(u.blocks[at]):
            kind = n.kind
            if n.pc in u.dropped:
                continue
            if kind == "n":
                live, weak = live & ~n.put | n.use, weak & ~n.put
                continue
            if kind == "call":
                if seen is not None:
                    seen[n.pc] = live, weak
                live, weak = self.before(u, n, live, weak, note)
                continue
            after = (live, weak) if n.cond or kind in ("goto", "switch") else (0, 0)
            if kind == "ret":
                live, weak = after[0] | done[0], after[1] | done[1]
            elif kind == "tail":
                if seen is not None:
                    seen[n.pc] = done
                cond, n.cond = n.cond, ""
                x = self.before(u, n, *done, note)
                n.cond = cond
                live, weak = after[0] | x[0], after[1] | x[1]
            elif kind == "switch":
                live, weak = live | done[0] & ~VOLATILE, weak | BY_ADDRESS
            live, weak = live & ~n.put | n.use, weak & ~n.put
        return live, weak

    def solve(self, u: Unit, note=None) -> dict[int, tuple[int, int]]:
        into = {at: (0, 0) for at in u.blocks}
        order = sorted(u.blocks, reverse=True)
        changed = True
        while changed:
            changed = False
            for at in order:
                live = weak = 0
                for t in u.next[at]:
                    live |= into[t][0]
                    weak |= into[t][1]
                new = self.through(u, at, live, weak, note)
                if new != into[at]:
                    into[at] = new
                    changed = True
        return into

    def find_live(self) -> None:
        todo = deque(reversed(self.units.values()))
        waiting = set(todo)

        def push(k):
            if k not in waiting:
                waiting.add(k)
                todo.append(k)

        def note(k, m):
            k.after |= m
            push(k)

        while todo:
            u = todo.popleft()
            waiting.discard(u)
            live, weak = self.solve(u, note)[u.entry]
            live = live & ~u.sealed | u.live
            weak = (weak | u.weak) & ~live
            if (live, weak) != (u.live, u.weak):
                u.live, u.weak = live, weak
                for k in u.callers:
                    push(k)

    def convention(self, u: Unit) -> None:
        params = [r for r in GPRS if u.live >> r & 1][:7] + [r for r in FPRS if u.live >> r & 1][:8]
        u.param_list, u.params = params, sum(1 << r for r in params)
        out = u.may & (RESULTS | NONVOLATILE | u.after) | u.sealed
        want = u.after & u.may
        f1 = 1 << F + 1
        u.result = F + 1 if want & f1 and not want & 8 else 3 if out & 8 else F + 1 if out & f1 and not out & 8 else None
        u.out = out & ~(1 << u.result) if u.result is not None else out

    # ---- C ----
    def head(self, u: Unit, name: str = "x") -> str:
        kind = "void" if u.result is None else "uint32_t" if u.result == 3 else "double"
        return f"{kind} {name}{self.p.symbol(u.entry)}(" + ", ".join(["Ctx *c"] + [" ".join(param(r)) for r in u.param_list]) + ")"

    def give(self, u: Unit, where: str) -> str:
        return ", ".join(["c"] + [f"{where}{place(r)}" for r in u.param_list])

    def door(self, u: Unit, name: str) -> str:
        """The function as the host and calls by address know it."""
        result = "" if u.result is None else f"c->{place(u.result)} = "
        return f"void {name}(Ctx *c) {{ {result}x{self.p.symbol(u.entry)}({self.give(u, 'c->')}); }}\n"

    def store(self, m: int) -> str:
        return " ".join(f"c->{place(r)} = l.{place(r)};" for r in names(m))

    def load(self, m: int) -> str:
        return " ".join(f"l.{place(r)} = c->{place(r)};" for r in names(m))

    def call(self, u: Unit, n: Insn, dirty: int, recent: int, after: tuple[int, int]) -> tuple[str, int, int]:
        """C for a call; the registers whose value in the context is old before it, and those set since the last call."""
        k, wanted = n.to, (after[0] | after[1]) & u.local
        if k.kind == "u":
            k = k.unit
            first = ((k.live & ~k.params) & dirty | k.weak & recent) & u.local & ~k.params
            if k.small:
                self.wanted.add(k)
            text = f"{'i' if k.small else 'x'}{self.p.symbol(k.entry)}({self.give(k, 'l.')});"
            if k.result is not None:
                text = f"l.{place(k.result)} = {text}"
            back = k.out & ~k.sealed & wanted
            changed = k.may
        elif k.kind == "x":
            first, back, text, changed = dirty & u.local, wanted & EVERY, k.text, EVERY
        else:
            first = (BY_ADDRESS if k.kind == "a" else TO_HOST) & recent & u.local
            text, back, changed = k.text if k.kind == "a" else f"{k.text}(c);", wanted & VOLATILE, VOLATILE
        s = " ".join(x for x in (self.store(first & ~R1), text, self.load(back)) if x)
        if back & R1:
            back &= ~R1
        dirty = dirty & ~first & ~changed
        recent &= ~changed      # what a callee leaves alone may still be an argument of the next call: the save helpers do
        if k is not n.to and k.result is not None:
            dirty |= 1 << k.result
            recent |= 1 << k.result
        return s, dirty, recent

    def leave(self, u: Unit, dirty: int) -> str:
        s = self.store(u.out & u.local & dirty & ~R1)
        if u.loops:
            s = f"RT_LOOPS_END(); {s}"
        return f"{s + ' ' if s else ''}return{'' if u.result is None else f' l.{place(u.result)}'};"

    def walk(self, u: Unit, at: int, dirty: int, recent: int, seen, out=None) -> tuple[int, int]:
        p = self.p
        for n in u.blocks[at]:
            pc = n.pc
            if out is not None and pc in u.labels:
                out.append(f"L_{pc:08X}:;")
            if pc in u.dropped:
                continue
            kind, s = n.kind, None
            if kind == "n":
                put = n.put & ~R1
                dirty |= put
                recent |= put
                s = self.text(u, n) if out is not None else None
            elif kind == "goto":
                s = f"{'RT_LOOP(c); ' if n.to <= pc else ''}goto L_{n.to:08X};"
            elif kind == "ret":
                s = self.leave(u, dirty)
            elif kind == "switch":
                far = Insn()
                far.to, far.cond = Call("a", None, "rt_call(c, l.ctr & ~3u);"), ""
                t, d, _ = self.call(u, far, dirty, recent, self.at_exit(u))
                cases = " ".join(f"case 0x{a:08X}u: goto L_{a:08X};" for a in n.to)
                s = f"switch (l.ctr{p.minus}) {{ {cases} default: {t} {self.leave(u, d)} }}"
            else:
                t, d, r = self.call(u, n, dirty, recent, seen[pc])
                if kind == "call":
                    s = t if n.to.kind == "u" and n.to.unit.small else f"c->lr = {p.at(pc + 4)}; {t}"
                    dirty, recent = (dirty | d, recent | r) if n.cond else (d, r)
                else:
                    s = f"{t} {self.leave(u, d)}"
            if out is not None and s:
                out.append("    " + (f"if ({to_local(n.cond)}) {{ {s} }}" if n.cond else s))
        return dirty, recent

    def text(self, u: Unit, n: Insn) -> str | None:
        p, w, pc = self.p, n.w, n.pc
        op, xo = w >> 26, bits(w, 21, 30)
        if op == 31 and xo in (339, 467) and (bits(w, 16, 20) << 5 | bits(w, 11, 15)) == 8:
            if pc in u.own_lr:       # the frame shows whose it is; nothing returns by it
                return f"l.r[{bits(w, 6, 10)}] = {p.at(u.entry)};"
            if xo == 467 and not u.uses_lr:
                return None
        if pc in p.linked:
            s = linked(w, p.at(pc), n.small)
        else:
            s = simple(w, self.is_near(u, w))
        if s is None:
            p.missing.setdefault((op, xo), []).append((pc, w, p.names[u.start]))
            return f"rt_unimplemented(c, {p.at(pc)}, 0x{w:08X}u);"
        if op in (3, 31) and pc not in p.linked:
            s = s.replace("PC", p.at(pc))
        for reg, value in self.base.items():
            if f"c->r[{reg}]" in s:
                s = re.sub(rf"c->r\[{reg}\](?! =)", f"0x{value:X}u", s)
        s = to_local(s)
        if n.special:
            s = f"rt_in(&l, c); {s} rt_out(&l, c);"
        if n.put & R1:
            s += " c->r[1] = l.r[1];"
        return s

    def native(self, u: Unit) -> str | None:
        """A function that the host does in its own way, on the same registers: nobody may look at what else it leaves."""
        does = self.p.native.get(self.p.names[u.start])
        if not does or u.entry != u.start:
            return None
        if u.after & u.may & ~(1 << F + 1 | 1 << P + 1 if does[1] == "f" else 0):
            self.unlike.add(self.p.names[u.start])
            return None
        extra = " (void)r1;" if u.params & R1 else ""
        if does[1] == "f":      # of f1, into f1
            given = "f1" if u.params >> F + 1 & 1 else "c->f[1].d"
            both = f" c->ps1[1].d = {'f1' if u.result == F + 1 else 'c->f[1].d'};" if u.out >> P + 1 & 1 else ""
            does = (f"f1 = {does[0]}({given});{both} return f1;" if u.result == F + 1 else
                    f"c->f[1].d = {does[0]}({given});{both}{' return 0;' if u.result == 3 else ''}")
            if u.result == F + 1 and not u.params >> F + 1 & 1:
                does = "double " + does
        else:
            given = ", ".join(f"r{i}" if u.params >> i & 1 else f"c->r[{i}]" for i in range(3, 3 + int(does[1])))
            does = f"{does[0]}({given});{'' if u.result is None else ' return 0;'}"
        return f"/* {self.p.names[u.start]} */\n{self.head(u)}\n{{\n    (void)c;{extra}\n    {does}\n}}\n"

    def inline(self, u: Unit) -> str:
        """The same function again, for the file that calls it."""
        text = self.function(u)
        return "static inline __attribute__((always_inline, unused)) " + text[text.index("\n") + 1:].replace(self.head(u), self.head(u, "i"), 1)

    def function(self, u: Unit) -> str:
        p = self.p
        start = u.start
        if text := self.native(u):
            return text
        out = [f"/* {p.names[start]}{f' + 0x{u.entry - start:X}' if u.entry != start else ''} */", self.head(u), "{"]
        if u.again:
            out.append(f"    if (RT_DEEP(c)) return{'' if u.result is None else ' 0'};")
        out.append("    Ctx l;")
        if p.minus:
            out.append(f"    uint32_t m = rt_modules[{p.index}].base; (void)m;")
        out.append(f"    l.so = {'c->so & 1' if self.so else '0'}; (void)l;")
        if u.loops:
            out.append("    int polls = rt_poll_count;")
        first = " ".join(f"l.{place(r)} = {param(r)[1]};" for r in u.param_list)
        rest = self.load((u.live | u.weak | u.sealed) & u.local & ~u.params)
        out += [f"    {x}" for x in (first, rest) if x]
        if u.order[0] != u.entry:
            out.append(f"    goto L_{u.entry:08X};")
        seen: dict = {}
        into = self.solve(u)
        for at in u.blocks:
            live = weak = 0
            for t in u.next[at]:
                live |= into[t][0]
                weak |= into[t][1]
            self.through(u, at, live, weak, None, seen)
        given = u.params & ~R1
        state, todo = {u.entry: (given, given)}, [u.entry]
        while todo:
            at = todo.pop()
            d, r = self.walk(u, at, *state[at], seen)
            for t in u.next[at]:
                old = state.get(t)
                new = (d | old[0], r | old[1]) if old else (d, r)
                if new != old:
                    state[t] = new
                    todo.append(t)
        for at in sorted(u.blocks):
            self.walk(u, at, *state[at], seen, out)
        return "\n".join(out) + "\n}\n"
