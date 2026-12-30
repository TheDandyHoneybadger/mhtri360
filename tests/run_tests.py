"""Tests of the recompiler. Needs gcc, powerpc-linux-gnu-gcc (with binutils) and qemu-ppc; no game files.

1. instructions: random operands, the recompiled C against the instruction itself run by qemu's PowerPC;
2. paired singles, which qemu doesn't run: against a model written here from the CPU manual's definitions;
3. a program built for the guest, packed as a DOL, recompiled, and compared with the same source built natively;
4. a module that is loaded at two addresses, against the same source built natively;
5. the system layer, with a guest program that has a scheduler of its own;
6. the graphics: command streams through the renderer, on this PC's OpenGL, against integer arithmetic;
7. the sound mixer, against a hash of what the one it was ported from gave;
8. the movies' decoder, against the inverse DCT's definition.

With an argument, one part only: cpu, code, random (then, if wanted, the first seed and the one after the last), system, graphics, sound or movie.
"""
from __future__ import annotations

import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "recomp"))
import dol  # noqa: E402
import make_program  # noqa: E402
import make_rso  # noqa: E402
from emit import effects, simple  # noqa: E402

PPC = "powerpc-linux-gnu-"
QEMU = ["qemu-ppc", "-cpu", "7447a"]
GUEST = [f"-I{ROOT / 'tests'}", "-fno-asynchronous-unwind-tables", "-mcpu=750", "-ffreestanding", "-fno-pic", "-fno-builtin", "-fno-jump-tables"]
CORE = [ROOT / "runtime" / f"{n}.c" for n in ("rt_core", "rt_hw", "gx_fifo", "gx_shader", "gx_texture", "gx_record", "gx_icon", "gpu_queue", "rt_audio", "ax_mix", "gpu_none")]
ALONE = ROOT / "tests/alone.c"
WARN = ["-O2", "-Wall", "-Werror", "-Wno-unused-label", "-Wno-psabi", f"-I{ROOT / 'runtime'}"]
HOSTS = {"x86": (["gcc", "-ffp-contract=off"], []),
         "ppc": ([PPC + "gcc", "-static", "-ffp-contract=off", "-mcpu=750", "-DRT_PLAIN"], QEMU)}


def run(*cmd, **kw) -> str:
    p = subprocess.run([str(x) for x in cmd], capture_output=True, text=True, errors="replace", **kw)
    if p.returncode:
        raise SystemExit(f"{' '.join(map(str, cmd))}\nexit {p.returncode}\n{p.stdout[-3000:]}{p.stderr[-3000:]}")
    return p.stdout


def assemble(lines: list[str], d: Path) -> list[int]:
    (d / "a.s").write_text("\n".join(lines) + "\n")
    run(PPC + "as", "-m750cl", "-mregnames", "-o", d / "a.o", d / "a.s")
    run(PPC + "objcopy", "-O", "binary", "-j", ".text", d / "a.o", d / "a.bin")
    return [w for (w,) in struct.iter_unpack(">I", (d / "a.bin").read_bytes())]


INTEGER = """
add{.} r5,r6,r7|subf{.} r5,r6,r7|mullw{.} r5,r6,r7|mulhw{.} r5,r6,r7|mulhwu{.} r5,r6,r7|neg{.} r5,r6
addc{.} r5,r6,r7|adde{.} r5,r6,r7|subfc{.} r5,r6,r7|subfe{.} r5,r6,r7|addme{.} r5,r6|addze{.} r5,r6|subfme{.} r5,r6
subfze{.} r5,r6|subfe{.} r5,r6,r6|and{.} r5,r6,r7|andc{.} r5,r6,r7|or{.} r5,r6,r7|orc{.} r5,r6,r7|xor{.} r5,r6,r7|nor{.} r5,r6,r7
nand{.} r5,r6,r7|eqv{.} r5,r6,r7|slw{.} r5,r6,r8|srw{.} r5,r6,r8|sraw{.} r5,r6,r8|srawi{.} r5,r6,9|srawi{.} r5,r6,0
srawi{.} r5,r6,31|cntlzw{.} r5,r6|extsb{.} r5,r6|extsh{.} r5,r6|rlwinm{.} r5,r6,5,3,20|rlwinm{.} r5,r6,0,24,7
rlwimi{.} r5,r6,11,8,23|rlwimi{.} r5,r6,3,28,4|rlwnm{.} r5,r6,r8,2,29|addi r5,r6,-1234|addis r5,r6,-3|addic r5,r6,-1
addic. r5,r6,77|subfic r5,r6,500|mulli r5,r6,-321|ori r5,r6,0xF00F|oris r5,r6,0x8001|xori r5,r6,0xFFFF
xoris r5,r6,0x1234|andi. r5,r6,0xFF0|andis. r5,r6,0xFF00|cmpw cr3,r6,r7|cmplw cr5,r6,r7|cmpwi cr0,r6,-5
cmplwi cr7,r6,99|crand 3,9,14|crandc 5,6,7|creqv 0,1,2|crnand 31,30,29|crnor 8,16,24|cror 4,2,1|crorc 11,12,13
crxor 6,6,6|mcrf cr2,cr6|mfcr r5|mtcrf 0xA5,r6|mfxer r5|divw{.} r5,r6,r9|divwu{.} r5,r6,r9|mfctr r5|mtctr r6
addo{.} r5,r6,r7|subfo{.} r5,r6,r7|mullwo{.} r5,r6,r7|nego{.} r5,r6|addco{.} r5,r6,r7|addeo{.} r5,r6,r7
subfeo{.} r5,r6,r7|addmeo{.} r5,r6|addzeo{.} r5,r6|subfmeo{.} r5,r6|subfzeo{.} r5,r6|divwo{.} r5,r6,r9
""".replace("\n", "|")
FLOAT = """fadd f5,f6,f7|fsub f5,f6,f7|fmul f5,f6,f7|fdiv f5,f6,f7|fmadd f5,f6,f7,f8|fmsub f5,f6,f7,f8
fnmadd f5,f6,f7,f8|fnmsub f5,f6,f7,f8|fadds f5,f6,f7|fsubs f5,f6,f7|fmuls f5,f6,f7|fdivs f5,f6,f7
fmadds f5,f6,f7,f8|fmsubs f5,f6,f7,f8|fnmadds f5,f6,f7,f8|fnmsubs f5,f6,f7,f8|fneg f5,f6
fabs f5,f6|fnabs f5,f6|fmr f5,f6|frsp f5,f6|fsel f5,f6,f7,f8|fctiwz f5,f6|fctiw f5,f6
fcmpu cr1,f6,f7|fcmpo cr6,f6,f7""".replace("\n", "|")


def expand(spec: str) -> list[str]:
    out = []
    for s in filter(None, (x.strip() for x in spec.split("|"))):
        out += [s.replace("{.}", ""), s.replace("{.}", ".")] if "{.}" in s else [s]
    return out


