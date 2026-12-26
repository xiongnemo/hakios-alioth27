#!/usr/bin/env python3
"""Check one ArcCheck capture, keeping the device, GPU readback and presentation request distinct."""

import argparse
from pathlib import Path
import re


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


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--mode', choices=('offscreen', 'clear', 'ui', 'resume'), default='offscreen')
    args = parser.parse_args()
    try:
        verify(args.log.read_text(errors='replace').splitlines(), args.mode)
    except ValueError as error:
        parser.exit(1, f'ArcCheck FAIL {error}\n')
    print(f'ArcCheck PASS {args.mode} markers')
