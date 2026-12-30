#!/usr/bin/env python3
"""The achievements, from conquistas/lista.txt: conquistas.py <folder> <title ID> <title> <out folder>

Writes conquistas.h, the rules for runtime/achieve.c, and conquistas.bin, the database that the console reads names and
pictures from (as xsdk's elf2xex.py has it for a title's name alone, with what Xenia's spa_info.h knows of the rest).
The folder may also have pictures, "7.png" for number 7, and nomes.txt with names of one's own: "7|name|what to do for it".
Those are used in place of the drawings and names here.
"""
import math
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from icones import read_png  # noqa: E402

SIDE = 64
ENGLISH, PORTUGUESE = 1, 9
METADATA, IMAGE, STRINGS = 1, 2, 3
TITLE = 0x8000                               # the title's name among the strings, and its picture among the images
SHOWS_BEFORE = 8                             # what to do for it can be read before it is done
KINDS = {"story": "STORY", "quest": "QUEST", "stars": "STARS", "award": "AWARD", "crown": "CROWN", "pig": "PIG",
         "codex": "CODEX", "skills": "SKILLS", "list": "LIST"}
NAME_MAX, TEXT_MAX = 32, 100                 # what the console's own structures have room for
COLOURS = {"quest": (0x3D6B4F, 0x24402F), "urgent": (0xA63A2B, 0x5E1B14), "star": (0x2F5D8C, 0x18314C),
           "village": (0x8A6A3B, 0x4C3819), "mask": (0x6A4687, 0x372347), "pig": (0xB56A83, 0x6B3547),
           "book": (0x4B6470, 0x25343B), "award": (0x9A7A1F, 0x523F0C), "crown": (0x55606E, 0x2A3039)}
PAPER, INK, GOLD, SILVER = 0xF3E9D2, 0x2B241C, 0xF2C84B, 0xDCE3EA


def rgb(c: int) -> tuple[int, int, int]:
    return c >> 16, c >> 8 & 255, c & 255


# ---- the drawings: shapes one over the other, each a question of whether a point is in it, on a square from -1 to 1 ----
def circle(x: float, y: float, r: float):
    return lambda px, py: (px - x) ** 2 + (py - y) ** 2 <= r * r


def polygon(*points):
    def inside(px, py):
        odd = False
        for (x0, y0), (x1, y1) in zip(points, points[1:] + points[:1]):
            if (y0 > py) != (y1 > py) and px < (x1 - x0) * (py - y0) / (y1 - y0) + x0:
                odd = not odd
        return odd
    return inside


def box(x0: float, y0: float, x1: float, y1: float):
    return lambda px, py: x0 <= px <= x1 and y0 <= py <= y1


def star(x: float, y: float, r: float):
    return polygon(*((x + (r if i % 2 == 0 else r * .42) * math.sin(i * math.pi / 5), y - (r if i % 2 == 0 else r * .42) * math.cos(i * math.pi / 5)) for i in range(10)))