def test_instructions(d: Path, rng: random.Random) -> int:
    """Each instruction as itself in an assembly stub and as recompiled C, on the same random state."""
    insns = expand(INTEGER) + expand(FLOAT)
    words = assemble(insns, d)
    assert len(words) == len(insns)
    asm, fns = [".text"], []
    for i, w in enumerate(words):
        c = simple(w)
        assert c, f"not translated: {insns[i]}"
        fns.append(f"static void e_{i}(Ctx *c) {{ {c} }}  /* {insns[i]} */")
        asm.append(f"""
.globl n_{i}
n_{i}: stwu 1,-16(1)
 lwz 0,28(3); mtctr 0
 lwz 0,20(3); mtcr 0; lwz 0,24(3); mtxer 0
 lwz 5,0(3); lwz 6,4(3); lwz 7,8(3); lwz 8,12(3); lwz 9,16(3)
 lfd 5,32(3); lfd 6,40(3); lfd 7,48(3); lfd 8,56(3)
 .long {w}
 stw 5,0(3); stw 6,4(3); mfcr 0; stw 0,20(3); mfxer 0; stw 0,24(3); mfctr 0; stw 0,28(3)
 stfd 5,32(3)
 addi 1,1,16
 blr""")
    (d / "stubs.S").write_text("\n".join(asm) + '\n.section .note.GNU-stack,"",@progbits\n')
    n = len(words)
    is_float = ", ".join(str(int(i >= len(expand(INTEGER)))) for i in range(n))
    ws = [0, 1, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF]
    state = []
    for _ in range(400):
        ints = [rng.choice(ws) if rng.random() < .2 else rng.getrandbits(32) for _ in range(3)]
        ints += [rng.randrange(64), rng.choice([-1, 1]) * rng.randrange(1, 5000) & 0xFFFFFFFF, rng.getrandbits(32),
                 rng.getrandbits(3) << 29, rng.getrandbits(32)]
        fl = [struct.unpack("f", struct.pack("f", rng.choice([0.0, -0.0, 1.0, -2.5]) if rng.random() < .15
                                             else rng.uniform(-1, 1) * 10 ** rng.uniform(-4, 6)))[0] for _ in range(4)]
        state.append("{{" + ",".join(f"{v}u" for v in ints) + "},{" + ",".join(f.hex() for f in fl) + "}}")
    (d / "insn.c").write_text(f"""
#include <stdio.h>
#include "ppc_rt.h"
typedef struct {{ uint32_t r5, r6, r7, r8, r9, cr, xer, ctr; double f[4]; }} S;
const RtFunc rt_funcs[1]; const uint32_t rt_func_count, rt_entry, rt_module_count; RtModule rt_modules[1];
{chr(10).join(fns)}
{chr(10).join(f"void n_{i}(S *);" for i in range(n))}
static void (*const E[])(Ctx *) = {{{", ".join(f"e_{i}" for i in range(n))}}};
static void (*const N[])(S *) = {{{", ".join(f"n_{i}" for i in range(n))}}};
static const char isf[] = {{{is_float}}};
static const struct {{ uint32_t v[8]; double f[4]; }} T[] = {{{",".join(state)}}};
int main(void) {{
    int bad = 0, cases = 0;
    for (int i = 0; i < {n}; i++) for (unsigned t = 0; t < sizeof T / sizeof *T; t++) {{
        S s; Ctx c = {{0}};
        memcpy(&s, &T[t], sizeof s);
        c.r[5] = s.r5; c.r[6] = s.r6; c.r[7] = s.r7; c.r[8] = s.r8; c.r[9] = s.r9; c.ctr = s.ctr;
        rt_mtcrf(&c, 255, s.cr); rt_mtxer(&c, s.xer);
        for (int k = 0; k < 4; k++) c.f[5 + k].d = s.f[k];
        N[i](&s); E[i](&c);
        Fpr want; want.d = s.f[0];
        int same = c.r[5] == s.r5 && c.r[6] == s.r6 && rt_mfcr(&c) == s.cr && rt_mfxer(&c) == s.xer && c.ctr == s.ctr;
        if (isf[i]) {{ uint64_t m = c.f[5].u ^ want.u;
            /* the high word of fctiw's result is undefined */
            if (c.f[5].u >> 48 == 0xFFF8) m &= 0xFFFFFFFFu;
            same = same && (!m || (isnan(want.d) && isnan(c.f[5].d))); }}
        cases++;
        if (!same && bad++ < 20)
            printf("insn %d case %u: r5 %08X/%08X cr %08X/%08X xer %08X/%08X f %016llX/%016llX\\n", i, t, c.r[5], s.r5,
                   rt_mfcr(&c), s.cr, rt_mfxer(&c), s.xer, (unsigned long long)c.f[5].u, (unsigned long long)want.u);
    }}
    printf("%d %d\\n", bad, cases);
    return 0;
}}""")
    cc, emu = HOSTS["ppc"]
    run(*cc, *WARN, "-o", d / "insn", d / "insn.c", d / "stubs.S", *CORE, ALONE, "-lpthread", "-lm")
    out = run(*emu, d / "insn").splitlines()
    bad, cases = map(int, out[-1].split())
    if bad:
        for line in out[:-1]:
            print("  ", insns[int(line.split()[1])], "|", line)
        raise SystemExit(f"instructions: {bad} of {cases} cases differ")
    print(f"instructions: {n} forms, {cases} cases the same as qemu's PowerPC")
    return n


def test_effects(d: Path, rng: random.Random) -> None:
    """flow.py keeps registers in locals by what effects() says: words of every form, on random registers, must change
    nothing but what it says, and come to the same when what it says isn't read is different."""
    words, forms = [], {}
    while len(words) < 6000:
        x = rng.randrange(32)
        w = 0x7C000110 | x << 16 | x << 11 | rng.randrange(32) << 21 if rng.random() < .01 else 0
        w = w or rng.choice((4, 31, 59, 63, 19, rng.randrange(7, 62))) << 26 | rng.getrandbits(26)
        s = simple(w)
        if not s or re.search(r"rt_(syscall|fault|mfspr|mtspr|unimpl)|c->(msr|lr|gqr)|dcbz|/\*", s) or w >> 26 in (46, 47, 3) or "isync" in s:
            continue
        form = re.sub(r"0x\w+|\d+", "#", s)
        if forms.setdefault(form, 0) < 14:
            forms[form] += 1
            words.append((w, s))
        elif rng.random() < .02 and len(forms) > 150:
            break
    fns, rows = [], []
    for i, (w, s) in enumerate(words):
        use, put, special = effects(w)
        fns.append(f"static void e{i}(Ctx *c) {{ {s} }}")
        rows.append("{e%d, {%s}, {%s}, %d, 0x%Xu}" % (i, ",".join(f"0x{use >> 32 * k & 0xFFFFFFFF:X}u" for k in range(4)),
                                                 ",".join(f"0x{put >> 32 * k & 0xFFFFFFFF:X}u" for k in range(4)), special, w))
    (d / "eff.c").write_text("""
#include <stdio.h>
#include "ppc_rt.h"
const RtFunc rt_funcs[1]; const uint32_t rt_func_count, rt_entry, rt_module_count; RtModule rt_modules[1];
%s
static const struct { void (*f)(Ctx *); uint32_t use[4], put[4]; int special; uint32_t w; } T[] = {%s};
static uint32_t seed = 1;
static uint32_t rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 5 ^ seed << 11; }
static void fill(Ctx *c, int n)   /* one register, with what it could hold */
{
    static const double some[] = {0, 1, -2.5, 1000.25, -0.125, 7e9};
    if (n < 32) c->r[n] = 0x80400000u | (rnd() & 0xFFFF8);
    else if (n < 64) c->f[n - 32].d = some[rnd() %% 6] + (rnd() & 255);
    else if (n < 96) c->ps1[n - 64].d = some[rnd() %% 6] - (rnd() & 255);
    else if (n < 104) c->cr[n - 96] = rnd() & 15;
    else if (n == 104) c->ca = rnd() & 1; else c->ctr = rnd();
}
static int same(const Ctx *a, const Ctx *b, int n)
{
    if (n < 32) return a->r[n] == b->r[n];
    if (n < 64) return a->f[n - 32].u == b->f[n - 32].u;
    if (n < 96) return a->ps1[n - 64].u == b->ps1[n - 64].u;
    if (n < 104) return a->cr[n - 96] == b->cr[n - 96];
    return n == 104 ? a->ca == b->ca : a->ctr == b->ctr;
}
#define HAS(m, n) ((m)[(n) >> 5] >> ((n) & 31) & 1)
int main(void)
{
    int bad = 0;
    static uint8_t mem[2][0x200000];
    if (!rt_init()) return 1;
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) for (int t = 0; t < 12; t++) {
        Ctx a = {0}, b, first;
        for (int n = 0; n < 106; n++) fill(&a, n);
        a.fpscr = 0; a.xer_count = 5; a.so = rnd() & 1;
        first = b = a;
        for (int n = 0; n < 106; n++) if (!HAS(T[i].use, n)) fill(&b, n);
        for (unsigned k = 0; k < 0x140000; k += 4097) rt_w8(0x80390000u + k, (uint8_t)k);
        T[i].f(&a);
        memcpy(mem[0], rt_ptr(0x80380000u), 4096);
        T[i].f(&b);
        memcpy(mem[1], rt_ptr(0x80380000u), 4096);
        for (int n = 0; n < 106; n++) {
            int put = HAS(T[i].put, n);
            /* a store between the two may change what a load reads: only registers that it computes are compared */
            if (put ? !same(&a, &b, n) : !same(&a, &first, n)) {
                if (n == 2 || n == 13 || (T[i].w >> 26 == 31 && (T[i].w >> 1 & 1023) == 533)) continue; /* lswx: any register */
                if (bad++ < 20) printf("%%08X: register %%d %%s\\n", T[i].w, n, put ? "depends on more" : "is written");
            }
        }
        if (!T[i].special && (a.so != first.so || a.ov != first.ov || a.fpscr != first.fpscr) && bad++ < 20) printf("%%08X: XER or FPSCR\\n", T[i].w);
    }
    return bad != 0;
}""" % ("\n".join(fns), ",\n".join(rows)))
    for host, (cc, emu) in HOSTS.items():
        run(*cc, "-O1", "-DRT_CROOKED", *WARN[1:], "-o", d / f"eff_{host}", d / "eff.c", *CORE, ALONE, "-lpthread", "-lm")
        run(*emu, d / f"eff_{host}")
        print(f"effects ({host}): {len(words)} words of {len(forms)} forms read and write what flow.py thinks")


