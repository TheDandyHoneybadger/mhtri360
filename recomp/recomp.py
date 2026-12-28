"""Recompiles a DOL to C.

    python3 recomp/recomp.py --dol orig/RMHE08/sys/main.dol --symbols <decomp>/config/RMHE08/symbols.txt --out build/gen

The output holds the game's code: it stays on the machine that made it (build/ is ignored by git).
"""
from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import struct
from pathlib import Path

import dol as dolfile
import symbols
import rso
from emit import bits, branch_target
from flow import Flow


class Program:
    minus = ""  # from a guest address to those of this program
    linked: dict = {}  # instructions that the game's linker completes, and the names they mean
    imports: dict = {}
    hardware: list = []       # where the code that handles the hardware is
    native: dict = {}         # name -> (the host's function, how many of r3, r4... it takes)
    SDA21 = rso.SDA21

    def __init__(self, dol: dolfile.Dol, funcs: list[symbols.Function], replaced: set[str], exported: set[str],
                 labels: set[int] = frozenset()):
        self.dol, self.funcs, self.replaced, self.exported = dol, [], replaced, exported
        self.code: dict[int, tuple[int, ...]] = {}
        for i, f in enumerate(funcs):
            end = min(f.end, funcs[i + 1].addr) if i + 1 < len(funcs) else f.end
            s = next((s for s in dol.text() if s.addr <= f.addr and end <= s.end), None)
            if s is None or f.addr & 3:
                continue
            n = (end - f.addr) // 4
            self.funcs.append(f)
            self.code[f.addr] = struct.unpack_from(f">{n}I", s.data, f.addr - s.addr)
        self.starts = [f.addr for f in self.funcs]
        self.names = {f.addr: f.name for f in self.funcs}
        self.missing: dict[tuple[int, int], list] = {}
        self.unknown_targets: set[int] = set()
        self.inner = self.find_inner()
        self.entries = self.find_entries() | {t: o for t in labels if (o := self.owner(t)) is not None and o != t}

    def at(self, addr: int) -> str:
        """C for a guest address."""
        return f"0x{addr:08X}u"

    def symbol(self, addr: int) -> str:
        return f"f_{addr:08X}"

    def owner(self, addr: int) -> int | None:
        """Start of the function that holds addr."""
        i = bisect.bisect_right(self.starts, addr) - 1
        if i < 0 or addr & 3:
            return None
        s = self.starts[i]
        return s if addr < s + 4 * len(self.code[s]) else None

    def target(self, w: int, pc: int) -> int | None:
        return branch_target(w, pc)

    def find_inner(self) -> dict[int, set[int]]:
        """Addresses inside functions that a word of data points to: the targets of jump tables."""
        inner: dict[int, set[int]] = {}
        for s in self.dol.sections:
            if s.text:
                continue
            for (w,) in struct.iter_unpack(">I", s.data[:len(s.data) & ~3]):
                o = self.owner(w) if 0x80000000 <= w < 0x81800000 else None
                if o is not None and o != w:
                    inner.setdefault(o, set()).add(w)
        return inner

    def find_entries(self) -> dict[int, int]:
        """Addresses inside a function that another one branches to (e.g. the register save helpers) -> its start."""
        out = {}
        for start, words in self.code.items():
            end = start + 4 * len(words)
            for i, w in enumerate(words):
                t = self.target(w, start + 4 * i)
                if t is None or start <= t < end and not w & 1:
                    continue
                o = self.owner(t)
                if o is None:
                    self.unknown_targets.add(t)
                elif o != t:
                    out[t] = o
        return out

    def call(self, addr: int) -> str:
        known = addr in self.code or addr in self.entries
        return f"{self.symbol(addr)}(c);" if known else f"rt_call(c, {self.at(addr)});"

    def functions(self) -> list[tuple[int, str, set]]:
        """Each entry's C, and the small functions it has written out."""
        flow, out = Flow(self), []
        self.flow = flow
        for e, u in flow.units.items():
            name = self.names.get(e)
            if name in self.replaced:
                text = flow.door(u, f"orig_{name}") + f"void {self.symbol(e)}(Ctx *c) {{ hle_{name}(c); }}\n"
            else:
                text = flow.door(u, self.symbol(e))
            flow.wanted = set()
            out.append((e, flow.function(u) + text, flow.wanted))
        return out

    def body(self, code: list[tuple[int, str, set]]) -> str:
        """A file: the small functions that the ones in it call, and they."""
        small = sorted(set().union(*(w for _, _, w in code)), key=lambda u: u.entry)
        return "\n".join([self.flow.inline(u) for u in small] + [text for _, text, _ in code])

    def heads(self) -> str:
        return "".join(f"{self.flow.head(u)};\nvoid {self.symbol(e)}(Ctx *c);\n" for e, u in self.flow.units.items())


