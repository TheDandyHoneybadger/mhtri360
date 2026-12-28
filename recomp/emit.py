"""Broadway (PowerPC 750CL) instructions to C.

A guest function becomes `void f_XXXXXXXX(Ctx *c)`. Branches inside it are gotos, `bl` is a C call, `blr` a return,
and a branch out of it a tail call. The meaning of anything longer than an expression is in runtime/ppc_rt.h.
"""
from __future__ import annotations

import re

SPR = {1: "xer", 8: "lr", 9: "ctr"}


def bits(w: int, first: int, last: int) -> int:
    """Bits first..last, numbered as IBM does: 0 is the most significant."""
    return (w >> (31 - last)) & ((1 << (last - first + 1)) - 1)


def sext(v: int, n: int) -> int:
    return v - (1 << n) if v >> (n - 1) else v


def mask(mb: int, me: int) -> int:
    a, b = 0xFFFFFFFF >> mb, (0xFFFFFFFF << (31 - me)) & 0xFFFFFFFF
    return a & b if mb <= me else a | b


def r(n: int) -> str:
    return f"c->r[{n}]"


def branch_target(w: int, pc: int) -> int | None:
    """Target of a direct branch."""
    op = w >> 26
    if op == 18:
        d = sext(w & 0x03FFFFFC, 26)
    elif op == 16:
        d = sext(w & 0xFFFC, 16)
    else:
        return None
    return (d if w & 2 else pc + d) & 0xFFFFFFFF


def condition(w: int) -> str:
    """C condition of a bc/bclr/bcctr; counts CTR down when the instruction does."""
    bo, bi = bits(w, 6, 10), bits(w, 11, 15)
    parts = []
    if not bo & 4:
        parts.append(f"(--c->ctr {'==' if bo & 2 else '!='} 0)")
    if not bo & 16:
        t = f"(c->cr[{bi >> 2}] & {8 >> (bi & 3)})"
        parts.append(t if bo & 8 else f"!{t}")
    # CTR first: it counts down whatever the CR bit says
    return " && ".join(parts)


# X/XO forms: value of the destination register
ARITH = {
    266: "{a} + {b}", 40: "{b} - {a}", 235: "{a} * {b}",
    75: "(uint32_t)(((int64_t)(int32_t){a} * (int32_t){b}) >> 32)",
    11: "(uint32_t)(((uint64_t){a} * {b}) >> 32)",
    491: "rt_divw({a}, {b})", 459: "rt_divwu({a}, {b})", 104: "0u - {a}",
    10: "rt_adc(c, {a}, {b}, 0)", 138: "rt_adc(c, {a}, {b}, c->ca)",
    8: "rt_adc(c, ~{a}, {b}, 1)", 136: "rt_adc(c, ~{a}, {b}, c->ca)",
    202: "rt_adc(c, {a}, 0, c->ca)", 234: "rt_adc(c, {a}, 0xFFFFFFFFu, c->ca)",
    200: "rt_adc(c, ~{a}, 0, c->ca)", 232: "rt_adc(c, ~{a}, 0xFFFFFFFFu, c->ca)",
}
OVERFLOW = {
    **{x: "rt_add_overflows({a}, {b}, v)" for x in (266, 10, 138)},
    **{x: "rt_add_overflows(~{a}, {b}, v)" for x in (40, 8, 136)},
    202: "rt_add_overflows({a}, 0, v)", 234: "rt_add_overflows({a}, ~0u, v)",
    200: "rt_add_overflows(~{a}, 0, v)", 232: "rt_add_overflows(~{a}, ~0u, v)", 104: "a == 0x80000000u",
    235: "(int64_t)(int32_t){a} * (int32_t){b} != (int32_t)v", 459: "!b",
    491: "!b || (a == 0x80000000u && b == ~0u)",
}
LOGIC = {
    28: "{s} & {b}", 60: "{s} & ~{b}", 444: "{s} | {b}", 412: "{s} | ~{b}", 316: "{s} ^ {b}",
    124: "~({s} | {b})", 476: "~({s} & {b})", 284: "~({s} ^ {b})",
    24: "rt_slw({s}, {b})", 536: "rt_srw({s}, {b})", 792: "rt_sraw(c, {s}, {b})",
    26: "rt_cntlzw({s})", 954: "(uint32_t)(int32_t)(int8_t){s}", 922: "(uint32_t)(int32_t)(int16_t){s}",
}
CROPS = {257: "x & y", 129: "x & !y", 289: "x == y", 225: "!(x & y)", 33: "!(x | y)", 449: "x | y", 417: "x | !y",
         193: "x ^ y"}