def test_assembler(d: Path, rng: random.Random) -> None:
    """What tools/xenia_as.sh.in writes for rldic and mcrf, worked out for every shift and mask, against what they do."""
    (d / "as").write_text((ROOT / "tools/xenia_as.sh.in").read_text().replace("@REAL_AS@", shutil.which(PPC + "as")))
    rotl = lambda v, n: (v << n | v >> (64 - n)) & (1 << 64) - 1
    ones = lambda first, last: sum(1 << 63 - i for i in range(64) if (first <= i <= last if first <= last else i >= first or i <= last))
    cases = [(sh, mb, dot) for sh in range(64) for mb in range(64) for dot in ("", ".")]
    (d / "x.s").write_text("".join(f"\trldic{dot} 9,4,{sh},{mb}\n\tli 0,0\n" for sh, mb, dot in cases) + "\tmcrf 1,0\n\tmcrf 6,2\n")
    run("sh", d / "as", "-mcell", "-many", "-o", d / "x.o", d / "x.s")
    code = [x.split("\t")[2:] for x in run(PPC + "objdump", "-d", "-Mraw,cell", d / "x.o").splitlines() if x.startswith(" ")]
    at = 0
    for sh, mb, dot in cases:
        values = [rng.getrandbits(64) for _ in range(4)]
        reg = {"r4": values[:], "r9": [0] * 4}
        last = ""
        while code[at][0].startswith("rld"):
            name, (to, by, n, m) = code[at][0].split()[0], code[at][0].split()[1].split(",")
            mask = {"rldicl": ones(int(m), 63), "rldicr": ones(0, int(m))}[name.rstrip(".")]
            reg[to] = [rotl(v, int(n)) & mask for v in reg[by]]
            last, at = name, at + 1
        at += 1
        if reg["r9"] != [rotl(v, sh) & ones(mb, 63 - sh) for v in values] or last.endswith(".") != bool(dot):
            raise SystemExit(f"the assembler's rldic{dot} with {sh},{mb} is wrong")
    bit = lambda n: (f"4*cr{n >> 2}+" if n >> 2 else "") + ("lt", "gt", "eq", "so")[n & 3]
    want = [f"{bit(a + i)},{bit(b + i)},{bit(b + i)}" for a, b in ((4, 0), (24, 8)) for i in range(4)]
    if [x[0].split() for x in code[at:]] != [["cror", w] for w in want]:
        raise SystemExit(f"the assembler's mcrf is wrong: {code[at:]}")
    print(f"assembler: rldic with {len(cases)} shifts and masks, and mcrf")


def f32(v: float) -> float:
    return struct.unpack("f", struct.pack("f", v))[0]


