#!/usr/bin/env python3
"""xsdk's elf2xex.py, with the title's database from the program itself: xex.py <xsdk> <conquistas.bin> <its arguments>

elf2xex.py writes a database with only the title's name, in the space after the image's headers. The one with the
achievements is too large for that, so it is part of the program's data (runtime/achieve.c) and is only pointed at here.
"""
import struct
import sys
from pathlib import Path


def main() -> None:
    sys.path.insert(0, str(Path(sys.argv[1]) / "tools"))
    import elf2xex
    database = Path(sys.argv[2]).read_bytes()

    def point_at(image, headers_end, title_id, name):
        at = bytes(image).find(database)
        if at < 0:
            sys.exit("xex.py: the achievements aren't in the program")
        return struct.pack(">I8sII", 4 + 16, f"{title_id:08X}".encode(), elf2xex.IMAGE_BASE + at, len(database))
    elf2xex.add_title_name = point_at
    sys.argv = [str(Path(sys.argv[1]) / "tools/elf2xex.py"), *sys.argv[3:]]
    elf2xex.main()


if __name__ == "__main__":
    main()