# D-form opcode and X-form extended opcode -> (kind, updates RA)
MEM_D = {32: "lwz", 33: "lwzu", 34: "lbz", 35: "lbzu", 36: "stw", 37: "stwu", 38: "stb", 39: "stbu", 40: "lhz",
         41: "lhzu", 42: "lha", 43: "lhau", 44: "sth", 45: "sthu", 48: "lfs", 49: "lfsu", 50: "lfd", 51: "lfdu",
         52: "stfs", 53: "stfsu", 54: "stfd", 55: "stfdu"}
MEM_X = {23: "lwz", 55: "lwzu", 87: "lbz", 119: "lbzu", 151: "stw", 183: "stwu", 215: "stb", 247: "stbu", 279: "lhz",
         311: "lhzu", 343: "lha", 375: "lhau", 407: "sth", 439: "sthu", 535: "lfs", 567: "lfsu", 599: "lfd",
         631: "lfdu", 663: "stfs", 695: "stfsu", 727: "stfd", 759: "stfdu", 983: "stfiwx",
         534: "lwbrx", 790: "lhbrx", 662: "stwbrx", 918: "sthbrx"}
# {n} and {at}: "" and the address, or, for an access that can only mean memory, "n" and its base and distance
ACCESS = {
    "lwz": "c->r[{t}] = rt_r{n}32({at});", "lbz": "c->r[{t}] = rt_r{n}8({at});", "lhz": "c->r[{t}] = rt_r{n}16({at});",
    "lha": "c->r[{t}] = (uint32_t)(int32_t)(int16_t)rt_r{n}16({at});",
    "stw": "rt_w{n}32({at}, c->r[{t}]);", "stb": "rt_w{n}8({at}, (uint8_t)c->r[{t}]);", "sth": "rt_w{n}16({at}, (uint16_t)c->r[{t}]);",
    "lwbrx": "c->r[{t}] = rt_swap32(rt_r{n}32({at}));", "lhbrx": "c->r[{t}] = rt_swap16(rt_r{n}16({at}));",
    "stwbrx": "rt_w{n}32({at}, rt_swap32(c->r[{t}]));", "sthbrx": "rt_w{n}16({at}, rt_swap16((uint16_t)c->r[{t}]));",
    "lfs": "rt_fill(c, {t}, rt_rf{n}32({at}));", "lfd": "c->f[{t}].d = rt_rf{n}64({at});",
    "stfs": "rt_wf{n}32({at}, c->f[{t}].d);", "stfd": "rt_wf{n}64({at}, c->f[{t}].d);", "stfiwx": "rt_wfi{n}({at}, c->f[{t}].d);",
}
# Cache and ordering instructions with nothing to do: host caches are coherent for the guest's memory
NOPS = {54: "dcbst", 86: "dcbf", 246: "dcbtst", 278: "dcbt", 470: "dcbi", 598: "sync", 854: "eieio", 982: "icbi"}

A5 = {21: "add", 20: "sub", 18: "div", 25: "mul", 29: "madd", 28: "msub", 31: "nmadd", 30: "nmsub"}
PS5 = {**A5, 10: "sum0", 11: "sum1", 12: "muls0", 13: "muls1", 14: "madds0", 15: "madds1", 23: "sel", 24: "res",
       26: "rsqrte"}
PS10 = {40: "neg", 72: "mr", 136: "nabs", 264: "abs", 528: "merge00", 560: "merge01", 592: "merge10", 624: "merge11"}


def memory(kind: str, t: int, a: int, base: str, off: str = "0u", near: bool = False) -> str:
    """near: the address is one in memory, never a hardware register's."""
    upd = kind[-1] == "u"
    near |= a == 1
    body = ACCESS[kind[:-1] if upd else kind].format(t=t, n="n" if near else "", at="b, d" if near else "b + d")
    # RA is written last: `stwu r1, -N(r1)` stores the old r1
    return f"{{ uint32_t b = {base}, d = {off}; {body}{f' {r(a)} = b + d;' if upd else ''} }}"


