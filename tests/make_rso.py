"""Makes an RSO module of an object file, and links it for an address: what the console maker's tool and the game do."""
from __future__ import annotations

import struct

NAME = b"D:\\test\\project\\module.plf\0"


def elf_sections(blob: bytes):
    shoff, = struct.unpack_from(">I", blob, 32)
    count, names = struct.unpack_from(">2H", blob, 48)
    heads = [struct.unpack_from(">10I", blob, shoff + 40 * i) for i in range(count)]
    return [(blob[(n := heads[names][4] + h[0]):blob.index(b"\0", n)].decode(), h, blob[h[4]:h[4] + h[5]] if h[1] != 8 else b"") for h in heads]


def build(obj: bytes, export: str) -> tuple[bytes, dict]:
    """The module's file, and what link() needs."""
    secs = elf_sections(obj)
    symtab = next(s for s in secs if s[1][1] == 2)
    strings = secs[symtab[1][6]][2]
    text = lambda t, at: t[at:t.index(b"\0", at)].decode()
    syms = [struct.unpack_from(">3I2BH", symtab[2], i) for i in range(0, len(symtab[2]), 16)]
    kept = [i for i, (_, h, _) in enumerate(secs) if h[2] & 2 and h[5]]   # sections that take memory
    number = {i: n + 1 for n, i in enumerate(kept)}
    body, table, bss = bytearray(0x58 + 8 * (len(kept) + 1)), [(0, 0)], 0
    for i in kept:
        _, h, data = secs[i]
        if h[1] == 8:
            table.append((0, h[5]))
            assert not bss, "one .bss"
            bss = h[5]
            continue
        body += bytes(-len(body) % 32)
        table.append((len(body), h[5]))
        body += data
    code = number[next(i for i in kept if secs[i][0] == ".text")]
    imports, internal, external = [], [], []
    for _, h, data in secs:
        if h[1] != 4 or h[7] not in number:
            continue
        for at in range(0, len(data), 12):
            off, info, add = struct.unpack_from(">3I", data, at)
            _, value, _, _, _, shndx = syms[info >> 8]
            where = table[number[h[7]]][0] + off
            if shndx:
                internal.append((where, number[shndx] << 8 | info & 0xFF, (value + add) & 0xFFFFFFFF))
            else:
                name = text(strings, syms[info >> 8][0])
                if name not in imports:
                    imports.append(name)
                external.append((where, imports.index(name) << 8 | info & 0xFF, add))
    value = next(s[1] for s in syms if text(strings, s[0]) == export)
    offs, at, texts = {}, {}, b""
    for n in imports:
        at[n] = len(texts)
        texts += n.encode() + b"\0"
    for key, data in (("int", b"".join(struct.pack(">3I", *x) for x in internal)),
                      ("ext", b"".join(struct.pack(">3I", *x) for x in sorted(external, key=lambda x: x[1] >> 8))),
                      ("exp", struct.pack(">4I", 0, value, code, 0)), ("names", export.encode() + b"\0"), ("name", NAME),
                      ("imp", b"".join(struct.pack(">3I", at[n], 0, 0) for n in imports)), ("inames", texts)):
        body += bytes(-len(body) % 4)
        offs[key] = (len(body), len(data))
        body += data
    struct.pack_into(">8I4B13I", body, 0, 0, 0, len(table), 0x58, *offs["name"], 1, bss, code, code, code, 0, value, value, value,
                     *offs["int"], *offs["ext"], *offs["exp"], offs["names"][0], *offs["imp"], offs["inames"][0])
    for n, s in enumerate(table):
        struct.pack_into(">2I", body, 0x58 + 8 * n, *s)
    return bytes(body), {"table": table, "internal": internal, "external": external, "imports": imports,
                         "run": table[code][0] + value}


def link(rso: bytes, how: dict, base: int, bss: int, addresses: dict[str, int], r13: int) -> bytes:
    """The file as it is in memory once loaded at base."""
    b = bytearray(rso)
    struct.pack_into(">I", b, 0x10, struct.unpack_from(">I", b, 0x10)[0] + base)
    at = [base + off if off else bss for off, _ in how["table"]]
    todo = [(w, i & 0xFF, at[i >> 8] + a) for w, i, a in how["internal"]]
    todo += [(w, i & 0xFF, addresses[how["imports"][i >> 8]] + a) for w, i, a in how["external"]]
    for where, kind, value in todo:
        value &= 0xFFFFFFFF
        if kind == 1:
            struct.pack_into(">I", b, where, value)
        elif kind in (4, 5, 6):
            struct.pack_into(">H", b, where, (value if kind == 4 else value >> 16 if kind == 5 else (value + 0x8000) >> 16) & 0xFFFF)
        elif kind == 10:
            w, = struct.unpack_from(">I", b, where)
            struct.pack_into(">I", b, where, w & 0xFC000003 | (value - base - where) & 0x03FFFFFC)
        elif kind == 109:
            where &= ~3
            w, = struct.unpack_from(">I", b, where)
            struct.pack_into(">I", b, where, w & 0xFFE00000 | 13 << 16 | (value - r13) & 0xFFFF)
        else:
            raise ValueError(f"relocation type {kind}")
    return bytes(b)
