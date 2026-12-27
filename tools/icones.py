#!/usr/bin/env python3
"""Pictures of the pad's buttons, from folders of .png files into C for gx_icon.c: icones.py <folder>... <out.h>

The first folder that has a button gives it. A file is known by the end of its name: "360 A.png", "360_LB.png", "ButtonIcon-Xbox360-Start.png" or just "x.png".
"""
import re
import struct
import sys
import zlib
from pathlib import Path

ICONS = ("A", "B", "X", "Y", "START", "BACK", "LB", "RB", "LT", "RT", "DPAD", "CLICK")
SIDE = 64


def read_png(b: bytes) -> tuple[int, int, list[tuple[int, int, int, int]]]:
    if b[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("não é um PNG")
    at, data, palette, clear = 8, b"", b"", None
    while at + 8 <= len(b):
        n, kind = struct.unpack_from(">I4s", b, at)
        body = b[at + 8:at + 8 + n]
        if kind == b"IHDR":
            w, h, depth, color, _, _, interlaced = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            clear = body
        elif kind == b"IDAT":
            data += body
        at += 12 + n
    if interlaced or not 0 < w <= 4096 or not 0 < h <= 4096 or (depth != 8 and not (depth < 8 and color in (0, 3))):
        raise ValueError("PNG entrelaçado, grande demais ou de 16 bits: salve como PNG comum de 8 bits")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color]
    row, step = (w * channels * depth + 7) // 8, max(1, channels * depth // 8)
    raw, old, pixels = zlib.decompress(data), bytearray(row), []
    for y in range(h):
        how, line = raw[y * (row + 1)], bytearray(raw[y * (row + 1) + 1:(y + 1) * (row + 1)])
        for i in range(row):
            a, up, c = line[i - step] if i >= step else 0, old[i], old[i - step] if i >= step else 0
            if how == 4:
                p = a + up - c
                near = min((abs(p - a), 0, a), (abs(p - up), 1, up), (abs(p - c), 2, c))[2]
            else:
                near = (0, a, up, (a + up) // 2)[how]
            line[i] = (line[i] + near) & 255
        old = line
        for x in range(w):
            if depth < 8:
                v = (line[x * depth // 8] >> (8 - depth - x * depth % 8) & ((1 << depth) - 1),)
            else:
                v = tuple(line[x * channels:(x + 1) * channels])
            if color == 3:
                pixels.append((*palette[3 * v[0]:3 * v[0] + 3], clear[v[0]] if clear and v[0] < len(clear) else 255))
            elif color in (0, 4):
                g = v[0] * 255 // ((1 << depth) - 1)
                gone = color == 0 and clear and struct.unpack(">H", clear)[0] == v[0]
                pixels.append((g, g, g, v[1] if color == 4 else 0 if gone else 255))
            else:
                gone = color == 2 and clear and struct.unpack(">3H", clear) == v
                pixels.append((*v[:3], v[3] if color == 6 else 0 if gone else 255))
    return w, h, pixels


def fit(w: int, h: int, px: list, cols: int, rows: int, wide: float, high: float) -> bytes:
    """What isn't clear, in the middle of cols x rows and at most wide x high, each texel the mean of what it covers."""
    seen = [i for i, p in enumerate(px) if p[3] > 8]
    if not seen:
        raise ValueError("a imagem está vazia")
    x0, x1 = min(i % w for i in seen), max(i % w for i in seen) + 1
    y0, y1 = seen[0] // w, seen[-1] // w + 1
    scale = max((x1 - x0) / wide, (y1 - y0) / high)
    left, top = (x0 + x1 - cols * scale) / 2, (y0 + y1 - rows * scale) / 2

    def spans(start: float, n: int, limit: int) -> list:
        out = []
        for i in range(n):
            a, b = start + i * scale, start + (i + 1) * scale
            out.append([(k, min(b, k + 1) - max(a, k)) for k in range(max(0, int(a)), min(limit, int(b) + 1)) if min(b, k + 1) > max(a, k)])
        return out
    across, out = spans(left, cols, w), bytearray()
    for down in spans(top, rows, h):
        for over in across:
            s = [0.0] * 4
            for y, p in down:
                for x, q in over:
                    r, g, b, a = px[y * w + x]
                    k = p * q * a
                    s[0] += r * k
                    s[1] += g * k
                    s[2] += b * k
                    s[3] += k
            out += bytes(min(255, round(c / s[3])) for c in s[:3]) if s[3] else bytes(3)
            out.append(min(255, round(s[3] / (scale * scale))))
    return bytes(out)


def main() -> None:
    target = Path(sys.argv[-1])
    found: dict[str, bytes] = {}
    for f in (f for folder in sys.argv[1:-1] for f in sorted(Path(folder).glob("*"))):
        if f.suffix.lower() != ".png":
            continue
        name = re.split(r"[ _-]", f.stem.upper())[-1]
        if name in found and f.parent != Path(sys.argv[1]):
            continue
        if name not in ICONS or name in found:
            print(f"  {f.name}: não usado")
            continue
        try:
            shoulder = name in ("LB", "RB")
            found[name] = fit(*read_png(f.read_bytes()), SIDE, 48 if shoulder else SIDE, 60 if shoulder else 52, 40 if shoulder else 52)
        except (ValueError, KeyError, IndexError, UnboundLocalError, struct.error, zlib.error) as e:
            print(f"  {f.name}: não deu para usar ({e})")
            continue
        print(f"  {f.name}: botão {name}")
    text = "/* Written by tools/icones.py */\n"
    for name, data in found.items():
        text += f"static const uint8_t own_{name}[] = {{{','.join(map(str, data))}}};\n"
    text += "static const uint8_t *const own[ICON_COUNT] = {[0] = 0" + "".join(f", [ICON_{n}] = own_{n}" for n in found) + "};\n"
    if not target.exists() or target.read_text() != text:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text)


if __name__ == "__main__":
    main()