def rc0(w: int, s: str, d: int) -> str:
    return f"{s} rt_cr0(c, {r(d)});" if w & 1 else s


def op31(w: int, near: bool) -> str | None:
    d, a, b = bits(w, 6, 10), bits(w, 11, 15), bits(w, 16, 20)
    x10, x9 = bits(w, 21, 30), bits(w, 22, 30)
    ea = f"{r(a)} + {r(b)}" if a else r(b)
    if x10 in LOGIC:
        return rc0(w, f"{r(a)} = {LOGIC[x10].format(s=r(d), b=r(b))};", a)
    if x10 == 824:
        return rc0(w, f"{r(a)} = rt_sraw(c, {r(d)}, {b});", a)
    if x10 in MEM_X:
        return memory(MEM_X[x10], d, a, ea, near=near)
    if x10 in NOPS:
        return f"/* {NOPS[x10]} */"
    if x10 == 0:
        return f"rt_cmp(c, {d >> 2}, (int32_t){r(a)}, (int32_t){r(b)});"
    if x10 == 32:
        return f"rt_cmpl(c, {d >> 2}, {r(a)}, {r(b)});"
    if x10 == 4:
        return f"if (rt_trap({d}, {r(a)}, {r(b)})) rt_fault(c, \"tw\", PC);"
    if x10 == 1014:
        return f"rt_dcbz({ea});"
    if x10 == 20:  # one guest CPU, threads switch only in host calls: the reservation always holds
        return f"{r(d)} = rt_r32({ea});"
    if x10 == 150:
        return f"rt_w32({ea}, {r(d)}); c->cr[0] = (uint8_t)(2 | c->so);"
    if x10 == 19:
        return f"{r(d)} = rt_mfcr(c);"
    if x10 == 144:
        return f"rt_mtcrf(c, {bits(w, 12, 19)}, {r(d)});"
    if x10 == 512:
        return f"rt_mcrxr(c, {d >> 2});"
    if x10 in (339, 467, 371):
        n = b << 5 | a
        get, put = x10 != 467, SPR.get(n)
        if put == "xer":
            return f"{r(d)} = rt_mfxer(c);" if get else f"rt_mtxer(c, {r(d)});"
        if put:
            return f"{r(d)} = c->{put};" if get else f"c->{put} = {r(d)};"
        if 912 <= n <= 919:
            return f"{r(d)} = c->gqr[{n - 912}];" if get else f"c->gqr[{n - 912}] = {r(d)};"
        return f"{r(d)} = rt_mfspr(c, {n});" if get else f"rt_mtspr(c, {n}, {r(d)});"
    if x10 == 83:
        return f"{r(d)} = c->msr;"
    if x10 == 146:
        return f"c->msr = {r(d)}; RT_LOOP(c);"
    if x10 == 597:
        return f"rt_lswi(c, {d}, {r(a) if a else '0'}, {b or 32});"
    if x10 == 725:
        return f"rt_stswi(c, {d}, {r(a) if a else '0'}, {b or 32});"
    if x9 in ARITH:
        v = ARITH[x9].format(a=r(a), b=r(b))
        if x9 == 136 and a == b:  # all ones or none, by the carry, whatever was in the register
            v = "c->ca - 1u"
        if x10 == x9:
            return rc0(w, f"{r(d)} = {v};", d)
        if x9 in OVERFLOW:  # the form that records overflow; the carry it adds is read before v changes it
            o = OVERFLOW[x9].format(a="a", b="b")
            s = f"{{ uint32_t a = {r(a)}, b = {r(b)}, k = c->ca, v = {ARITH[x9].format(a='a', b='b')}; (void)b; (void)k; "
            return s + f"{r(d)} = v; rt_overflow(c, {o});{f' rt_cr0(c, {r(d)});' if w & 1 else ''} }}"
    if x10 in (595, 659):  # segment registers: nothing translates addresses here
        return f"{r(d)} = 0;"
    if x10 in (210, 242, 306, 566):
        return "/* address translation */"
    if x10 in (533, 661):
        f = "lswi" if x10 == 533 else "stswi"
        return f"rt_{f}(c, {d}, {ea}, c->xer_count);"
    return None


