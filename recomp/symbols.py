"""Function symbols from a decomp-toolkit symbols.txt (`name = .text:0xADDR; // type:function size:0xN`)."""
from __future__ import annotations

import re
from dataclasses import dataclass

LINE = re.compile(r"^(\S+)\s*=\s*\S+:0x([0-9A-Fa-f]+);\s*//(.*)$")
SIZE = re.compile(r"\bsize:0x([0-9A-Fa-f]+)")


@dataclass(frozen=True)
class Function:
    name: str
    addr: int
    size: int

    @property
    def end(self) -> int:
        return self.addr + self.size


def labels(text: str) -> set[int]:
    """Named places inside functions, such as the register save helpers: modules call them too."""
    return {int(m[2], 16) for m in map(LINE.match, text.splitlines()) if m and "type:label" in m[3] and "scope:global" in m[3]}


def parse(text: str) -> list[Function]:
    """Functions by address. Several names at one address keep the first; a function without a size is an error."""
    found: dict[int, Function] = {}
    for line in text.splitlines():
        m = LINE.match(line.strip())
        if not m or "type:function" not in m[3]:
            continue
        size = SIZE.search(m[3])
        if not size:
            raise ValueError(f"function without a size: {m[1]}")
        f = Function(m[1], int(m[2], 16), int(size[1], 16))
        if f.size and f.addr not in found:
            found[f.addr] = f
    return [found[a] for a in sorted(found)]