def test_paired(d: Path, rng: random.Random) -> None:
    # small dyadic values: every result is exact in a single, so the model needs no rounding rules
    # name -> (operands after f5, (a, b, c halves) -> (ps0, ps1)); a = f6, b = f8, c = f7
    M = {
        "ps_add f5,f6,f8": lambda a, b, c: (a[0] + b[0], a[1] + b[1]),
        "ps_sub f5,f6,f8": lambda a, b, c: (a[0] - b[0], a[1] - b[1]),
        "ps_mul f5,f6,f7": lambda a, b, c: (a[0] * c[0], a[1] * c[1]),
        "ps_div f5,f6,f9": lambda a, b, c: (a[0] / 4, a[1] / -0.5),
        "ps_madd f5,f6,f7,f8": lambda a, b, c: (a[0] * c[0] + b[0], a[1] * c[1] + b[1]),
        "ps_msub f5,f6,f7,f8": lambda a, b, c: (a[0] * c[0] - b[0], a[1] * c[1] - b[1]),
        "ps_nmadd f5,f6,f7,f8": lambda a, b, c: (-(a[0] * c[0] + b[0]), -(a[1] * c[1] + b[1])),
        "ps_nmsub f5,f6,f7,f8": lambda a, b, c: (-(a[0] * c[0] - b[0]), -(a[1] * c[1] - b[1])),
        "ps_madds0 f5,f6,f7,f8": lambda a, b, c: (a[0] * c[0] + b[0], a[1] * c[0] + b[1]),
        "ps_madds1 f5,f6,f7,f8": lambda a, b, c: (a[0] * c[1] + b[0], a[1] * c[1] + b[1]),
        "ps_muls0 f5,f6,f7": lambda a, b, c: (a[0] * c[0], a[1] * c[0]),
        "ps_muls1 f5,f6,f7": lambda a, b, c: (a[0] * c[1], a[1] * c[1]),
        "ps_sum0 f5,f6,f7,f8": lambda a, b, c: (a[0] + b[1], c[1]),
        "ps_sum1 f5,f6,f7,f8": lambda a, b, c: (c[0], a[0] + b[1]),
        "ps_sel f5,f6,f7,f8": lambda a, b, c: tuple(c[i] if a[i] >= 0 else b[i] for i in (0, 1)),
        "ps_merge00 f5,f6,f8": lambda a, b, c: (a[0], b[0]),
        "ps_merge01 f5,f6,f8": lambda a, b, c: (a[0], b[1]),
        "ps_merge10 f5,f6,f8": lambda a, b, c: (a[1], b[0]),
        "ps_merge11 f5,f6,f8": lambda a, b, c: (a[1], b[1]),
        "ps_neg f5,f8": lambda a, b, c: (-b[0], -b[1]), "ps_mr f5,f8": lambda a, b, c: b,
        "ps_abs f5,f8": lambda a, b, c: (abs(b[0]), abs(b[1])),
        "ps_nabs f5,f8": lambda a, b, c: (-abs(b[0]), -abs(b[1])),
        "ps_res f5,f9": lambda a, b, c: (0.25, -2.0), "fmr f5,f6": lambda a, b, c: (a[0], 99.0),
        "fadds f5,f6,f8": lambda a, b, c: (a[0] + b[0],) * 2, "fadd f5,f6,f8": lambda a, b, c: (a[0] + b[0], 99.0),
        # the destination is a source too
        "ps_merge10 f6,f6,f6": lambda a, b, c: (a[1], a[0]),
        "ps_madds0 f8,f6,f7,f8": lambda a, b, c: (a[0] * c[0] + b[0], a[1] * c[0] + b[1]),
    }
    names = list(M)
    checks, words = [], assemble(names, d)
    fns = "\n".join(f"static void p_{i}(Ctx *c) {{ {simple(w)} }}" for i, w in enumerate(words))
    for i, n in enumerate(names):
        dst = int(re.search(r" f(\d)", n)[1])
        for _ in range(50):
            a, b, c = ([rng.randrange(-200, 200) / 8 for _ in range(2)] for _ in range(3))
            x, y = M[n](a, b, c)
            assert f32(x) == x and f32(y) == y
            checks.append(f"{{{i},{dst},{{{a[0]},{a[1]},{b[0]},{b[1]},{c[0]},{c[1]}}},{{{x!r},{y!r}}}}}")
    # quantized: (type, scale, value, stored integer), and what loading it gives back
    q = []
    lim = {4: (0, 255), 5: (0, 65535), 6: (-128, 127), 7: (-32768, 32767)}
    for ty, (lo, hi) in lim.items():
        for scale in (0, 3, 8, 15, 63, 60):
            for _ in range(20):
                v, e = rng.randrange(-4000, 4000) / 16, scale - 64 if scale > 31 else scale
                i = min(hi, max(lo, math.trunc(v * 2.0 ** e)))
                q.append(f"{{{ty},{scale},{v},{i},{(i * 2.0 ** -e)!r}}}")
    load = assemble(["psq_l f5,8(r6),0,3", "psq_l f5,8(r6),1,3", "psq_stu f6,16(r7),0,3", "psq_lx f5,r6,r8,0,3",
                     "psq_st f6,-8(r7),1,3"], d)
    fns += "\n" + "\n".join(f"static void q_{i}(Ctx *c) {{ {simple(w)} }}" for i, w in enumerate(load))
    (d / "ps.c").write_text(f"""
#include <stdio.h>
#include "ppc_rt.h"
const RtFunc rt_funcs[1]; const uint32_t rt_func_count, rt_entry, rt_module_count; RtModule rt_modules[1];
{fns}
static void (*const P[])(Ctx *) = {{{", ".join(f"p_{i}" for i in range(len(names)))}}};
static const struct {{ int i, d; double v[6], want[2]; }} T[] = {{{",".join(checks)}}};
static const struct {{ int type, scale; double v; int raw; double back; }} Q[] = {{{",".join(q)}}};
#define CHECK(x) do {{ if (!(x)) {{ bad++; if (bad < 20) printf("%s, case %u\\n", #x, t); }} }} while (0)
int main(void) {{
    int bad = 0; unsigned t;
    if (!rt_init()) return 1;
    for (t = 0; t < sizeof T / sizeof *T; t++) {{
        Ctx c = {{0}};
        c.ps1[5].d = 99; c.f[6].d = T[t].v[0]; c.ps1[6].d = T[t].v[1]; c.f[8].d = T[t].v[2]; c.ps1[8].d = T[t].v[3];
        c.f[7].d = T[t].v[4]; c.ps1[7].d = T[t].v[5]; c.f[9].d = 4; c.ps1[9].d = -0.5;
        P[T[t].i](&c);
        if (c.f[T[t].d].d != T[t].want[0] || c.ps1[T[t].d].d != T[t].want[1]) {{
            if (bad++ < 20) printf("paired insn %d: %g %g, want %g %g\\n", T[t].i, c.f[T[t].d].d, c.ps1[T[t].d].d, T[t].want[0], T[t].want[1]); }}
    }}
    for (t = 0; t < sizeof Q / sizeof *Q; t++) {{
        Ctx c = {{0}};
        int size = rt_qsize(Q[t].type);
        uint32_t m = size == 1 ? 0xFF : 0xFFFF;
        c.gqr[3] = (uint32_t)(Q[t].scale << 8 | Q[t].type) * 0x10001u;
        c.r[7] = 0x90001000u; c.r[6] = 0x90001008u; c.r[8] = 8;
        c.f[6].d = Q[t].v; c.ps1[6].d = 0;
        q_2(&c); CHECK(c.r[7] == 0x90001010u);
        CHECK((size == 1 ? rt_r8(0x90001010u) : rt_r16(0x90001010u)) == ((uint32_t)Q[t].raw & m));
        q_0(&c); CHECK(c.f[5].d == Q[t].back && c.ps1[5].d == 0);
        q_1(&c); CHECK(c.f[5].d == Q[t].back && c.ps1[5].d == 1);
        q_3(&c); CHECK(c.f[5].d == Q[t].back && c.ps1[5].d == 0);
        rt_w32(0x90001008u, 0xA5A5A5A5u); q_4(&c); CHECK(rt_r8(0x90001008u + size) == 0xA5);
    }}
    t = 0;
    rt_w32(0xE0000010u, 0x11223344u); CHECK(rt_r16(0xE0000012u) == 0x3344);       /* locked cache */
    rt_w32(0x80000100u, 0xCAFEF00Du); CHECK(rt_r32(0xC0000100u) == 0xCAFEF00Du);   /* the uncached mirror */
    CHECK(rt_r8(0x80000100u) == 0xCA && rt_r32(0x90000100u) == 0);
    if (!bad) printf("ok\\n");
    return bad != 0;
}}""")
    for host, (cc, emu) in HOSTS.items():
        run(*cc, *WARN, "-o", d / f"ps_{host}", d / "ps.c", *CORE, ALONE, "-lpthread", "-lm")
        run(*emu, d / f"ps_{host}")
        print(f"paired singles ({host}): {len(checks)} arithmetic and {len(q)} quantized cases")


def make_dol(d: Path, opt: str, source: str = "guest.c", *more: str) -> str:
    """Builds a source of tests/ for the guest; writes guest.dol and symbols.txt, returns the address of its results."""
    run(PPC + "gcc", opt, *GUEST, *more, "-no-pie", "-nostdlib", "-static", "-Wl,-Ttext=0x80004000", "-Wl,-e,guest_main", "-Wl,--build-id=none", "-o", d / "guest.elf",
        ROOT / "tests" / source, "-lgcc")
    elf = (d / "guest.elf").read_bytes()
    shoff, = struct.unpack_from(">I", elf, 32)
    num, = struct.unpack_from(">H", elf, 48)
    secs, bss = [], (0, 0)
    for i in range(num):
        _, kind, flags, addr, off, size = struct.unpack_from(">6I", elf, shoff + 40 * i)
        if flags & 2 and size:
            if kind == 8:
                bss = (addr, size)
            else:
                secs.append(dol.Section(addr, elf[off:off + size], bool(flags & 4)))
    entry, = struct.unpack_from(">I", elf, 24)
    (d / "guest.dol").write_bytes(dol.write(dol.Dol(secs, *bss, entry)))
    lines, results = [], ""
    for line in run(PPC + "nm", "-S", d / "guest.elf").splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in "tT":
            lines.append(f"{p[3]} = .text:0x{p[0].upper()}; // type:function size:0x{int(p[1], 16):X} scope:global")
        if p[-1] == "results":
            results = p[0]
    (d / "symbols.txt").write_text("\n".join(lines) + "\n")
    return results


def test_program(d: Path) -> None:
    run("gcc", "-O1", "-ffp-contract=off", "-o", d / "native", ROOT / "tests/native.c")
    want = run(d / "native")
    for opt in ("-O0", "-O2", "-Os"):
        results = make_dol(d, opt)
        gen = d / f"gen{opt}"
        print(f"program {opt}:", run(sys.executable, ROOT / "recomp/recomp.py", "--dol", d / "guest.dol", "--symbols",
                                     d / "symbols.txt", "--out", gen, "--per-file", 5).strip())
        for host, (cc, emu) in HOSTS.items():
            exe = d / f"prog_{host}{opt}"
            run(*cc, *WARN, f"-I{gen}", "-o", exe, *gen.glob("*.c"), *CORE, ALONE, ROOT / "tests/host.c", "-lpthread", "-lm")
            got = run(*emu, exe, gen / "image.bin", results)
            if got != want:
                diff = [(i, g, w) for i, (g, w) in enumerate(zip(got.split(), want.split())) if g != w]
                raise SystemExit(f"program {opt} on {host} differs: {diff[:10]}")
            print(f"program {opt} ({host}): the same results as the native build")