class ModuleProgram(Program):
    """A module: `m` is the address it was loaded at."""
    minus = " - m"

    def __init__(self, module: rso.Module, index: int):
        self.module, self.index = module, index
        spans = rso.functions(module)
        self.code = {s: tuple(module.words[pc] for pc in range(s, e, 4)) for s, e in spans.items()}
        self.starts = sorted(self.code)
        self.names = {s: module.names.get(s, f"sub_{s:X}") for s in self.starts}
        self.replaced, self.missing, self.unknown_targets, self.native = set(), {}, set(), {}
        self.inner: dict[int, set[int]] = {}
        for t in module.pointers:
            if (o := self.owner(t)) is not None and o != t:
                self.inner.setdefault(o, set()).add(t)
        self.linked, self.imports = module.linked, module.imports
        # an address inside a function without a jump through a table is a way into it
        jumps = {o for o in self.inner if any(w >> 26 == 19 and bits(w, 21, 30) == 528 and not w & 1 for w in self.code[o])}
        self.entries = self.find_entries() | {t: o for o, ts in self.inner.items() if o not in jumps for t in ts}

    def at(self, addr: int) -> str:
        return f"(m + 0x{addr:X}u)"

    def symbol(self, addr: int) -> str:
        return f"m{self.index:02d}_{addr:08X}"

    def target(self, w: int, pc: int) -> int | None:
        return None if pc in self.module.linked else branch_target(w, pc)


def label(p: Program, e: int) -> str:
    start = p.entries.get(e, e)
    name = "".join(ch if ch.isalnum() or ch in "_$@<>,." else "_" for ch in p.names[start])[:70]
    return name + (f"+0x{e - start:X}" if e != start else "")


def exports(p: Program) -> str:
    """guest_NAME for each name asked for; orig_NAME too, when a replaced function isn't in the game."""
    at = {n: a for a, n in p.names.items()}
    out = []
    for n in sorted(p.exported):
        out.append(f"void guest_{n}(Ctx *c) {{ " + (p.call(at[n]) if n in at else f'rt_fault(c, "{n} is missing", 0);') + " }\n")
    out += [f"void orig_{n}(Ctx *c) {{ (void)c; }}\n" for n in sorted(p.replaced - set(at))]
    return "".join(out)


def rows(p: Program) -> str:
    return "".join(f"    {{0x{e:08X}u, {p.symbol(e)}, \"{label(p, e)}\"}},\n" for e in sorted(set(p.code) | set(p.entries)))


def untranslated(p: Program) -> dict:
    return {f"op {o} xo {x}": {"count": len(at), "where": [f"{a:08X} {w:08X} {n}" for a, w, n in at[:6]]}
            for (o, x), at in sorted(p.missing.items(), key=lambda kv: -len(kv[1]))}


# The registers' copies start without a value, as a function's own would; what reads one first is what the game's code does
GENERATED = """/* Generated from the game: do not distribute. */
#define RT_GENERATED
#pragma GCC diagnostic ignored "-Wuninitialized"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#include "ppc_rt.h"
"""


def generate_modules(modules: list[ModuleProgram], out: Path, per_file: int) -> tuple[str, dict]:
    """Writes the modules' code; returns their table and their part of the report."""
    table, report = "", {}
    for p in modules:
        i, name = p.index, p.module.name
        code = p.functions()
        head = GENERATED + p.heads() + "\n"
        for n in range(0, len(code), per_file):
            (out / f"code_m{i:02d}_{n // per_file:03d}.c").write_text(head + p.body(code[n:n + per_file]))
        table += "".join(f"void {p.symbol(e)}(Ctx *c);\n" for e in sorted(set(p.code) | set(p.entries)))
        table += f"static const RtFunc funcs_{i}[] = {{\n{rows(p)}}};\n"
        report[name] = {"functions": len(p.starts), "extra_entries": len(p.entries),
                        "code_bytes": p.module.code_end - p.module.code_start, "untranslated": untranslated(p)}
    table += f"const uint32_t rt_module_count = {len(modules)};\nRtModule rt_modules[] = {{\n" + "".join(
        f"    {{\"{p.module.name}\", funcs_{p.index}, {len(set(p.code) | set(p.entries))}, 0x{p.module.code_end:X}u, 0}},\n"
        for p in modules) + "    {0}};\n"
    return table, report