def psq(w: int, indexed: bool, near: bool) -> str:
    t, a = bits(w, 6, 10), bits(w, 11, 15)
    if indexed:
        xo = bits(w, 25, 30)
        one, i, store, upd = bits(w, 21, 21), bits(w, 22, 24), xo in (7, 39), xo >= 38
        off = r(bits(w, 16, 20))
    else:
        op = w >> 26
        one, i, store, upd = bits(w, 16, 16), bits(w, 17, 19), op >= 60, bool(op & 1)
        off = f"0x{sext(w & 0xFFF, 12) & 0xFFFFFFFF:X}u"
    base, off = (f"{r(a)} + {off}" if a else off, "0u") if indexed else (r(a) if a else "0u", off)
    u = f" {r(a)} = b + d;" if upd else ""
    return f"{{ uint32_t b = {base}, d = {off}; rt_psq_{'st' if store else 'l'}(c, {t}, b, d, {int(near or a == 1)}, {one}, {f'c->gqr[{i}]' if i else '0u'});{u} }}"  # GQR0 is 0 by the ABI


def recorded(s: str | None) -> str | None:
    """The form with a dot: FPSCR's summary goes to CR1."""
    return s and f"{s} c->cr[1] = c->fpscr >> 28;"


def paired(w: int, near: bool) -> str | None:
    d, a, b, k = (bits(w, i, i + 4) for i in (6, 11, 16, 21))
    x10, x5 = bits(w, 21, 30), w >> 1 & 31
    if bits(w, 25, 30) in (6, 7, 38, 39):
        return psq(w, True, near)
    if w & 1:
        return recorded(paired(w & ~1, near))
    if x10 in PS10:
        return f"rt_ps_{PS10[x10]}(c, {d}, {a}, {b});"
    if x10 in (0, 32, 64, 96):
        return f"rt_fcmp(c, {d >> 2}, c->{'ps1' if x10 >= 64 else 'f'}[{a}].d, c->{'ps1' if x10 >= 64 else 'f'}[{b}].d);"
    if x10 == 1014:
        return f"rt_dcbz({f'{r(a)} + ' if a else ''}{r(b)});"
    if x5 in PS5:
        return f"rt_ps_{PS5[x5]}(c, {d}, {a}, {b}, {k});"
    return None


def floating(w: int) -> str | None:
    d, a, b, k = (bits(w, i, i + 4) for i in (6, 11, 16, 21))
    x10, x5, single = bits(w, 21, 30), w >> 1 & 31, w >> 26 == 59
    if w & 1:
        return recorded(floating(w & ~1))
    if x5 in A5:
        return f"rt_f{A5[x5]}{'s' if single else ''}(c, {d}, {a}, {b}, {k});"
    if single:
        return f"rt_fres(c, {d}, {b});" if x5 == 24 else None
    if x5 == 23:
        return f"c->f[{d}].d = c->f[{a}].d >= 0.0 ? c->f[{k}].d : c->f[{b}].d;"
    if x5 == 26:
        return f"rt_frsqrte(c, {d}, {b});"
    return {
        0: f"rt_fcmp(c, {d >> 2}, c->f[{a}].d, c->f[{b}].d);", 32: f"rt_fcmp(c, {d >> 2}, c->f[{a}].d, c->f[{b}].d);",
        12: f"rt_frsp(c, {d}, {b});", 14: f"rt_fctiw(c, {d}, {b}, 0);", 15: f"rt_fctiw(c, {d}, {b}, 1);",
        40: f"c->f[{d}].d = -c->f[{b}].d;", 72: f"c->f[{d}].d = c->f[{b}].d;",
        136: f"c->f[{d}].d = -fabs(c->f[{b}].d);", 264: f"c->f[{d}].d = fabs(c->f[{b}].d);",
        134: f"rt_mtfsf(c, 0x{0x80 >> (d >> 2):X}, 0x{(b >> 1) * 0x11111111:X}u);",
        64: f"c->cr[{d >> 2}] = c->fpscr >> {28 - 4 * (a >> 2)} & 15;",
        583: f"c->f[{d}].u = 0xFFF8000000000000ull | c->fpscr;",
        711: f"rt_mtfsf(c, {bits(w, 7, 14)}, (uint32_t)c->f[{b}].u);",
        38: f"c->fpscr |= 0x{0x80000000 >> d:X}u;", 70: f"c->fpscr &= ~0x{0x80000000 >> d:X}u;",
    }.get(x10)