def test_random(d: Path, seeds=range(1, 13)) -> None:
    """Random programs, as GCC builds them at its several levels, against the same code run by qemu's PowerPC."""
    def one(seed: int) -> None:
        w = d / f"random{seed}"
        w.mkdir()
        (w / "p.c").write_text(make_program.make(seed))
        (w / "n.c").write_text('#include <stdio.h>\n#include "p.c"\nint main(void) { guest_main(); for (int i = 0; i < 64; i++) printf("%08X\\n", results[i]); }\n')
        for opt in (("-O0", "-O2", "-Os"), ("-O1", "-O2", "-O3"))[seed & 1]:
            tails = ["-fno-optimize-sibling-calls"] if seed % 3 else []     # which leaves them their own frames
            run(PPC + "gcc", "-w", opt, *GUEST, *tails, "-static", "-o", w / "native", w / "n.c")
            want = run(*QEMU, w / "native")
            results = make_dol(w, opt, w / "p.c", *tails)
            gen = w / f"gen{opt}"
            run(sys.executable, ROOT / "recomp/recomp.py", "--dol", w / "guest.dol", "--symbols", w / "symbols.txt", "--out", gen, "--per-file", 1000)
            host = "ppc" if (seed >> 1) & 1 else "x86"
            cc, emu = HOSTS[host]
            run(*cc, *WARN, f"-I{gen}", "-o", w / f"p{opt}", *gen.glob("*.c"), *CORE, ALONE, ROOT / "tests/host.c", "-lpthread", "-lm")
            got = run(*emu, w / f"p{opt}", gen / "image.bin", results)
            if got != want:
                raise SystemExit(f"random program {seed} {opt} on {host} differs: " + str([(i, g, x) for i, (g, x) in enumerate(zip(got.split(), want.split())) if g != x][:8]))
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(one, seeds))
    print(f"random programs: {len(seeds)}, each at three levels, the same results as the native build")


def test_saves(d: Path) -> None:
    for opt in ("-O1", "-O2"):
        results = make_dol(d, opt, "saves.c")
        with (d / "symbols.txt").open("a") as f:
            for a, _, n in (x.split() for x in run(PPC + "nm", d / "guest.elf").splitlines()):
                if re.match("_(save|rest)[gf]pr", n):
                    f.write(f"{n} = .text:0x{a.upper()}; // type:" + (f"function size:0x{SIZES[n]:X}" if n in SIZES else "label") + " scope:global\n")
        gen = d / f"saves{opt}"
        run(sys.executable, ROOT / "recomp/recomp.py", "--dol", d / "guest.dol", "--symbols", d / "symbols.txt", "--out", gen)
        code = (gen / "code_0000.c").read_text()
        text = code[code.index("/* outer */"):]
        if re.search(r"l\.r\[2[67]\] = rt_rs32", text[:text.index("\n}\n")]):
            raise SystemExit("outer still restores registers that are its own")
        text = code[code.index("/* wide */"):]
        if re.search(r"c->(r\[3[01]\]|f\[31\]|ps1\[31\])", text[:text.index("\n}\n")]):
            raise SystemExit("wide passes on registers that are its own")
        for host, (cc, emu) in HOSTS.items():
            run(*cc, *WARN, f"-I{gen}", "-o", d / "saves", *gen.glob("*.c"), *CORE, ALONE, ROOT / "tests/host.c", "-lpthread", "-lm")
            got = run(*emu, d / "saves", gen / "image.bin", results).split()
            if [int(x, 16) for x in got[:35]] != [1] * 34 + [0]:
                raise SystemExit(f"saved registers {opt} on {host}: {got[:32]}")
    print("saved registers: kept over calls, as the game's compiler saves them")


SIZES = {"_savegpr_26": 28, "_restgpr_26": 28, "_savefpr_30": 12, "_restfpr_30": 12}
MAIN = "%s u32 main_value = 1000, main_table[4] = {7, 77, 777, 7777}; u32 main_mix(u32 a, u32 b) { return a * 31 + (b ^ a >> 3); }"


def test_module(d: Path) -> None:
    (d / "main_n.c").write_text(MAIN % '#define NATIVE\n#include <stdio.h>\n#include "module.c"\n' + """
        int main(void) { u32 out[64], n = module_run(out); for (u32 i = 0; i < n; i++) printf("%08X\\n", out[i]); }""")
    (d / "main_g.c").write_text("typedef unsigned u32;\n#include \"helpers.h\"\n" + MAIN % "" + " u32 results[64]; void guest_main(void) { results[0] = main_mix(1, main_value); }")
    run("gcc", "-O1", f"-I{ROOT / 'tests'}", "-o", d / "module_native", d / "main_n.c")
    want = run(d / "module_native")
    make_dol(d, "-O1", d / "main_g.c")
    at = {n: int(a, 16) for a, _, n in (x.split() for x in run(PPC + "nm", d / "guest.elf").splitlines())}
    r13 = at["main_value"] - 0x100
    with (d / "symbols.txt").open("a") as f:  # a second way into main_mix, as the register save helpers have
        for n in at:
            if re.match("_(save|rest)[gf]pr", n):
                f.write(f"{n} = .text:0x{at[n]:X}; // type:label scope:global\n")
        f.write(f"inside = .text:0x{at['main_mix'] + 4:X}; // type:label scope:global\n")
    for opt in ("-O0", "-O2", "-O3"):
        run(PPC + "gcc", *GUEST, opt, "-c", "-o", d / "module.o", ROOT / "tests/module.c")
        rso, how = make_rso.build((d / "module.o").read_bytes(), "module_run")
        (d / "files").mkdir(exist_ok=True)
        (d / "files/module.rso").write_bytes(rso)
        gen = d / f"mod{opt}"
        print(f"module {opt}:", run(sys.executable, ROOT / "recomp/recomp.py", "--dol", d / "guest.dol", "--symbols", d / "symbols.txt",
                                    "--out", gen, "--modules", d / "files").strip().splitlines()[-1])
        if f"f_{at['main_mix'] + 4:08X}(Ctx *c)" not in (gen / "code_0000.c").read_text():
            raise SystemExit("a label inside a function has no entry")
        for host, (cc, emu) in HOSTS.items():
            exe = d / f"mod_{host}{opt}"
            run(*cc, *WARN, f"-I{gen}", "-o", exe, *gen.glob("*.c"), *CORE, ALONE, ROOT / "tests/module_host.c", "-lpthread", "-lm")
            for base in (0x80900000, 0x80B12340):
                (d / "linked").write_bytes(make_rso.link(rso, how, base, base + 0x20000, at, r13))
                got = run(*emu, exe, gen / "image.bin", d / "linked", f"{base:x}", f"{r13:x}", f"{how['run']:x}", "80C00000")
                if got != f"[module] module.plf at {base:08X}\n{want}module_run+0x8\n":
                    raise SystemExit(f"module {opt} on {host} at {base:08X} differs:\n{got}\nwanted:\n{want}")
        print(f"module {opt}: the same results as the native build, at two addresses")


OS_WANT = """start
workers 2
a {a}
b {b}
again {a}
slept
alarms 1
spinner 777
dsp
task 0
mixed 2
left 19200
right 9600
audio
in step
lost 0
picture
copied 139072
size 80060
greys 0
wide 1
buttons 11
arena 101
style 1110
buttons 21
root 101500
pointer 20
strap 14
save 20000
save 20111
hair 1
faces 1016
no pad 1
pad 0
kind 2
samples
remote 1024
locked cache
wrong 0
deep
read 1
arg 42
sum {sum}
bad read 2
past the end 2
error 336128
hid 262145
create 0
exists 105
wrote 8
got 8
monster
moved 0
again 0
kept 8
hunter!
none 106
escape 6
retraces
end
"""


