"""RSO modules: the parts of the game that it loads from the disc and links itself, at an address known only then.

Here a module's addresses are offsets in its file. Its code is recompiled once, to C that adds the address it was
loaded at; what the game's linker writes into an instruction is read from the guest's memory when it runs.
"""
from __future__ import annotations

import bisect
import struct
from dataclasses import dataclass, field

from emit import bits, branch_target

ADDR24, REL24, SDA21 = 2, 10, 109
IMM16, REL14 = (3, 4, 5, 6), (11, 12, 13)
HEADER = 0x58


@dataclass
class Module:
    name: str                                   # the name of its build, which the file carries: "map00.plf"
    code_start: int
    code_end: int
    words: dict[int, int]                       # the code, with branches inside the module resolved
    linked: dict[int, int] = field(default_factory=dict)  # instruction -> relocation type, when the game's linker completes it
    names: dict[int, str] = field(default_factory=dict)   # exported functions
    imports: dict[int, str] = field(default_factory=dict)  # of those, the name in another program that it means
    pointers: set[int] = field(default_factory=set)       # code whose address is taken: functions and jump table targets


def read(blob: bytes) -> Module:
    if len(blob) < HEADER:
        raise ValueError("not an RSO: shorter than its header")
    h = struct.unpack_from(">8I4B13I", blob)
    count, info, name_at, name_size = h[2:6]
    if not 0 < count < 256 or info + 8 * count > len(blob):
        raise ValueError("not an RSO: no section table")
    sections = [struct.unpack_from(">2I", blob, info + 8 * i) for i in range(count)]
    prolog_section, epilog_section, unresolved_section = h[8:11]
    prolog, epilog, unresolved, int_at, int_size, ext_at, ext_size, exp_at, exp_size, exp_names = h[12:22]
    imp_at, imp_size, imp_names = h[22:25]
    start, size = sections[prolog_section]
    if not prolog_section or start & 3 or not start or start + size > len(blob):
        raise ValueError("an RSO without code")
    end = start + (size & ~3)

    def text(at: int) -> str:
        return blob[at:blob.index(b"\0", at)].decode("latin-1")

    name = blob[name_at:name_at + name_size].split(b"\0")[0].decode("latin-1").replace("\\", "/").rsplit("/", 1)[-1]
    m = Module(name, start, end, {start + 4 * i: w for i, w in enumerate(struct.unpack_from(f">{(end - start) // 4}I", blob, start))})
    for at in range(exp_at, exp_at + exp_size, 16):
        s, value, section, _ = struct.unpack_from(">4I", blob, at)
        if section == prolog_section and value < size and not value & 3:
            m.names.setdefault(start + value, text(exp_names + s))
    for section, value, n in ((prolog_section, prolog, "_prolog"), (epilog_section, epilog, "_epilog"),
                              (unresolved_section, unresolved, "_unresolved")):
        if section == prolog_section:
            m.names.setdefault(start + value, n)
    for table, length, internal in ((int_at, int_size, True), (ext_at, ext_size, False)):
        for at in range(table, table + length, 12):
            where, i, addend = struct.unpack_from(">3I", blob, at)
            kind, i = i & 0xFF, i >> 8
            target = (sections[i][0] + addend) & 0xFFFFFFFF if internal else None
            in_code = target is not None and i == prolog_section and start <= target < end and not target & 3
            if in_code and kind not in (REL24, *REL14, 5, 6):
                m.pointers.add(target)
            if not start <= where < end or not kind:
                continue
            pc = where & ~3
            if in_code and kind == REL24:
                m.words[pc] = m.words[pc] & 0xFC000003 | (target - pc) & 0x03FFFFFC
            elif in_code and kind in REL14:
                m.words[pc] = m.words[pc] & 0xFFFF0003 | (target - pc) & 0xFFFC
            elif kind in (ADDR24, REL24, SDA21) or kind in IMM16 and where & 3 == 2:
                m.linked[pc] = kind
                if not internal and 12 * i < imp_size:
                    m.imports[pc] = text(imp_names + struct.unpack_from(">I", blob, imp_at + 12 * i)[0])
            else:
                raise ValueError(f"{name}: relocation of type {kind} in the code at {where:#x}")
    return m


def local_branch(m: Module, pc: int) -> int | None:
    t = branch_target(m.words[pc], pc) if pc not in m.linked else None
    return t if t is not None and m.code_start <= t < m.code_end else None


def functions(m: Module) -> dict[int, int]:
    """Function starts and ends. Known: exports and the targets of calls. An address that data holds is a function's
    unless it is a jump table's: then the code around it falls or branches across it."""
    calls = {t for pc, w in m.words.items() if w & 1 and (t := local_branch(m, pc)) is not None}
    known = sorted({m.code_start, *m.names, *calls})
    region = lambda a: bisect.bisect_right(known, a) - 1
    guesses = sorted(m.pointers - set(known))
    crossed: set[int] = set()
    for pc, w in m.words.items():
        t = local_branch(m, pc)
        if t is None or w & 1 or region(t) != region(pc):
            continue
        lo, hi = min(pc + 4, t), max(pc, t)
        crossed.update(guesses[bisect.bisect_left(guesses, lo):bisect.bisect_right(guesses, hi)])

    def ends(w: int) -> bool:  # nothing goes on after this word: padding, b, blr, bctr
        return not w or w >> 26 == 18 and not w & 1 or w >> 26 == 19 and bits(w, 21, 30) in (16, 528) and bits(w, 6, 10) & 20 == 20

    starts = sorted({*known, *(g for g in guesses if g not in crossed and ends(m.words[g - 4]))})
    out = {}
    for s, e in zip(starts, starts[1:] + [m.code_end]):
        while e > s + 4 and not m.words[e - 4] and e - 4 not in m.linked:
            e -= 4
        out[s] = e
    return out