def linked(w: int, word: str, small_data: bool) -> str | None:
    """C for an instruction whose 16-bit field the game's linker fills in: `word` is its address in guest memory.
    With small_data the linker chooses the base register too."""
    op, d, a = w >> 26, bits(w, 6, 10), bits(w, 11, 15)
    signed, high = f"rt_linked(rt_mem_word({word}))", f"(rt_mem_word({word}) << 16)"
    base = f"{r(a)} + " if a else ""
    if small_data:
        base, signed = "", f"rt_small_data(c, rt_mem_word({word}))"
    if op == 14:
        return f"{r(d)} = {base}{signed};"
    if op in MEM_D:
        return memory(MEM_D[op], d, a, base + signed)
    if small_data:
        return None
    if op == 15:
        return f"{r(d)} = {base}{high};"
    if op in (12, 13):
        return f"{r(d)} = rt_adc(c, {r(a)}, {signed}, 0);" + (f" rt_cr0(c, {r(d)});" if op == 13 else "")
    if op in (24, 25):
        return f"{r(a)} = {r(d)} | {high if op == 25 else f'(rt_mem_word({word}) & 0xFFFF)'};"
    return None


def simple(w: int, near: bool = False) -> str | None:
    """C for an instruction that doesn't branch; None when it isn't translated. near: see memory."""
    op, d, a = w >> 26, bits(w, 6, 10), bits(w, 11, 15)
    imm, si = w & 0xFFFF, sext(w & 0xFFFF, 16) & 0xFFFFFFFF
    if op == 14:
        return f"{r(d)} = {f'{r(a)} + ' if a else ''}0x{si:X}u;"
    if op == 15:
        return f"{r(d)} = {f'{r(a)} + ' if a else ''}0x{imm << 16:X}u;"
    if op in MEM_D:
        return memory(MEM_D[op], d, a, r(a) if a else "0u", f"0x{si:X}u", near)
    if op in (24, 25, 26, 27, 28, 29):
        v = imm << 16 if op & 1 else imm
        if w == 0x60000000:
            return "/* nop */"
        s = f"{r(a)} = {r(d)} {'|' if op < 26 else '^' if op < 28 else '&'} 0x{v:X}u;"
        return s + f" rt_cr0(c, {r(a)});" if op >= 28 else s
    if op == 31:
        return op31(w, near)
    if op in (20, 21, 23):
        b, m = bits(w, 16, 20), mask(bits(w, 21, 25), bits(w, 26, 30))
        rot = f"rt_rotl({r(d)}, {f'{r(b)} & 31' if op == 23 else b})"
        s = f"({r(a)} & 0x{~m & 0xFFFFFFFF:X}u) | ({rot} & 0x{m:X}u)" if op == 20 else f"{rot} & 0x{m:X}u"
        return rc0(w, f"{r(a)} = {s};", a)
    if op == 10:
        return f"rt_cmpl(c, {d >> 2}, {r(a)}, 0x{imm:X}u);"
    if op == 11:
        return f"rt_cmp(c, {d >> 2}, (int32_t){r(a)}, (int32_t)0x{si:X}u);"
    if op == 7:
        return f"{r(d)} = {r(a)} * 0x{si:X}u;"
    if op == 8:
        return f"{r(d)} = rt_adc(c, ~{r(a)}, 0x{si:X}u, 1);"
    if op in (12, 13):
        return f"{r(d)} = rt_adc(c, {r(a)}, 0x{si:X}u, 0);" + (f" rt_cr0(c, {r(d)});" if op == 13 else "")
    if op == 3:
        return f"if (rt_trap({d}, {r(a)}, 0x{si:X}u)) rt_fault(c, \"twi\", PC);"
    if op in (46, 47):
        n, plus = ("n", ",") if near or a == 1 else ("", " +")
        return f"{{ uint32_t b = {r(a) if a else '0u'}; " + " ".join(
            f"{r(i)} = rt_r{n}32(b{plus} 0x{si + 4 * (i - d) & 0xFFFFFFFF:X}u);" if op == 46 else
            f"rt_w{n}32(b{plus} 0x{si + 4 * (i - d) & 0xFFFFFFFF:X}u, {r(i)});" for i in range(d, 32)) + " }"
    if op in (56, 57, 60, 61):
        return psq(w, False, near)
    if op == 4:
        return paired(w, near)
    if op in (59, 63):
        return floating(w)
    if op == 17:
        return "rt_syscall(c);"
    if op == 19:
        xo = bits(w, 21, 30)
        if xo == 150:
            return "/* isync */"
        if xo == 0:
            return f"c->cr[{d >> 2}] = c->cr[{a >> 2}];"
        if xo in CROPS:
            return (f"{{ int x = rt_crbit(c, {a}), y = rt_crbit(c, {bits(w, 16, 20)}); "
                    f"rt_setcrbit(c, {d}, {CROPS[xo]}); }}")
    return None