def worker(n: int) -> int:
    x, h = float(n), n
    for i in range(5):
        x = x * 1.5 + i
        h = (h * 31 + int(x)) & 0xFFFFFFFF
    return h


def make_disc(d: Path, rng: random.Random) -> int:
    """An extracted disc with two files, one in a folder; returns the checksum the guest makes of the second's start."""
    (d / "sys").mkdir(parents=True)
    (d / "files/dir").mkdir(parents=True)
    names, data = b"\0dir\0a.bin\0b.bin\0", rng.randbytes(0x1234)  # shorter than the read: zeros follow
    (d / "files/dir/a.bin").write_bytes(data)
    (d / "files/b.bin").write_bytes(rng.randbytes(100))
    fst = struct.pack(">12I", 1 << 24, 0, 4, 1 << 24 | 1, 0, 3, 5, 0x100000 >> 2, len(data), 11, 0x200000 >> 2, 100) + names
    boot = bytearray(0x440)
    boot[:6] = b"TEST01"
    struct.pack_into(">3I", boot, 0x424, 0x80000 >> 2, (len(fst) + 3) >> 2, (len(fst) + 3) >> 2)
    (d / "sys/boot.bin").write_bytes(boot)
    (d / "sys/bi2.bin").write_bytes(bytes(0x2000))
    (d / "sys/fst.bin").write_bytes(fst)
    s = 0
    for b in data.ljust(0x1800, b"\0"):
        s = (s * 33 + b) & 0xFFFFFFFF
    return s