def generate(p: Program, out: Path, per_file: int, modules: list[ModuleProgram] = ()) -> dict:
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("code_*.c"):
        old.unlink()
    entries = sorted(set(p.code) | set(p.entries))
    code = p.functions()
    head = '/* Generated from the game: do not distribute. */\n#include "funcs.h"\n\n'
    (out / "code.h").write_text(GENERATED + '#include "funcs.h"\n' + "".join(f"{p.flow.head(u)};\n" for u in p.flow.units.values()))
    hle = sorted(set(p.names.values()) & p.replaced)
    (out / "funcs.h").write_text(
        '#pragma once\n#include "ppc_rt.h"\n' + "".join(f"void f_{e:08X}(Ctx *c);\n" for e in entries)
        + "".join(f"void hle_{n}(Ctx *c);\nvoid orig_{n}(Ctx *c);\n" for n in hle))
    files = 0
    for i in range(0, len(code), per_file):
        body = p.body(code[i:i + per_file])
        (out / f"code_{files:04d}.c").write_text('#include "code.h"\n\n' + body)
        files += 1
    module_table, module_report = generate_modules(modules, out, per_file)
    (out / "table.c").write_text(
        head + f"const uint32_t rt_entry = 0x{p.dol.entry:08X}u;\nconst uint32_t rt_func_count = {len(entries)};\n"
        "const RtFunc rt_funcs[] = {\n" + rows(p) + "};\n\n" + module_table + "\n"
        "/* the game's functions that the host calls */\n" + exports(p))
    # image.bin: {address, size, bytes} for each section, ended by a zero size
    with (out / "image.bin").open("wb") as fh:
        for s in p.dol.sections:
            fh.write(struct.pack(">II", s.addr, len(s.data)) + s.data)
        fh.write(bytes(8))
    text = sum(len(s.data) for s in p.dol.text())
    return {
        "functions": len(p.funcs), "extra_entries": len(p.entries), "files": files, "replaced": hle,
        "text_bytes": text, "covered_bytes": sum(4 * len(w) for w in p.code.values()),
        "untranslated": untranslated(p), "modules": module_report,
        "own_registers": p.flow.kept, "left": sorted(p.flow.unlike), "exposed_by": p.flow.worst, "unknown_targets": [f"0x{t:08X}" for t in sorted(p.unknown_targets)],
    }


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dol", type=Path, required=True)
    ap.add_argument("--symbols", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--sha1", help="stop unless the DOL has this SHA-1")
    ap.add_argument("--replace", type=Path, help="names of functions the host implements, one a line, # comments; "
                    "@name: one of the game's that the host calls; =name function n: one that the host does on r3 and what follows, n of them, or f: on f1, the result there too")
    ap.add_argument("--hardware", type=Path, help="address ranges of the code that passes hardware registers' addresses around, one a "
                    "line, # comments; elsewhere only a function that has such an address in it is taken to mean them")
    ap.add_argument("--modules", type=Path, help="folder with the game's .rso modules, in it or below")
    ap.add_argument("--allow-missing", action="store_true", help="go on when --replace names an absent function")
    ap.add_argument("--per-file", type=int, default=200)
    a = ap.parse_args()
    blob = a.dol.read_bytes()
    digest = hashlib.sha1(blob).hexdigest()
    if a.sha1 and digest != a.sha1.lower():
        raise SystemExit(f"{a.dol}: SHA-1 is {digest}, expected {a.sha1}")
    lines = a.replace.read_text().splitlines() if a.replace else []
    names = {n for n in (line.split("#")[0].strip() for line in lines) if n}
    Program.native = {w[0][1:]: (w[1], w[2]) for w in (n.split() for n in names) if w[0][0] == "="}
    names = {n for n in names if n[0] != "="}
    exported = {n[1:] for n in names if n[0] == "@"}
    replaced = {n for n in names if n[0] != "@"}
    text = a.symbols.read_text()
    ranges = a.hardware.read_text().splitlines() if a.hardware else []
    Program.hardware = [tuple(int(x, 16) for x in line.split()) for line in (x.split("#")[0] for x in ranges) if line.strip()]
    p = Program(dolfile.read(blob), symbols.parse(text), replaced, exported, symbols.labels(text))
    if (absent := (replaced | exported) - set(p.names.values())) and not a.allow_missing:
        raise SystemExit(f"--replace names functions that aren't in the symbols: {', '.join(sorted(absent))}")
    found = sorted(f for f in a.modules.rglob("*") if f.suffix.lower() == ".rso") if a.modules else []
    modules = [ModuleProgram(rso.read(f.read_bytes()), i) for i, f in enumerate(found)]
    if len({m.module.name for m in modules}) != len(modules):
        raise SystemExit("two modules have the same name")
    report = generate(p, a.out, a.per_file, modules)
    (a.out / "report.json").write_text(json.dumps(report, indent=2))
    print(f"{report['functions']} functions, {report['covered_bytes']} of {report['text_bytes']} bytes of code, "
          f"{sum(v['count'] for v in report['untranslated'].values())} instructions not translated, "
          f"{len(report['unknown_targets'])} unknown branch targets")
    print("registers: {} of {} functions that save some have them to themselves".format(*report["own_registers"]))
    if p.flow.unlike:
        print("left as the game has them: " + ", ".join(sorted(p.flow.unlike)))
    if modules:
        r = report["modules"].values()
        print(f"{len(modules)} modules: {sum(m['functions'] for m in r)} functions, {sum(m['code_bytes'] for m in r)} bytes of code, "
              f"{sum(v['count'] for m in r for v in m['untranslated'].values())} instructions not translated")


if __name__ == "__main__":
    main()