def shapes(kind: str, n: int) -> list:
    if kind == "star":
        if n == 1:
            return [(GOLD, star(0, .04, .62))]
        return [(GOLD, star(.5 * math.sin(2 * math.pi * i / n), .03 - .5 * math.cos(2 * math.pi * i / n), .56 - .055 * n)) for i in range(n)]
    if kind in ("quest", "urgent"):
        paper = [(PAPER, box(-.46, -.56, .46, .56)), (0xD6C39B, box(-.56, -.66, .56, -.5)), (0xD6C39B, box(-.56, .5, .56, .66))]
        if kind == "quest":
            return paper + [(INK, box(-.3, y, w, y + .07)) for y, w in ((-.32, .3), (-.12, .2), (.08, .3), (.28, .05))]
        return paper + [(0xB3261E, polygon((-.12, -.38), (.12, -.38), (.07, .14), (-.07, .14))), (0xB3261E, circle(0, .31, .1))]
    if kind == "crown":
        return [(SILVER, polygon((-.62, -.3), (-.3, .02), (0, -.5), (.3, .02), (.62, -.3), (.48, .3), (-.48, .3))), (SILVER, box(-.48, .36, .48, .5)),
                *((SILVER, circle(x, y, .1)) for x, y in ((-.62, -.36), (0, -.56), (.62, -.36))), (0x4F7FB5, circle(0, .1, .1))]
    if kind == "award":
        return [(0xB3261E, polygon((-.42, -.7), (-.12, -.7), (.16, -.05), (-.14, .05))), (0x8E1C15, polygon((.42, -.7), (.12, -.7), (-.16, -.05), (.14, .05))),
                (GOLD, circle(0, .22, .43)), (0xC79A24, circle(0, .22, .34)), (GOLD, star(0, .23, .27))]
    if kind == "village":
        return [(0xA0522D, polygon((-.7, -.02), (0, -.6), (.7, -.02))), (PAPER, box(-.48, -.02, .48, .52)), (0x5A3A1E, box(-.13, .12, .13, .52)),
                (0x5A3A1E, box(.24, .1, .38, .26)), (0x5A3A1E, box(-.38, .1, -.24, .26))]
    if kind == "mask":
        return [(0x3FA36B, polygon((-.2, -.42), (-.5, -.72), (-.08, -.5), (0, -.76), (.08, -.5), (.5, -.72), (.2, -.42))),
                (0xB98246, polygon((-.44, -.44), (.44, -.44), (.5, .1), (.22, .6), (-.22, .6), (-.5, .1))), (INK, circle(-.2, -.08, .12)), (INK, circle(.2, -.08, .12)),
                (GOLD, circle(-.2, -.08, .05)), (GOLD, circle(.2, -.08, .05)), (INK, box(-.22, .26, .22, .36)), (PAPER, box(-.1, .26, -.02, .36)), (PAPER, box(.06, .26, .14, .36))]
    if kind == "pig":
        return [(0xF2A9BC, polygon((-.5, -.2), (-.5, -.62), (-.12, -.42))), (0xF2A9BC, polygon((.5, -.2), (.5, -.62), (.12, -.42))), (0xF7BCCB, circle(0, .04, .54)),
                (0xE58AA3, circle(0, .16, .22)), (INK, circle(-.08, .16, .05)), (INK, circle(.08, .16, .05)), (INK, circle(-.24, -.12, .06)), (INK, circle(.24, -.12, .06))]
    if kind == "book":
        return [(0x7A3B2A, box(-.64, -.44, .64, .5)), (PAPER, box(-.56, -.5, -.03, .42)), (PAPER, box(.03, -.5, .56, .42)),
                *((INK, box(x, y, x + .34, y + .05)) for x in (-.47, .13) for y in (-.32, -.14, .04, .22))]
    raise ValueError(f"não conheço o desenho {kind}")