def test_system(d: Path, rng: random.Random) -> None:
    make_dol(d, "-O2", "os_guest.c")
    gen, src = d / "os", [ROOT / "runtime" / f"{n}.c" for n in ("rt_os", "rt_trap", "rt_ios", "rt_pad", "rt_watch", "game", "achieve", "g3d", "main")]
    awards = make_awards(d)
    run(sys.executable, ROOT / "recomp/recomp.py", "--dol", d / "guest.dol", "--symbols", d / "symbols.txt", "--out", gen,
        "--replace", ROOT / "config/replace.txt", "--allow-missing")
    for host, (cc, emu) in HOSTS.items():
        disc = d / f"disc_{host}"
        want = OS_WANT.format(a=worker(1), b=worker(2), sum=make_disc(disc, rng))
        (disc / "image.bin").write_bytes((gen / "image.bin").read_bytes())
        exe = d / f"os_{host}"
        link = [*cc, *WARN, f"-I{gen}", f"-I{awards}", "-Wl,--wrap=rename", "-o", exe, *gen.glob("*.c"), *src, ROOT / "tests/fatx.c"]
        gl = host == "x86" and have_opengl(d)
        if gl:
            run(*link, *CORE[:-1], ROOT / "runtime/gpu_gl.c", "-lEGL", "-lGL", "-lpthread", "-lm")
        else:
            run(*link, *CORE, "-lpthread", "-lm")
        out = run(*emu, exe, disc, "60", timeout=90, env={**os.environ, "MHTRI360_SHOTS": str(disc), "MHTRI360_POINTER": "1"})
        shot = disc / "quadro_000001.bmp"
        if gl and shot.exists():  # halves, red and green, bottom row first and blue before green
            data = shot.read_bytes()[54 + 100 * 640 * 3:]
            if data[300:303] != b"\0\0\xff" or data[1500:1503] != b"\0\xff\0":
                raise SystemExit(f"the guest's picture is wrong: {data[300:303]!r} {data[1500:1503]!r}")
            glow = shot.read_bytes()[54 + 355 * 640 * 3 + 30:][:3]
            if max(abs(v - 19) for v in glow) > 1:  # red's brightness, 76, less half, halved
                raise SystemExit(f"the game's glow is wrong: {glow!r}")
            at = lambda x, y: tuple(shot.read_bytes()[54 + (359 - y * 360 // 456) * 640 * 3 + 3 * x:][:3])
            if max(at(424, 235)) < 250 or min(at(424, 235)) < 250 or max(at(415, 232)[:2]) > 100 or at(415, 232)[2] < 150 or at(532, 232) != (64, 64, 64):
                raise SystemExit(f"the game's button is wrong: {at(424, 235)} {at(415, 232)} {at(532, 232)}")
            if (disc / "folhas.txt").read_text() != "8: 189,52 215,78 as 64x64\n8: 10,20 30,40 as 64x64\n" or \
                    (disc / "folha_008.bmp").read_bytes()[54:] != b"@" * (256 * 256 * 3):
                raise SystemExit("the sheets kept to find the buttons are wrong")
            if "[drawing] 51: 10,20 30,40 of 256x256\n" + 20 * f"    |{20 * ':'}\n" not in out:
                raise SystemExit(f"the guides' buttons aren't in the log:\n{out}")
            print("system: the guest's picture, its glow and a button, through the GPU")
        sound = disc / "som.wav"
        if host == "x86" and (not sound.exists() or max(sound.read_bytes()[45:4000:2]) != 75):  # the triangle's top, 19200
            raise SystemExit("the guest's sound didn't reach som.wav")
        got = "".join(x + "\n" for x in out.splitlines() if not x.startswith(("[", "    ")))
        if got != want or "[wrong] a write at 4C000074" not in out or "[wrong] calls too deep" not in out:
            raise SystemExit(f"system on {host} differs; the log:\n{out}\nwanted:\n{want}")
        print(f"system ({host}): threads, sleep, retraces, disc and NAND, DSP, pad")


def have_opengl(d: Path) -> bool:
    (d / "gl.c").write_text("#include <EGL/egl.h>\n#include <GL/gl.h>\nint main(void) { glFinish(); return eglGetError() == 0; }\n")
    return subprocess.run(["gcc", "-o", d / "gl", d / "gl.c", "-lEGL", "-lGL"], capture_output=True).returncode == 0


def test_cache(d: Path) -> None:
    """The compiled shaders' file, from one run to the next."""
    exe, f = d / "cache_test", d / "shaders.bin"
    run("gcc", "-std=gnu17", "-O1", *WARN, "-fsanitize=address,undefined", "-fno-sanitize-recover", "-o", exe, ROOT / "tests/cache_test.c", ROOT / "runtime/gpu_cache.c", "-lpthread")

    def expect(want: str, *args: object) -> None:
        r = subprocess.run([exe, f, *map(str, args)], capture_output=True, text=True, env=os.environ | {"ASAN_OPTIONS": "detect_leaks=0"})
        if r.returncode or r.stdout.strip() != want:
            raise SystemExit(f"cache {args}: {r.stdout}{r.stderr}, not {want}")
    expect("0 0", "a", 0, 120)
    expect("120 120", "a", 0, 200)
    b = f.read_bytes()
    expect("200 200", "a", 0, 200)
    if f.read_bytes() != b:
        raise SystemExit("cache: written without anything new")
    f.write_bytes(b[:-5])                    # switched off while it was being written
    expect("199 199", "a", 0, 201)
    expect("201 201", "a", 0, 201)
    b = bytearray(f.read_bytes())
    b[len(b) // 2] ^= 4
    f.write_bytes(b)
    good = int(subprocess.run([exe, f, "a", "0", "201"], capture_output=True, text=True).stdout.split()[0])
    if not 60 < good < 140:
        raise SystemExit(f"cache: {good} of a file damaged in the middle")
    expect("201 201", "a", 0, 201)
    expect("0 0", "b", 0, 10)                # another compiler's
    expect("10 10", "b", 0, 10)
    for junk in (b"", b"x", bytes(5000)):
        f.write_bytes(junk)
        expect("0 0", "b", 0, 10)
        expect("10 10", "b", 0, 10)
    print("cache: the shaders' file, whole, cut short, damaged and of another compiler")


def test_graphics(d: Path) -> None:
    exe = d / "gx_test"
    src = [ROOT / "tests/gx_test.c", ALONE, *(ROOT / "runtime" / f"{n}.c" for n in ("gx_shader", "gx_texture", "gx_record", "gx_icon", "gpu_queue", "gpu_gl"))]
    parts = [ALONE, *(ROOT / "runtime" / f"{n}.c" for n in ("gx_shader", "gx_texture", "gx_record", "gx_icon", "gpu_queue", "gpu_none"))]
    for name, (cc, emu) in {"x86": HOSTS["x86"], "ppc": HOSTS["ppc"], "ppc with vectors": ([PPC + "gcc", "-static", "-ffp-contract=off", "-mcpu=7400", "-maltivec"], QEMU)}.items():
        run(*cc, "-std=gnu17", *WARN, "-Wno-psabi", "-o", d / "vertex_test", ROOT / "tests/vertex_test.c", *parts, "-lm", "-lpthread")
        print(f"graphics ({name}): {run(*emu, d / 'vertex_test').strip()}, as one number at a time")
    if not have_opengl(d):
        print("graphics: SKIPPED, no OpenGL to build with (libegl-dev, libgl-dev)")
        return
    run("gcc", "-std=gnu17", "-O1", *WARN, f"-I{ROOT / 'runtime'}", "-o", exe, *src, "-lEGL", "-lGL", "-lm")
    run("gcc", "-std=gnu17", "-O1", *WARN, f"-I{ROOT / 'runtime'}", "-o", d / "gx_replay", ROOT / "tests/gx_replay.c", *src[1:], "-lEGL", "-lGL", "-lm")
    for how, args in (("alone", []), ("with two threads for the vertices", ["-", "2"])):
        r = subprocess.run([exe, *args], capture_output=True, text=True, timeout=300)
        if r.returncode == 77:
            print("graphics: SKIPPED, no OpenGL 4.5 here")
        elif r.returncode:
            raise SystemExit(f"graphics, {how}: {r.stdout}{r.stderr}")
        else:
            print(f"graphics, {how}: {r.stdout.splitlines()[-1]}")


def test_trap(d: Path) -> None:
    """The loads and stores that the console's trap handler does by hand."""
    names = "lwz lwzu lbz lbzu lhz lhzu lha lhau stw stwu stb stbu sth sthu lfs lfsu lfd lfdu stfs stfsu stfd stfdu".split()
    lines = [f"{n} {'f' if 'f' in n else 'r'}7,40(r4)" for n in names] + ["lmw r26,40(r4)", "stmw r26,40(r4)"]
    names = "lwz lwzu lbz lbzu lhz lhzu lha lhau stw stwu stb stbu sth sthu lfs lfsu lfd lfdu stfs stfsu stfd stfdu".split()
    lines += [f"{n}x {'f' if 'f' in n else 'r'}7,r4,r5" for n in names] + ["stfiwx f7,r4,r5"]
    lines += [f"{n} r7,r4,r5" for n in ("lwbrx", "lhbrx", "stwbrx", "sthbrx")]
    words = assemble(lines, d)
    asm = [".text"]
    for i, w in enumerate(words):
        asm.append(f"n_{i}: stwu 1,-112(1)\n stmw 13,24(1)\n mr 31,3\n lwz 4,60(31)\n lwz 5,68(31)\n lwz 7,84(31)\n lfd 7,{0x128 + 56}(31)")
        asm += [f" lwz {r},{0x18 + 8 * r + 4}(31)" for r in range(26, 31)]
        many = lines[i].startswith(("lmw", "stmw"))
        if many:  # r31 goes and comes with the others: the context's place waits on the stack
            asm.append(f" stw 31,16(1)\n lwz 31,{0x18 + 8 * 31 + 4}(31)")
        asm.append(f" .long {w}")
        if many:
            asm.append(f" lwz 3,16(1)\n stw 31,{0x18 + 8 * 31 + 4}(3)\n mr 31,3")
        asm += [f" stw {r},{0x18 + 8 * r + 4}(31)" for r in range(26, 31)]
        asm.append(f" stw 4,60(31)\n stw 7,84(31)\n stfd 7,{0x128 + 56}(31)\n lmw 13,24(1)\n addi 1,1,112\n blr")
    asm.append('.section .rodata\n.globl insns\ninsns:' + "".join(f"\n .long {w}, n_{i}" for i, w in enumerate(words)))
    asm.append(f'.globl insn_count\ninsn_count: .long {len(words)}\n.section .note.GNU-stack,"",@progbits')
    (d / "traps.S").write_text("\n".join(asm) + "\n")
    run(PPC + "gcc", "-static", *WARN, "-mcpu=750", "-o", d / "trap", ROOT / "tests/trap_test.c", ROOT / "runtime/rt_trap.c", d / "traps.S")
    print(run(*QEMU, d / "trap"), end="")


def test_sound(d: Path) -> None:
    for host, (cc, emu) in HOSTS.items():
        exe = d / f"ax_{host}"
        run(*cc, "-std=gnu17", *WARN, "-o", exe, ROOT / "tests/ax_test.c", ROOT / "runtime/ax_mix.c")
        got = run(*emu, exe).strip()
        if got != "3207 voices, 554A7449":
            raise SystemExit(f"sound on {host}: {got}")
        print(f"sound ({host}): {got}, as the mixer it was ported from")
        exe = d / f"pace_{host}"
        run(*cc, "-std=gnu17", *WARN, "-Wno-unused-function", "-o", exe, ROOT / "tests/pace_test.c")
        print(f"sound's pace ({host}):", run(*emu, exe).strip())
        if host == "x86":
            run(*cc, "-std=gnu17", *WARN, "-o", d / "watch", ROOT / "tests/watch_test.c", "-lpthread")
            run(d / "watch")
            print("watch: tells of a game that has stopped, and ends none")
            awards = make_awards(d)
            check_database((awards / "conquistas.bin").read_bytes())
            run(*cc, "-std=gnu17", *WARN, f"-I{awards}", "-o", d / "achieve", ROOT / "tests/achieve_test.c")
            print("achievements:", run(d / "achieve").strip())
        for flags in ([], ["-maltivec", "-mabi=altivec"]) if host == "ppc" else ([],):
            exe = d / f"reverb_{host}{len(flags)}"
            run(*cc, "-std=gnu17", "-ffp-contract=off", *WARN, "-O3", *flags, "-Wno-psabi", "-o", exe, ROOT / "tests/reverb_test.c",
                ROOT / "runtime/ax_reverb.c", ROOT / "runtime/rt_math.c", "-lm")
            print(f"reverbs and matrices ({host}{', vectors' if flags else ''}):", run(*emu, exe).strip())
            exe = d / f"g3d_{host}{len(flags)}"
            run(*cc, "-std=gnu17", "-ffp-contract=off", *WARN, *flags, "-Wno-psabi", "-o", exe, ROOT / "tests/g3d_test.c", ROOT / "runtime/g3d.c", "-lm")
            print(f"models ({host}{', vectors' if flags else ''}):", run(*emu, exe).strip() + ",", run(*emu, exe, "1").strip())


def make_awards(d: Path) -> Path:
    shutil.copytree(ROOT / "conquistas", d / "conquistas", ignore=shutil.ignore_patterns("*.png", "nomes.txt"), dirs_exist_ok=True) # not someone's own
    run(sys.executable, ROOT / "tools/conquistas.py", d / "conquistas", "4D485452", "Monster Hunter Tri", d / "conquistas")
    return d / "conquistas"


def check_database(b: bytes) -> None:
    """The achievements' database, read as Xenia does (its xdbf_io.cc and spa_info.cc)"""
    magic, version, entries, used, frees, _ = struct.unpack_from(">4s5I", b)
    content = 24 + 18 * entries + 8 * frees
    parts, order = {}, []
    for i in range(used):
        section, number, at, size = struct.unpack_from(">HQII", b, 24 + 18 * i)
        parts[section, number] = b[content + at:content + at + size]
        assert len(parts[section, number]) == size
        order.append((section, number))
    assert magic == b"XDBF" and version == 0x10000 and order == sorted(order) and struct.unpack_from(">I", b, 24 + 18 * entries)[0] == len(b) - content
    strings = {}
    for language in (1, 9):
        t = parts[3, language]
        _, _, size, n = struct.unpack_from(">4sIIH", t)
        at, table = 14, {}
        for _ in range(n):
            k, length = struct.unpack_from(">HH", t, at)
            table[k] = t[at + 4:at + 4 + length].decode()
            at += 4 + length
        assert at == len(t) == size + 12
        strings[language] = table
    t = parts[1, int.from_bytes(b"XACH", "big")]
    n, total = struct.unpack_from(">H", t, 12)[0], 0
    assert n == 57 and len(t) == 14 + 36 * n
    for i in range(n):
        number, name, done, undone, image, score, _, flags = struct.unpack_from(">HHHHIHHI", t, 14 + 36 * i)
        assert number == i + 1 and flags & 7 and parts[2, image][:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack_from(">II", parts[2, image], 16) == (64, 64)
        assert all(s[name] and s[done] and s[undone] and len(s[name]) <= 32 and len(s[done]) <= 100 for s in strings.values())
        total += score
    assert total == 1000 and strings[1][0x8000] == "Monster Hunter Tri" and (2, 0x8000) in parts


def make_movie_frame(rng: random.Random, w: int, h: int, restart: int) -> tuple[bytes, list[bytes]]:
    """A THP picture of random coefficients, and its three planes by the inverse DCT's definition"""
    zigzag = sorted(range(64), key=lambda i: (i // 8 + i % 8, i // 8 if (i // 8 + i % 8) % 2 else i % 8))
    quant = [[rng.randrange(1, 12) for _ in range(64)] for _ in range(2)]
    # Codes from 2 to 16 bits: one of each length, then what is left at 16 (all ones stays free)
    sizes = [r << 4 | s for r in range(16) for s in range(1, 9)] + [0x00, 0xF0]
    rng.shuffle(sizes)
    counts = [0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, len(sizes) - 7]
    dc_counts, dc_symbols = [0, 1, 5, 1, 1, 1] + [0] * 10, list(range(9))

    def codes(counts: list[int], symbols: list[int]) -> dict[int, str]:
        out, code, n = {}, 0, 0
        for length, k in enumerate(counts, 1):
            for _ in range(k):
                out[symbols[n]] = f"{code:0{length}b}"
                code, n = code + 1, n + 1
            code <<= 1
        return out

    ac, dc = codes(counts, sizes), codes(dc_counts, dc_symbols)

    def number(v: int) -> tuple[int, str]:
        n = abs(v).bit_length()
        return n, f"{v if v > 0 else v + (1 << n) - 1:0{n}b}" if n else ""

    cos = [[math.cos((2 * x + 1) * u * math.pi / 16) * (math.sqrt(.125) if not u else .5) for u in range(8)] for x in range(8)]
    planes = [bytearray(w * h), bytearray(w * h // 4), bytearray(w * h // 4)]
    bits, last, mcus = "", [0, 0, 0], 0
    for my in range(0, h, 16):
        for mx in range(0, w, 16):
            for b in range(6):
                c = max(0, b - 3)
                block = [0] * 64
                block[0] = max(-250, min(250, last[c] + rng.randrange(-200, 201) // (1 + 9 * rng.randrange(2))))
                n, extra = number(block[0] - last[c])
                last[c] = block[0]
                bits += dc[n] + extra
                run = 0
                for k in range(1, 64) if rng.randrange(4) else ():
                    v = rng.randrange(-20, 21) if rng.randrange(12) == 0 else 0
                    if not v:
                        run += 1
                        continue
                    while run > 15:
                        bits, run = bits + ac[0xF0], run - 16
                    n, extra = number(v)
                    bits += ac[run << 4 | n] + extra
                    block[zigzag[k]], run = v, 0
                if not block[63]:
                    bits += ac[0]
                f = [block[i] * quant[c > 0][i] for i in range(64)]
                rows = [[sum(f[v * 8 + u] * cos[x][u] for u in range(8)) for x in range(8)] for v in range(8)]
                left, top, wide = (mx + b % 2 * 8, my + b // 2 * 8, w) if b < 4 else (mx // 2, my // 2, w // 2)
                for y in range(8):
                    for x in range(8):
                        p = sum(rows[v][x] * cos[y][v] for v in range(8)) + 128
                        planes[c][(top + y) * wide + left + x] = int(max(0, min(255, p)))
            mcus += 1
            if restart and mcus % restart == 0:
                bits, last = bits + "0" * (-len(bits) % 8), [0, 0, 0]
    bits += "0" * (-len(bits) % 8)

    def segment(marker: int, body: list[int]) -> bytes:
        return bytes([0xFF, marker]) + struct.pack(">H", len(body) + 2) + bytes(body)

    head = b"\xff\xd8" + segment(0xDB, [0] + [quant[0][i] for i in zigzag] + [1] + [quant[1][i] for i in zigzag])
    head += segment(0xC0, [8, h >> 8, h & 255, w >> 8, w & 255, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1])
    head += segment(0xC4, [0, *dc_counts, *dc_symbols]) + segment(0xC4, [0x10, *counts, *sizes])
    head += segment(0xC4, [1, *dc_counts, *dc_symbols, 0x11, *counts, *sizes])
    if restart:
        head += segment(0xDD, [0, restart])
    return head + segment(0xDA, [3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0]) + int(bits, 2).to_bytes(len(bits) // 8, "big"), [bytes(p) for p in planes]


def test_movie(d: Path, rng: random.Random) -> None:
    hosts = {"x86": HOSTS["x86"], "ppc": ([PPC + "gcc", "-static", "-ffp-contract=off", "-mcpu=7400", "-maltivec"], QEMU)}
    for host, (cc, _) in hosts.items():
        run(*cc, "-std=gnu17", *WARN, "-Wno-psabi", "-DTHP_ALONE", "-o", d / f"thp_{host}", ROOT / "tests/thp_test.c", ROOT / "runtime/thp.c")
    for w, h, restart in ((96, 64, 0), (64, 48, 3), (16, 16, 1), (640, 32, 0)):
        frame, planes = make_movie_frame(rng, w, h, restart)
        (d / "frame.thp").write_bytes(frame)
        want = b"".join(planes)
        for host, (_, emu) in hosts.items():
            got = subprocess.run([*map(str, emu), str(d / f"thp_{host}"), str(d / "frame.thp"), str(w), str(h)], capture_output=True)
            worst = max((abs(a - b) for a, b in zip(got.stdout, want)), default=99)
            if got.returncode or len(got.stdout) != len(want) or worst > 1:
                raise SystemExit(f"movie on {host}, {w}x{h}: exit {got.returncode}, {len(got.stdout)} bytes, {worst} off; {got.stdout[:40]!r}")
    print("movie: 4 pictures the same as the inverse DCT's definition, to one level, on both hosts")


def main() -> None:
    only = sys.argv[1] if len(sys.argv) > 1 else ""
    rng = random.Random(1)
    with tempfile.TemporaryDirectory() as t:
        d = Path(t)
        if only in ("", "cpu"):
            test_instructions(d, rng)
            test_paired(d, rng)
            test_effects(d, rng)
            test_assembler(d, rng)
            test_trap(d)
        if only in ("", "random"):
            seeds = range(int(sys.argv[2]), int(sys.argv[3])) if len(sys.argv) > 3 else range(1, 13)
            test_random(d, seeds)
        if only in ("", "code"):
            with ThreadPoolExecutor() as pool:   # each in a folder of its own
                for f, sub in [(pool.submit(f, sub), sub) for f in (test_program, test_module, test_saves) if not (sub := d / f.__name__).mkdir()]:
                    f.result()
        if only in ("", "system"):
            test_system(d, rng)
        if only in ("", "movie"):
            test_movie(d, rng)
        if only in ("", "sound"):
            test_sound(d)
        if only in ("", "graphics"):
            test_cache(d)
            test_graphics(d)
    print("all passed")


if __name__ == "__main__":
    main()
