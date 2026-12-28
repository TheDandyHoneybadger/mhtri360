"""Random programs for the recompiler's test: functions that call each other, directly and by address, with whole
numbers and floats, loops, many arguments and results of 64 bits. Every one ends, and nothing in them is undefined."""
from __future__ import annotations

import random

HEAD = """typedef unsigned u32; typedef int s32; typedef unsigned char u8; typedef unsigned long long u64;
#define NO __attribute__((noinline))
u32 results[64]; static u32 mem[256]; static float fm[64]; static double dm[16]; static u32 fuel = 30000;
static u32 bits(float f) { union { float f; u32 u; } v; v.f = f; return v.u; }
static float lim(float f) { return f > -4096.f && f < 4096.f ? (float)(s32)(f * 16.f) * .0625f : 1.25f; }
"""


def make(seed: int, count: int = 36) -> str:
    r = random.Random(seed)
    kinds = {"i": "u32", "f": "float", "l": "u64", "v": "void"}
    sig = [(r.choice("iiifflv"), [r.choice("iiiffl") for _ in range(r.randrange(0, 11))]) for _ in range(count)]
    same = (("i", ["i", "i", "f"]), ("f", ["f", "i", "f", "i"]))           # those called by address
    for i in range(8):
        sig[i * 4] = same[i & 1]
    out = [HEAD] + [f"static NO {kinds[t]} f{i}({', '.join(kinds[a] for a in args) or 'void'});" for i, (t, args) in enumerate(sig)]
    for k, (t, args) in enumerate(same):
        out.append(f"static {kinds[t]} (*const t{k}[])({', '.join(kinds[a] for a in args)}) = {{{', '.join(f'f{i * 4}' for i in range(8) if i & 1 == k)}}};")
        out.append(f"static {kinds[t]} (*volatile p{k})({', '.join(kinds[a] for a in args)}) = f{k * 4 + 8};")
    # functions that only hand on what another takes and returns
    for i, (t, args) in [(f"f{i}", s) for i, s in enumerate(sig)] + [(f"p{k}", s) for k, s in enumerate(same)]:
        out.append(f"static NO {kinds[t]} by_{i}({', '.join(f'{kinds[a]} a{k}' for k, a in enumerate(args)) or 'void'}) "
                   f"{{ {'return ' if t != 'v' else ''}{i}({', '.join(f'a{k}' for k in range(len(args)))}); }}")

    for n, (t, args) in enumerate(sig):
        have = {"i": [f"a{i}" for i, a in enumerate(args) if a == "i"], "f": [f"a{i}" for i, a in enumerate(args) if a == "f"],
                "l": [f"a{i}" for i, a in enumerate(args) if a == "l"]}

        def expr(kind: str, depth: int) -> str:
            x = r.random()
            if depth <= 0 or x < .25:
                if have[kind] and r.random() < .8:
                    return r.choice(have[kind])
                return {"i": f"{r.getrandbits(r.choice((3, 8, 16, 32)))}u", "f": f"{r.randrange(-800, 800) / 16!r}f", "l": f"{r.getrandbits(50)}ull"}[kind]
            e = lambda q: expr(q, depth - 1)
            if x < .42:
                go = r.randrange(count)
                if r.random() < .3:
                    k = 0 if kind == "i" else 1 if kind == "f" else -1
                    if k >= 0 and r.random() < .4:
                        return f"by_p{k}({', '.join(e(a) for a in same[k][1])})"
                    if k >= 0:
                        return f"t{k}[{e('i')} & 3]({', '.join(e(a) for a in same[k][1])})"
                if sig[go][0] == kind:
                    return f"{'by_' if r.random() < .25 else ''}f{go}({', '.join(e(a) for a in sig[go][1])})"
            if kind == "i":
                return r.choice([lambda: f"({e('i')} {r.choice('+-*^|&')} {e('i')})", lambda: f"({e('i')} >> ({e('i')} & 31))",
                                 lambda: f"(u32)((s32){e('i')} >> {r.randrange(32)})", lambda: f"(u32)((s32){e('i')} < (s32){e('i')})",
                                 lambda: f"({e('i')} / ({e('i')} | 1))", lambda: f"mem[{e('i')} & 255]", lambda: f"bits({e('f')})",
                                 lambda: f"(u32)({e('l')} >> {r.randrange(40)})", lambda: f"({e('f')} < {e('f')} ? {e('i')} : {e('i')})",
                                 lambda: f"(u32)(s32)({e('f')} * 2.f)", lambda: f"((u8 *)mem)[{e('i')} & 1023]"])()
            if kind == "f":
                return r.choice([lambda: f"lim({e('f')} {r.choice('+-*')} {e('f')})", lambda: f"fm[{e('i')} & 63]", lambda: f"(- {e('f')})",
                                 lambda: f"(float)(s32)({e('i')} & 4095)", lambda: f"({e('i')} > {e('i')} ? {e('f')} : {e('f')})",
                                 lambda: f"lim((float)((double){e('f')} * dm[{e('i')} & 15]))"])()
            return r.choice([lambda: f"({e('l')} {r.choice('+-*^|&')} {e('l')})", lambda: f"((u64){e('i')} << {r.randrange(33)})", lambda: f"({e('l')} >> {r.randrange(64)})"])()

        body, loops = [], 0

        def block(depth: int, pad: str) -> None:
            nonlocal loops
            for _ in range(r.randrange(2, 5)):
                x, kind = r.random(), r.choice("iiffl")
                if x < .3 and len(have[kind]) < 9:
                    name = f"v{len(body)}"
                    body.append(f"{pad}{kinds[kind]} {name} = {expr(kind, 2)};")
                    if pad == "    ":
                        have[kind].append(name)
                    else:
                        body.append(f"{pad}(void){name};")
                elif x < .5 and any(not v.startswith("n") for v in have[kind]):
                    body.append(f"{pad}{r.choice([v for v in have[kind] if not v.startswith('n')])} = {expr(kind, 2)};")
                elif x < .62:
                    body.append(f"{pad}mem[{expr('i', 1)} & 255] = {expr('i', 2)};")
                elif x < .7:
                    body.append(f"{pad}fm[{expr('i', 1)} & 63] = lim({expr('f', 2)});")
                elif x < .74:
                    body.append(f"{pad}dm[{expr('i', 1)} & 15] = (double){expr('f', 1)};")
                elif x < .87 and depth:
                    body.append(f"{pad}if ({expr('i', 1)} & {r.choice((1, 3, 16))}) {{")
                    block(depth - 1, pad + "    ")
                    body.append(pad + "}")
                elif depth and loops < 2:
                    loops += 1
                    name = f"n{len(body)}"
                    body.append(f"{pad}for (u32 {name} = 0; {name} < {r.randrange(2, 7)}; {name}++) {{")
                    have["i"].append(name)
                    block(depth - 1, pad + "    ")
                    have["i"].remove(name)
                    body.append(pad + "}")
                else:
                    go = r.randrange(count)
                    body.append(f"{pad}{'(void)' if sig[go][0] != 'v' else ''}f{go}({', '.join(expr(a, 1) for a in sig[go][1])});")

        stop = {"i": f"return {n}u", "f": f"return {n}.5f", "l": f"return {n}ull", "v": "return"}[t]
        body.append(f"    if (!fuel) {stop}; fuel--;")
        block(2, "    ")
        if t != "v":
            body.append(f"    return {'lim(' if t == 'f' else ''}{expr(t, 2)}{')' if t == 'f' else ''};")
        out += [f"static NO {kinds[t]} f{n}({', '.join(f'{kinds[a]} a{i}' for i, a in enumerate(args)) or 'void'})", "{", *body, "}"]
    out += ["void guest_main(void)", "{", "    for (u32 i = 0; i < 256; i++) mem[i] = i * 2654435761u;",
            "    for (u32 i = 0; i < 64; i++) fm[i] = (float)(s32)(i * 7) * .25f - 30.f;", "    for (u32 i = 0; i < 16; i++) dm[i] = (double)i * .5 - 2.;"]
    for i in range(48):
        t, args = sig[i % count]
        call = f"f{i % count}({', '.join({'i': f'{i * 77 + k}u', 'f': f'{i + k}.25f', 'l': f'{i * 991 + k}ull'}[a] for k, a in enumerate(args))})"
        out.append("    fuel = 3000; " + {"i": f"results[{i}] = {call};", "f": f"results[{i}] = bits({call});",
                                          "l": f"{{ u64 v = {call}; results[{i}] = (u32)v ^ (u32)(v >> 32); }}", "v": f"{call};"}[t])
    out += ["    for (u32 i = 0; i < 256; i++) results[48 + (i & 7)] = results[48 + (i & 7)] * 31 + mem[i];",
            "    for (u32 i = 0; i < 64; i++) results[56 + (i & 7)] = results[56 + (i & 7)] * 31 + bits(fm[i]);", "}"]
    return "\n".join(out) + "\n"
