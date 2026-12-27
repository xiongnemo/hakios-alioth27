#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Require every ArcReflect checkpoint from one process in a loader log."""
import argparse
from pathlib import Path
import re


STAGES = (
    'device Adreno 650 Arcturus',
    'library',
    'render vs=2 fs=3 node=1 positions=18 material=2 texture=0 sampler=0',
    'members size=32 align=16 shift=0 tint=16',
    'options argument-full-argument none null empty-fragment',
    'render-readback pixels=256 bgra=ffff00ff',
    'compute function descriptor none buffer=0 threadgroup=0',
    'compute-readback words=16 first=24 last=9',
    'done',
)
EXPECTED = ['PASS ' + s for s in STAGES]


def verify(lines):
    pid = None
    seen = set()
    last = -1
    started = False
    for line in lines:
        if line.startswith('== XNULOADER run'):
            if started or pid:
                raise ValueError('multiple boots')
            started = True
        if line.startswith(('--- kept lines ', '--- end of kept lines ', '--- kernel message buffer ', '== END OF LOG ==')):
            last = -1
        if 'ArcReflect[' not in line:
            continue
        # Both records name a client without being emitted by its test.
        if re.fullmatch(r'(?:\[\s*\d+\.\d+\]: )?MiniIOSurface: opened by ArcReflect\[\d+\], type \d+$', line):
            continue
        if re.fullmatch(r'\[\s*\d+\.\d+\]: ArcReflect\[\d+\] triggered unnest of range '
                        r'0x[0-9a-f]+->0x[0-9a-f]+ of DYLD shared region in VM map 0x[0-9a-f]+\.'
                        r'(?: While not abnormal for debuggers, this increases system memory footprint '
                        r'almost permanently \(until the shared region is re-slid\)\.)?', line.rstrip()):
            continue
        marker = re.search(r'ArcReflect\[([1-9]\d*)\] (.+)', line)
        if not marker:
            raise ValueError('truncated marker')
        if pid and marker[1] != pid:
            raise ValueError('multiple processes')
        pid = marker[1]
        msg = marker[2].strip()
        if msg not in EXPECTED:
            raise ValueError(msg)
        index = EXPECTED.index(msg)
        if index <= last:
            raise ValueError('duplicate or misplaced ' + msg)
        last = index
        seen.add(msg)
    for msg in EXPECTED:
        if msg not in seen:
            raise ValueError('missing ' + msg)


def self_test():
    good = ['ArcReflect[42] ' + m for m in EXPECTED]
    replay = ['--- kept lines replay ---']
    notice = '[  23.456789]: ArcReflect[42] triggered unnest of range 0x1000->0x2000 of DYLD shared region in VM map 0xa.'
    opened = 'MiniIOSurface: opened by ArcReflect[42], type 0'
    verify(good)
    verify(good[:4] + [notice, opened] + good[4:] + replay + good)
    verify(good[5:] + replay + good[:7])
    verify(['== XNULOADER run 1 ==', 'ArcturusEngine[ArcReflect 42]: msaa: maximum 4 samples per pixel'] + good)
    rejected = [good[:i] + good[i + 1:] for i in range(len(good))]
    rejected.extend((good + good[-1:], good + ['ArcReflect[42] FAIL timeout 100s'],
                     good[:-2] + good[:-3:-1], good + replay + ['ArcReflect[42] FAIL bad reflection'],
                     good + ['== XNULOADER run 2 =='], good + ['ArcReflect[42]'],
                     good[:-1] + ['ArcReflect[43] PASS done']))
    rejected.extend((good + [notice + ' ArcReflect[42] FAIL'], good + [opened + ' ArcReflect[42] FAIL']))
    for old, new in [('node=1', 'node=0'), ('tint=16', 'tint=8'), ('pixels=256', 'pixels=255'),
                     ('ffff00ff', 'ffffffff'), ('ffff00ff', 'ff000000'), ('words=16', 'words=15'),
                     ('threadgroup=0', 'threadgroup=1'), ('last=9', 'last=10')]:
        rejected.append([s.replace(old, new) for s in good])
    for bad in rejected:
        try:
            verify(bad)
        except ValueError:
            continue
        raise AssertionError('accepted invalid evidence')
    print(f'ArcReflect verifier PASS (4 valid, {len(rejected)} invalid)')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', nargs='?', type=Path)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
    if args.log:
        try:
            verify(args.log.read_text(errors='replace').splitlines())
        except ValueError as error:
            parser.error(str(error))
        print('ArcReflect PASS')
    elif not args.self_test:
        parser.error('provide a loader log or --self-test')
