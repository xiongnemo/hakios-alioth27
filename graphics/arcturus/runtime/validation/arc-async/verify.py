#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify a single ArcAsync loader log, including any replay of a kept section."""
import argparse
from pathlib import Path
import re

STAGES = ('library', 'compute-desc', 'compute-fn', 'render', 'reject')
DEVICE = 'PASS device Adreno 650 Arcturus'
SNAPSHOTS = ('PASS snapshot compute-desc words=16 add=7', 'PASS snapshot render pixels=1024 bgra=ffff0000')
DONE = 'PASS done calls=1,1,1,1,1'
EXPECTED = [DEVICE] + [f'{kind} {stage}' for stage in STAGES for kind in ('BEGIN', 'return', 'callback')]
EXPECTED.extend((*SNAPSHOTS, DONE))


def marker(msg):
    if msg in (DEVICE, DONE, *SNAPSHOTS) or msg.startswith('BEGIN '):
        return msg
    ret = re.fullmatch(r'PASS return (\S+) ms=(\d+\.\d+)', msg)
    if ret and float(ret[2]) <= 2000:
        return 'return ' + ret[1]
    cb = re.fullmatch(r'PASS callback (\S+) count=1 main=0 result=([01]) error=([01]) code=(-?\d+) elapsed_ms=(\d+\.\d+)', msg)
    if cb and (cb[2], cb[3]) == (('0', '1') if cb[1] == 'reject' else ('1', '0')):
        return 'callback ' + cb[1]
    raise ValueError(msg)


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
        match = re.search(r'ArcAsync\[(\d+)\] ((?:PASS|BEGIN|FAIL) .+)', line)
        if not match:
            continue
        if pid is not None and match[1] != pid:
            raise ValueError('multiple ArcAsync processes')
        pid = match[1]
        name = marker(match[2].strip())
        index = EXPECTED.index(name)
        if index <= last:
            raise ValueError('duplicate or misplaced ' + name)
        last = index
        seen.add(name)
    for name in EXPECTED:
        if name not in seen:
            raise ValueError('missing ' + name)


def self_test():
    good = ['ArcAsync[42] ' + DEVICE]
    for stage in STAGES:
        result = 'result=0 error=1 code=1' if stage == 'reject' else 'result=1 error=0 code=0'
        good.extend((f'ArcAsync[42] BEGIN {stage}', f'ArcAsync[42] PASS return {stage} ms=0.20',
                     f'ArcAsync[42] PASS callback {stage} count=1 main=0 {result} elapsed_ms=70000.00'))
    good.extend('ArcAsync[42] ' + msg for msg in (*SNAPSHOTS, DONE))
    verify(good)
    verify(good[6:] + ['--- kept lines replay ---'] + good[:8])
    for bad in (good[:-1], good[1:], good[:5] + good[6:], good + good[-1:],
                good + ['ArcAsync[42] FAIL timeout 100s'],
                good[:-3] + good[-1:], good[:-3] + [good[-2], good[-3], good[-1]],
                good[:-3] + good[-2:], good[:-2] + good[-1:],
                [s.replace('add=7', 'add=91') for s in good],
                [s.replace('words=16', 'words=15') for s in good],
                [s.replace('bgra=ffff0000', 'bgra=ff00ff00') for s in good],
                [s.replace('bgra=ffff0000', 'bgra=ff0000ff') for s in good],
                [s.replace('pixels=1024', 'pixels=1023') for s in good],
                good + ['ArcAsync[42] FAIL mutate render'],
                good + ['--- kept lines replay ---', 'ArcAsync[42] FAIL duplicate'],
                [s.replace('main=0', 'main=1') for s in good],
                [s.replace('count=1', 'count=2') for s in good],
                [s.replace('error=1', 'error=0') for s in good],
                [s.replace('ms=0.20', 'ms=2000.20') for s in good],
                good[:-1] + [good[-1].replace('[42]', '[43]')]):
        try:
            verify(bad)
        except ValueError:
            continue
        raise AssertionError('accepted invalid evidence')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', nargs='?', type=Path)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print('ArcAsync verifier self-test PASS')
    if args.log:
        try:
            verify(args.log.read_text(errors='replace').splitlines())
        except ValueError as error:
            parser.error(str(error))
        print('ArcAsync PASS')
    elif not args.self_test:
        parser.error('provide a loader log or --self-test')
