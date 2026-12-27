"""Nintendo DOL executables: reading, and writing (the tests build their own)."""
from __future__ import annotations

import struct
from dataclasses import dataclass

HEADER = 0x100
TEXT_SLOTS, DATA_SLOTS = 7, 11


@dataclass
class Section:
    addr: int
    data: bytes
    text: bool

    @property
    def end(self) -> int:
        return self.addr + len(self.data)


@dataclass
class Dol:
    sections: list[Section]
    bss_addr: int
    bss_size: int
    entry: int

    def text(self) -> list[Section]:
        return [s for s in self.sections if s.text]

    def word(self, addr: int) -> int | None:
        for s in self.sections:
            if s.addr <= addr and addr + 4 <= s.end:
                return struct.unpack_from(">I", s.data, addr - s.addr)[0]
        return None


def read(blob: bytes) -> Dol:
    if len(blob) < HEADER:
        raise ValueError("not a DOL: shorter than its header")
    n = TEXT_SLOTS + DATA_SLOTS
    w = struct.unpack_from(f">{3 * n + 3}I", blob)
    sections = []
    for i in range(n):
        off, addr, size = w[i], w[n + i], w[2 * n + i]
        if not size:
            continue
        if off < HEADER or off + size > len(blob):
            raise ValueError(f"DOL section {i} lies outside the file")
        sections.append(Section(addr, blob[off:off + size], i < TEXT_SLOTS))
    return Dol(sections, *w[3 * n:3 * n + 3])


def write(dol: Dol) -> bytes:
    n = TEXT_SLOTS + DATA_SLOTS
    offs, addrs, sizes, body = [0] * n, [0] * n, [0] * n, b""
    slot = {True: 0, False: TEXT_SLOTS}
    for s in dol.sections:
        i = slot[s.text]
        slot[s.text] += 1
        if i >= (TEXT_SLOTS if s.text else n):
            raise ValueError("too many sections")
        data = s.data + bytes(-len(s.data) % 32)
        offs[i], addrs[i], sizes[i] = HEADER + len(body), s.addr, len(data)
        body += data
    head = struct.pack(f">{3 * n + 3}I", *offs, *addrs, *sizes, dol.bss_addr, dol.bss_size, dol.entry)
    return head.ljust(HEADER, b"\0") + body
