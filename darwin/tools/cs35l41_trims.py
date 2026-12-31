#!/usr/bin/env python3
"""Where each field of a CS35L41 amplifier's fuses goes, as the file the speakers' driver reads (board/speaker_cs35l41.h).

  darwin/tools/cs35l41_trims.py OUT [HEADER]        HEADER: drivers/board/cs35l41_otp.h

The two tables are Linux's (cs35l41-tables.c, Cirrus Logic), GPL-2.0-only. They are made into a file on the computer that makes
the images and never compiled into the kernel, whose licence is another one: fw/cs35l41/trims.bin of the small image, beside the
phone's own files there. "CS41TRM1", how many fields the first and the second table have (16 bits each), then for each field its
register (32 bits), its lowest bit, its size, two zeros; little-endian. root26-darwin.sh runs this.
"""
import re
import struct
import sys
from pathlib import Path


def tables(text):
    found = []
    for name in ('cs35l41_trims_1', 'cs35l41_trims_2'):
        body = re.search(name + r'\[\]\s*=\s*\{(.*?)\n\};', text, re.S)
        if not body:
            sys.exit(f'cs35l41_trims.py: no table {name}')
        fields = [(int(r, 16), int(s), int(n)) for r, s, n in
                  re.findall(r'^\s*\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\}', body.group(1), re.M)]
        if len(fields) != body.group(1).count('{') or not fields:
            sys.exit(f'cs35l41_trims.py: {name} has lines this does not read')
        found.append(fields)
    return found


def pack(found):
    return b'CS41TRM1' + struct.pack('<HH', *(len(f) for f in found)) + b''.join(
        struct.pack('<IBBH', *field, 0) for fields in found for field in fields)


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    header = Path(sys.argv[2]) if len(sys.argv) == 3 else Path(__file__).resolve().parents[2] / 'drivers/board/cs35l41_otp.h'
    Path(sys.argv[1]).write_bytes(pack(tables(header.read_text())))
