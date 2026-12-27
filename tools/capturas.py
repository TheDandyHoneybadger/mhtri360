"""Turns the PC test's .bmp pictures (runtime/gpu_gl.c) into .png files. Usage: capturas.py <folder>"""
import struct
import sys
import zlib
from pathlib import Path


def chunk(kind: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


for bmp in [*Path(sys.argv[1]).glob("quadro_*.bmp"), *Path(sys.argv[1]).glob("folha_*.bmp")]:
    d = bmp.read_bytes()
    w, h = struct.unpack_from("<II", d, 18)
    if w % 4 == 0 and len(d) == 54 + w * h * 3:  # else the test ended while it was being written
        rows = []
        for y in range(h - 1, -1, -1):  # bottom up, blue first
            row = bytearray(d[54 + y * w * 3:54 + (y + 1) * w * 3])
            row[0::3], row[2::3] = row[2::3], row[0::3]
            rows.append(b"\0" + row)
        bmp.with_suffix(".png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                                            + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b""))
    bmp.unlink()