def draw(kind: str, n: int) -> bytes:
    """A png of SIDE x SIDE, sixteen points a pixel"""
    top, bottom = COLOURS[kind]
    parts, out, fine = shapes(kind, n), bytearray(), 4
    for y in range(SIDE):
        for x in range(SIDE):
            total = [0, 0, 0]
            for k in range(fine * fine):
                px, py = ((x + (k % fine + .5) / fine) / SIDE * 2 - 1, (y + (k // fine + .5) / fine) / SIDE * 2 - 1)
                edge = max(abs(px), abs(py)) > .93
                t = (py + 1) / 2
                colour = tuple(a * (1 - t) + b * t + (28 if edge else 0) for a, b in zip(rgb(top), rgb(bottom)))
                for c, inside in reversed(parts):
                    if inside(px, py):
                        colour = rgb(c)
                        break
                for i in range(3):
                    total[i] += colour[i]
            out += bytes(min(255, round(v / fine ** 2)) for v in total)
    return write_png(bytes(out))


def write_png(pixels: bytes) -> bytes:
    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    lines = b"".join(b"\0" + pixels[y * SIDE * 3:(y + 1) * SIDE * 3] for y in range(SIDE))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", SIDE, SIDE, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(lines, 9)) + chunk(b"IEND", b"")


def own_picture(path: Path) -> bytes | None:
    """Someone's picture, whatever its size: each pixel the mean of what it covers, over black"""
    try:
        w, h, px = read_png(path.read_bytes())
    except (ValueError, KeyError, IndexError, UnboundLocalError, struct.error, zlib.error, OSError) as e:
        print(f"  {path.name}: não deu para usar ({e})")
        return None
    out = bytearray()
    for y in range(SIDE):
        rows = range(y * h // SIDE, max(y * h // SIDE + 1, (y + 1) * h // SIDE))
        for x in range(SIDE):
            under = [px[r * w + c] for r in rows for c in range(x * w // SIDE, max(x * w // SIDE + 1, (x + 1) * w // SIDE))]
            out += bytes(round(sum(p[i] * p[3] for p in under) / 255 / len(under)) for i in range(3))
    return write_png(bytes(out))


# ---- the list ----
def read_list(folder: Path) -> list[dict]:
    rows = []
    for line in (folder / "lista.txt").read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        number, score, icon, rule, name, english, portuguese = line.split("|")
        kind, _, rest = rule.partition(" ")
        value, text = 0, ""
        if kind == "quest":
            value, _, text = rest.partition(" ")
            value = int(value)
        elif kind in ("story", "stars", "award"):
            value = int(rest)
        elif kind == "crown":
            text = rest
        elif kind == "list":
            value = ("small", "large").index(rest)
        rows.append({"id": int(number), "score": int(score), "icon": icon, "kind": KINDS[kind], "value": value, "text": text,
                     "name": name, ENGLISH: english, PORTUGUESE: portuguese})
    if [r["id"] for r in rows] != list(range(1, len(rows) + 1)) or len(rows) > 64:
        sys.exit("conquistas/lista.txt: os números têm de ser 1, 2, 3... até 64")
    names = folder / "nomes.txt"
    for line in names.read_text(encoding="utf-8-sig").splitlines() if names.exists() else ():
        fields = [f.strip() for f in line.split("|")]
        if len(fields) != 3 or not fields[0].isdigit() or not 1 <= int(fields[0]) <= len(rows):
            if line.strip() and not line.startswith("#"):
                print(f"  nomes.txt: não entendi \"{line.strip()}\"")
            continue
        r = rows[int(fields[0]) - 1]
        r["name"] = fields[1] or r["name"]
        if fields[2]:
            r[ENGLISH] = r[PORTUGUESE] = fields[2]
    for r in rows:
        r["name"] = r["name"][:NAME_MAX]
        for language in (ENGLISH, PORTUGUESE):
            r[language] = r[language][:TEXT_MAX]
    return rows


def header(rows: list[dict]) -> str:
    def quoted(s: str) -> str:
        return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'
    return "/* Written by tools/conquistas.py */\n" + "".join(f"RULE({r['kind']}, {r['value']}, {quoted(r['text'])}, {quoted(r['name'])})\n" for r in rows)


def database(rows: list[dict], title_id: int, title: str, pictures: dict[int, bytes]) -> bytes:
    # strings: the title, then three for each: its name, and what to do for it (after and before it is done)
    def strings(language: int) -> bytes:
        table = [(1 + 2 * i, r["name"]) for i, r in enumerate(rows)] + [(2 + 2 * i, r[language]) for i, r in enumerate(rows)] + [(TITLE, title)]
        body = b"".join(struct.pack(">HH", n, len(t.encode())) + t.encode() for n, t in sorted(table))
        return struct.pack(">4sIIH", b"XSTR", 1, 2 + len(body), len(table)) + body
    table = b"".join(struct.pack(">HHHHIHHIIIII", r["id"], 1 + 2 * i, 2 + 2 * i, 2 + 2 * i, r["id"], r["score"], 0, 1 | SHOWS_BEFORE, 0, 0, 0, 0)
                     for i, r in enumerate(rows))
    parts = [(METADATA, int.from_bytes(b"XACH", "big"), struct.pack(">4sIIH", b"XACH", 1, 2 + len(table), len(rows)) + table),
             (METADATA, int.from_bytes(b"XSTC", "big"), struct.pack(">4sIII", b"XSTC", 1, 4, ENGLISH)),
             (METADATA, int.from_bytes(b"XTHD", "big"), struct.pack(">4sIIIIHHHHIIII", b"XTHD", 1, 32, title_id, 1, 1, 0, 0, 0, 0, 0, 0, 0)),
             *((IMAGE, n, p) for n, p in sorted(pictures.items())),
             (STRINGS, ENGLISH, strings(ENGLISH)), (STRINGS, PORTUGUESE, strings(PORTUGUESE))]
    assert [p[:2] for p in parts] == sorted(p[:2] for p in parts)
    entries, content = b"", b""
    for section, number, body in parts:
        entries += struct.pack(">HQII", section, number, len(content), len(body))
        content += body
    free = struct.pack(">II", len(content), 0xFFFFFFFF - len(content))
    return struct.pack(">4sIIIII", b"XDBF", 0x10000, len(parts), len(parts), 1, 1) + entries + free + content


def main() -> None:
    folder, title_id, title, out = Path(sys.argv[1]), int(sys.argv[2], 16), sys.argv[3], Path(sys.argv[4])
    rows, pictures, drawn, own = read_list(folder), {}, {}, 0
    for r in rows:
        path = folder / f"{r['id']}.png"
        picture = own_picture(path) if path.exists() else None
        own += picture is not None
        if picture is None:
            key = r["icon"], r["value"] if r["icon"] == "star" else 0
            picture = drawn[key] = drawn.get(key) or draw(*key)
        pictures[r["id"]] = picture
    of_title = folder / "titulo.png"
    pictures[TITLE] = (own_picture(of_title) if of_title.exists() else None) or draw("crown", 0)
    out.mkdir(parents=True, exist_ok=True)
    for name, data in (("conquistas.h", header(rows).encode()), ("conquistas.bin", database(rows, title_id, title, pictures))):
        (out / name).write_bytes(data)
    print(f"Conquistas: {len(rows)}, {sum(r['score'] for r in rows)} G, {own} com imagem da pasta conquistas")


if __name__ == "__main__":
    main()
