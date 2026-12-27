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
from emit import bits, branch_target, condition, simple


class Program:
    def __init__(self, dol: dolfile.Dol, funcs: list[symbols.Function], replaced: set[str], exported: set[str]):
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
        self.entries = self.find_entries()

    def owner(self, addr: int) -> int | None:
        """Start of the function that holds addr."""
        i = bisect.bisect_right(self.starts, addr) - 1
        if i < 0 or addr & 3:
            return None
        s = self.starts[i]
        return s if addr < s + 4 * len(self.code[s]) else None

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
                t = branch_target(w, start + 4 * i)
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
        return f"f_{addr:08X}(c);" if known else f"rt_call(c, 0x{addr:08X}u);"

    def function(self, entry: int) -> str:
        start = self.entries.get(entry, entry)
        name, words = self.names[start], self.code[start]
        title = f"/* {name}{f' + 0x{entry - start:X}' if entry != start else ''} */\nvoid f_{entry:08X}(Ctx *c)\n{{\n"
        if name in self.replaced and entry == start:
            title += f"    hle_{name}(c);\n}}\nvoid orig_{name}(Ctx *c)\n{{\n"
        end = start + 4 * len(words)
        inner = sorted(self.inner.get(start, ()))
        has_bctr = any(w >> 26 == 19 and bits(w, 21, 30) == 528 and not w & 1 for w in words)
        labels = set(inner) if has_bctr else set()
        if entry != start:
            labels.add(entry)
        for i, w in enumerate(words):
            t = branch_target(w, start + 4 * i)
            if t is not None and not w & 1 and start <= t < end:
                labels.add(t)
        out = [f"    goto L_{entry:08X};"] if entry != start else []
        for i, w in enumerate(words):
            pc = start + 4 * i
            if pc in labels:
                out.append(f"L_{pc:08X}:;")
            out.append("    " + self.instruction(w, pc, start, end, inner))
        last = words[-1]
        falls = not (last >> 26 == 18 and not last & 1
                     or last >> 26 == 19 and bits(last, 21, 30) in (16, 528) and bits(last, 6, 10) & 20 == 20)
        if falls:
            out.append(f"    {self.call(end)}")
        return title + "\n".join(out) + "\n}\n"

    def instruction(self, w: int, pc: int, start: int, end: int, inner: list[int]) -> str:
        op, link = w >> 26, w & 1
        nxt = f"0x{pc + 4:08X}u"
        t = branch_target(w, pc)
        if t is not None:
            if link:
                go = f"c->lr = {nxt}; {self.call(t)}"
            elif start <= t < end:
                go = f"{'RT_LOOP(c); ' if t <= pc else ''}goto L_{t:08X};"
            else:
                go = f"{self.call(t)} return;"
            cond = condition(w) if op == 16 else ""
            return f"if ({cond}) {{ {go} }}" if cond else go
        xo = bits(w, 21, 30)
        if op == 19 and xo in (16, 528):
            cond = condition(w)
            if xo == 16 and not link:
                go = "return;"
            elif link:
                go = f"{{ uint32_t t = c->{'lr' if xo == 16 else 'ctr'}; c->lr = {nxt}; rt_call(c, t & ~3u); }}"
            else:
                cases = " ".join(f"case 0x{a:08X}u: goto L_{a:08X};" for a in inner)
                go = (f"switch (c->ctr) {{ {cases} default: rt_call(c, c->ctr); return; }}" if inner
                      else "rt_call(c, c->ctr); return;")
            return f"if ({cond}) {{ {go} }}" if cond else go
        s = simple(w)
        if s is None:
            self.missing.setdefault((op, xo), []).append((pc, w, self.names[start]))
            return f"rt_unimplemented(c, 0x{pc:08X}u, 0x{w:08X}u);"
        return s.replace("PC", f"0x{pc:08X}u") if op in (3, 31) else s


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


def generate(p: Program, out: Path, per_file: int) -> dict:
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("code_*.c"):
        old.unlink()
    entries = sorted(set(p.code) | set(p.entries))
    head = '/* Generated from the game: do not distribute. */\n#include "funcs.h"\n\n'
    hle = sorted(set(p.names.values()) & p.replaced)
    (out / "funcs.h").write_text(
        '#pragma once\n#include "ppc_rt.h"\n' + "".join(f"void f_{e:08X}(Ctx *c);\n" for e in entries)
        + "".join(f"void hle_{n}(Ctx *c);\nvoid orig_{n}(Ctx *c);\n" for n in hle))
    files = 0
    for i in range(0, len(entries), per_file):
        body = "\n".join(p.function(e) for e in entries[i:i + per_file])
        (out / f"code_{files:04d}.c").write_text(head + body)
        files += 1
    (out / "table.c").write_text(
        head + f"const uint32_t rt_entry = 0x{p.dol.entry:08X}u;\nconst uint32_t rt_func_count = {len(entries)};\n"
        "const RtFunc rt_funcs[] = {\n" + "".join(f"    {{0x{e:08X}u, f_{e:08X}, \"{label(p, e)}\"}},\n" for e in entries) + "};\n\n"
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
        "untranslated": {
            f"op {o} xo {x}": {"count": len(at), "where": [f"{a:08X} {w:08X} {n}" for a, w, n in at[:6]]}
            for (o, x), at in sorted(p.missing.items(), key=lambda kv: -len(kv[1]))},
        "unknown_targets": [f"0x{t:08X}" for t in sorted(p.unknown_targets)],
    }


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dol", type=Path, required=True)
    ap.add_argument("--symbols", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--sha1", help="stop unless the DOL has this SHA-1")
    ap.add_argument("--replace", type=Path, help="names of functions the host implements, one a line, # comments; "
                    "@name: one of the game's that the host calls")
    ap.add_argument("--allow-missing", action="store_true", help="go on when --replace names an absent function")
    ap.add_argument("--per-file", type=int, default=200)
    a = ap.parse_args()
    blob = a.dol.read_bytes()
    digest = hashlib.sha1(blob).hexdigest()
    if a.sha1 and digest != a.sha1.lower():
        raise SystemExit(f"{a.dol}: SHA-1 is {digest}, expected {a.sha1}")
    lines = a.replace.read_text().splitlines() if a.replace else []
    names = {n for n in (line.split("#")[0].strip() for line in lines) if n}
    exported = {n[1:] for n in names if n[0] == "@"}
    replaced = {n for n in names if n[0] != "@"}
    p = Program(dolfile.read(blob), symbols.parse(a.symbols.read_text()), replaced, exported)
    if (absent := (replaced | exported) - set(p.names.values())) and not a.allow_missing:
        raise SystemExit(f"--replace names functions that aren't in the symbols: {', '.join(sorted(absent))}")
    report = generate(p, a.out, a.per_file)
    (a.out / "report.json").write_text(json.dumps(report, indent=2))
    print(f"{report['functions']} functions, {report['covered_bytes']} of {report['text_bytes']} bytes of code, "
          f"{sum(v['count'] for v in report['untranslated'].values())} instructions not translated, "
          f"{len(report['unknown_targets'])} unknown branch targets")


if __name__ == "__main__":
    main()
