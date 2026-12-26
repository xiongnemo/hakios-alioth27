#!/usr/bin/env python3
"""Check one ArcCheck capture, keeping the device, GPU readback and presentation request distinct."""

import argparse
from pathlib import Path
import re
import struct
import zlib


def expected(mode):
    ui = mode in ('ui', 'resume')
    for cycle in range(1, 3 if mode == 'resume' else 2):
        if cycle > 1:
            yield 'BACKGROUND cycle=1'
        name = f'ui cycle={cycle}' if ui else 'offscreen'
        yield f'BEGIN {name}' + ('' if ui else f' compute={int(mode != "clear")}')
        yield 'PASS device name=Adreno 650 (Arcturus'
        for index, pixel in enumerate(('ffffff00', 'ff00ffff')):
            yield 'PASS clear-blit completed'
            yield f'PASS pixels pass={index} count=2079 bgra={pixel}'
        yield 'PASS present-request completed' if ui else 'SKIP present headless'
        if mode == 'clear':
            yield 'SKIP compute disabled'
        else:
            yield 'PASS dispatch completed'
            yield 'PASS compute groups=64 count=1024'
        yield f'END {name} PASS'


def verify(lines, mode):
    required = iter(expected(mode))
    want = next(required)
    pid = None
    for line in lines:
        m = re.search(r'ArcCheck\[(\d+)\] ((?:BEGIN|END|PASS|FAIL|SKIP|BACKGROUND) .+)', line)
        if not m:
            continue
        current, marker = m.groups()
        if pid is None:
            pid = current
        elif current != pid:
            raise ValueError('multiple processes in one capture')
        if marker.startswith('FAIL ') or marker.endswith(' FAIL'):
            raise ValueError(marker)
        if not want:
            continue
        if marker == want or (want.startswith('PASS device ') and marker.startswith(want)):
            want = next(required, None)
        elif marker.startswith('BEGIN compute '):
            continue
        else:
            raise ValueError(f'expected {want!r}, saw {marker!r}')
    if want:
        raise ValueError(f'missing {want!r}')


def field(path):
    """Read k27.py's single-IDAT, filter-0 RGB screenshots. Sample away from the status panel."""
    png = path.read_bytes()
    if len(png) < 57 or png[:8] != b'\x89PNG\r\n\x1a\n' or png[37:41] != b'IDAT':
        raise ValueError(f'{path.name} is not a k27 screenshot')
    w, h, depth, kind, _, _, interlace = struct.unpack_from('>IIBBBBB', png, 16)
    if (depth, kind, interlace) != (8, 2, 0) or not 0 < w*h <= 4096*4096:
        raise ValueError('unexpected screenshot format')
    n, = struct.unpack_from('>I', png, 33)
    if len(png) != 57+n or zlib.crc32(png[37:41+n]) != struct.unpack_from('>I', png, 41+n)[0]:
        raise ValueError('damaged screenshot data')
    stride = 1+3*w
    decoder = zlib.decompressobj()
    rows = decoder.decompress(png[41:41+n], h*stride+1)
    if not decoder.eof or len(rows) != h*stride or any(rows[::stride]):
        raise ValueError('unexpected or incomplete screenshot scanlines')
    green = blue = 0
    for y in (20, 35, 65, 80):
        for x in (20, 35, 65, 80):
            pos = (h*y//100)*stride + 1 + (w*x//100)*3
            r, g, b = rows[pos:pos+3]
            green += r < 65 and g >= 165 and g > b + 28 and b > 65
            blue += r < 65 and b >= 190 and b > g + 50 and g > 50
    return 'green' if green >= 14 else 'blue' if blue >= 14 else None


def verify_shots(log):
    if not log.name.endswith('-run.log'):
        raise ValueError('use the final k27 *-run.log for --shots')
    prefix = log.name[:-len('-run.log')]
    want = 'green'
    for png in sorted(log.parent.glob(prefix+'-shot-*.png')):
        if field(png) == want:
            print(f'ArcCheck {want} field in {png.name}')
            if want == 'blue':
                return
            want = 'blue'
    raise ValueError(f'missing {want} field in the screenshot sequence')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--mode', choices=('offscreen', 'clear', 'ui', 'resume'), default='offscreen')
    parser.add_argument('--shots', action='store_true', help='check green then blue in the same k27 run')
    args = parser.parse_args()
    if args.shots and args.mode != 'resume':
        parser.error('--shots needs --mode resume')
    try:
        verify(args.log.read_text(errors='replace').splitlines(), args.mode)
        if args.shots:
            verify_shots(args.log)
    except (OSError, ValueError, zlib.error) as error:
        parser.exit(1, f'ArcCheck FAIL {error}\n')
    print(f'ArcCheck PASS {args.mode} markers')