# ---- what an instruction reads and writes, for flow.py ----
# A set of registers is a number: a bit for each of r0-r31, f0-f31, the second halves p0-p31, cr0-cr7, CA and CTR.
F, P, CR, CA, CTR = 32, 64, 96, 1 << 104, 1 << 105
ALL_CR = 0xFF << CR
CONSTANT = 1 << 2 | 1 << 13   # the small data areas' bases: these stay in the context


def effects(w: int, small_data: bool = False) -> tuple[int, int, bool]:
    """(read, written, whether it is about XER's other bits or the FPSCR) of an instruction that doesn't branch."""
    op, d, a, b, k = w >> 26, *(bits(w, i, i + 4) for i in (6, 11, 16, 21))
    x10, x9, x5, dot = bits(w, 21, 30), bits(w, 22, 30), w >> 1 & 31, w & 1
    D, A, B, base = 1 << d, 1 << a, 1 << b, 1 << a if a and not small_data else 0
    fd, fa, fb, fk = (1 << F + n for n in (d, a, b, k))
    pd, pa, pb, pk = (1 << P + n for n in (d, a, b, k))
    cr0, cr1, field = 1 << CR, 1 << CR + 1, 1 << CR + (d >> 2)

    def access(kind, ea):
        update = A if kind[-1] == "u" else 0
        kind = kind[:-1] if update else kind
        if kind[:3] in ("lwz", "lbz", "lhz", "lha", "lwb", "lhb"):
            return ea, D | update, False
        if kind[:3] == "lfs":
            return ea, fd | pd | update, False
        if kind == "lfd":
            return ea, fd | update, False
        return ea | (fd if kind[:3] == "stf" else D), update, False

    if op in (14, 15):
        return base, D, False
    if op in MEM_D:
        return access(MEM_D[op], base)
    if 24 <= op <= 29:
        return D, A | (cr0 if op >= 28 else 0), False
    if op in (20, 21, 23):
        return D | (A if op == 20 else 0) | (B if op == 23 else 0), A | (cr0 if dot else 0), False
    if op in (10, 11):
        return A, field, False
    if op == 7:
        return A, D, False
    if op in (8, 12, 13):
        return A, D | CA | (cr0 if op == 13 else 0), False
    if op == 3:
        return A, 0, False
    if op in (46, 47):
        many = 0xFFFFFFFF >> d << d
        return (base, many, False) if op == 46 else (base | many, 0, False)
    if op in (56, 57, 60, 61) or op == 4 and bits(w, 25, 30) in (6, 7, 38, 39):
        if op == 4:
            xo = bits(w, 25, 30)
            one, store, ea, update = bits(w, 21, 21), xo in (7, 39), base | B, A if xo >= 38 else 0
        else:
            one, store, ea, update = bits(w, 16, 16), op >= 60, base, A if op & 1 else 0
        return (ea | fd | (0 if one else pd), update, False) if store else (ea, fd | pd | update, False)
    if op in (4, 59, 63) and dot:
        use, put, _ = effects(w & ~1)
        return use, put | cr1, True
    if op == 4:
        if x10 in PS10:
            use = {"merge00": fa | fb, "merge01": fa | pb, "merge10": pa | fb, "merge11": pa | pb}.get(PS10[x10], fb | pb)
            return use, fd | pd, False
        if x10 in (0, 32, 64, 96):
            return pa | pb if x10 >= 64 else fa | fb, field, False
        if x10 == 1014:
            return base | B, 0, False
        name = PS5[x5]
        return {"add": fa | pa | fb | pb, "sub": fa | pa | fb | pb, "div": fa | pa | fb | pb, "mul": fa | pa | fk | pk,
                "sum0": fa | pb | pk, "sum1": fa | pb | fk, "muls0": fa | pa | fk, "muls1": fa | pa | pk,
                "madds0": fa | pa | fb | pb | fk, "madds1": fa | pa | fb | pb | pk, "res": fb | pb,
                "rsqrte": fb | pb}.get(name, fa | pa | fb | pb | fk | pk), fd | pd, False
    if op in (59, 63):
        if x5 in A5:
            return {"mul": fa | fk, "add": fa | fb, "sub": fa | fb, "div": fa | fb}.get(A5[x5], fa | fb | fk), fd | (pd if op == 59 else 0), False
        if op == 59:
            return fb, fd | pd, False
        if x5 == 23:
            return fa | fb | fk, fd, False
        if x5 == 26:
            return fb, fd, False
        if x10 in (0, 32):
            return fa | fb, field, False
        return {12: (fb, fd | pd, False), 14: (fb, fd, True), 15: (fb, fd, False), 40: (fb, fd, False), 72: (fb, fd, False),
                136: (fb, fd, False), 264: (fb, fd, False), 64: (0, field, True), 583: (0, fd, True), 711: (fb, 0, True)}.get(x10, (0, 0, True))
    if op == 19:
        if x10 == 0:
            return 1 << CR + (a >> 2), field, False
        if x10 in CROPS:
            return 1 << CR + (a >> 2) | 1 << CR + (b >> 2) | field, field, False
        return 0, 0, False
    if op != 31:
        return 0, 0, False
    rc = cr0 if dot else 0
    if x10 in LOGIC:
        return D | (0 if x10 in (26, 954, 922) else B), A | rc | (CA if x10 == 792 else 0), False
    if x10 == 824:
        return D, A | rc | CA, False
    if x10 in MEM_X:
        return access(MEM_X[x10], base | B)
    if x10 in (0, 32):
        return A | B, field, False
    if x10 == 4:
        return A | B, 0, False
    if x10 == 1014:
        return base | B, 0, False
    if x10 == 20:
        return base | B, D, False
    if x10 == 150:
        return base | B | D, cr0, False
    if x10 == 19:
        return ALL_CR, D, False
    if x10 == 144:
        m = bits(w, 12, 19)
        return D, sum(1 << CR + i for i in range(8) if m & 0x80 >> i), False
    if x10 == 512:
        return CA, field | CA, True
    if x10 in (339, 467, 371):
        get, name = x10 != 467, SPR.get(b << 5 | a)
        r_ = {"xer": CA, "ctr": CTR}.get(name, 0)
        return (r_, D, name == "xer") if get else (D, r_, name == "xer")
    if x10 in (83, 595, 659):
        return 0, D, False
    if x10 == 146:
        return D, 0, False
    if x10 in (597, 725):
        n, many = b or 32, 0
        for i in range((n + 3) // 4):
            many |= 1 << (d + i & 31)
        return (base, many, False) if x10 == 597 else (base | many, 0, False)
    if x10 in (533, 661):   # as many as XER says
        return 0xFFFFFFFF, 0, True
    if x9 in ARITH and (x10 == x9 or x9 in OVERFLOW):
        one = x9 in (104, 202, 234, 200, 232)
        use = (0 if x9 == 136 and a == b and x10 == x9 else A | (0 if one else B)) | (CA if x9 in (138, 136, 202, 234, 200, 232) else 0)
        return use, D | rc | (CA if x9 in (10, 138, 8, 202, 234, 200, 232) or x9 == 136 and use & ~CA else 0), x10 != x9
    return 0, 0, False
