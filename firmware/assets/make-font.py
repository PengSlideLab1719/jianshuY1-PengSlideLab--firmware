"""Convert GNU Unifont's compressed HEX file to the Y1 bitmap font format."""

import gzip
import sys
from pathlib import Path


def convert(source, destination):
    # Every BMP code point has a fixed record of 16 rows plus its advance.
    # Wide glyphs use 16 bits per row. Narrow glyphs use the high eight bits.
    records = bytearray(65536 * 33)
    with gzip.open(source, "rt", encoding="ascii") as glyphs:
        for line in glyphs:
            code, bitmap = line.strip().split(":")
            codepoint = int(code, 16)
            if codepoint >= 65536 or len(bitmap) not in (32, 64):
                continue
            raw = bytes.fromhex(bitmap)
            start = codepoint * 33
            records[start] = 16 if len(raw) == 32 else 8
            if len(raw) == 16:
                raw = bytes(value for bits in raw for value in (bits, 0))
            records[start + 1:start + 33] = raw
    destination.write_bytes(records)


if __name__ == "__main__":
    convert(sys.argv[1], Path(__file__).with_name("unifont.bin"))
