#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check a single 60 Hz ArcCheck comparison and recover raw microsecond ticks."""
import argparse
import base64
from collections import namedtuple
import csv
from pathlib import Path
import re
import struct
import zlib

Tick = namedtuple('Tick', 'arrival stamp target duration acquire acquired enqueue submit returned complete result')
BUSY, NIL, DONE = 1, 2, 4
COUNTS = ('target-count', 'callbacks', 'busy', 'nil-drawable', 'failed', 'submitted', 'completed',
          'submit-in-window', 'complete-in-window')
SECTIONS = ('--- kept lines ', '--- end of kept lines ', '--- kernel message buffer ', '== END OF LOG ==')
APP = re.compile(r'ArcCheck\[([1-9]\d*)\] ((?:BEGIN|END|PASS|FAIL|SKIP|FPS|CMP) .*)')
DRIVER = re.compile(r'ArcturusEngine\[ArcCheck ([1-9]\d*)\]: queue: (caller.*)')
BLOCK = re.compile(r'CMP ([ABC]) block=(\d+) ([A-Za-z0-9+/=]{1,240})')
HEADER = re.compile(r'CMP ([ABC]) start=(\d+) rows=(\d+) blocks=(\d+)' +
                    ''.join(' ' + key + r'=(\d+)' for key in COUNTS))


def location(msg):
    # Chronological keys. Only a loader replay can move backwards.
    if msg == 'BEGIN compare warm=1 seconds=6':
        return (0,)
    if msg.startswith('PASS device name=Adreno 650 (Arcturus'):
        return (1,)
    if re.fullmatch(r'FPS screen maximumFramesPerSecond=\d+ drawable=\d+x\d+ low-power=[01] min-disabled=1 policy=-?\d+', msg):
        return (2,)
    for phase in 'ABC':
        method = 'enqueue+commit' if phase == 'B' else 'commit'
        if msg == f'BEGIN compare {phase} method={method} request=60':
            return 3, phase, 0
        if msg == f'CMP {phase} configured=60.0..60.0 preferred=60.0':
            return 3, phase, 1
        if msg == f'PASS compare {phase}':
            return 3, phase, 3
    if m := HEADER.fullmatch(msg):
        return 3, m[1], 2
    if m := BLOCK.fullmatch(msg):
        return 4, m[1], int(m[2])
    if msg == 'END compare PASS':
        return (5,)
    raise ValueError('unexpected marker ' + msg)


def capture(lines, caller):
    records, pid, last = {}, None, ()
    boot = mode = hit = False
    for line in lines:
        if line.startswith('== XNULOADER run'):
            if boot or pid:
                raise ValueError('multiple boots')
            boot = True
        if line.startswith(SECTIONS):
            last = ()
        driver = DRIVER.search(line)
        m = driver or APP.search(line)
        if not m:
            continue
        if pid and pid != m[1]:
            raise ValueError('mixed ArcCheck processes')
        pid, msg = m[1], m[2].strip()
        if driver:
            if msg == f'caller={int(caller)} qos=0':
                mode = True
            elif caller and re.fullmatch('caller submit [1-4]', msg):
                hit |= last == (3, 'B', 1)
            else:
                raise ValueError('unexpected driver record ' + msg)
            continue
        key = location(msg)
        if key <= last or records.setdefault(key, msg) != msg:
            raise ValueError('conflicting, repeated or out-of-order ' + msg)
        last = key
    for key in [(0,), (1,), (2,), (5,)] + [(3, p, i) for p in 'ABC' for i in range(4)]:
        if key not in records:
            raise ValueError(f'missing log record {key}')
    if caller and not (mode and hit):
        raise ValueError('missing caller=1 qos=0 or caller submit in phase B')
    return pid, records


def decode(records, phase):
    header = HEADER.fullmatch(records[3, phase, 2])
    start, size, blocks, *counts = map(int, header.groups()[1:])
    parts = [BLOCK.fullmatch(msg)[3] for key, msg in sorted(records.items()) if key[:2] == (4, phase)]
    if (not 1 <= size <= 2048 or not blocks or len(parts) != blocks or
            (4, phase, blocks - 1) not in records or any(len(p) != 240 for p in parts[:-1])):
        raise ValueError(f'bad or missing raw blocks in {phase}')
    compressed = base64.b64decode(''.join(parts), validate=True)
    expected = len(Tick._fields) * size * 8
    stream = zlib.decompressobj()
    data = stream.decompress(compressed, expected + 1)
    if not stream.eof or stream.unused_data or len(data) != expected:
        raise ValueError(f'inconsistent raw data length in {phase}')
    ticks = [Tick(*v) for v in zip(*struct.iter_unpack(f'<{size}Q', data))]
    return start, ticks, counts


def measure(phase, start, ticks, counts):
    end = start + 6_000_000
    previous = start - 1_000_000
    for t in ticks:
        if not previous <= t.arrival < end:
            raise ValueError(f'callback outside window or out of order in {phase}')
        previous = t.arrival
        if t.result == DONE:
            valid = (t.arrival <= t.acquire <= t.acquired <= t.submit <= t.returned and t.complete >= t.submit
                     and (t.acquired <= t.enqueue <= t.submit if phase == 'B' else not t.enqueue))
        elif t.result in (BUSY, NIL):
            valid = (not any(t[6:10]) and (not t.acquire and not t.acquired if t.result == BUSY
                                            else t.arrival <= t.acquire <= t.acquired))
        else:
            valid = False
        if not valid:
            raise ValueError(f'invalid timing, failed command or wrong enqueue mode in {phase}')
    window = [t for t in ticks if t.arrival >= start]
    done = [t for t in window if t.result == DONE]
    n = len(done)
    actual = [360, len(window), sum(t.result == BUSY for t in window), sum(t.result == NIL for t in window),
              0, n, n, sum(t.submit < end for t in done), sum(t.complete < end for t in done)]
    if actual != counts or n < 3:
        raise ValueError(f'counts disagree or insufficient completions in {phase}: {counts} vs {actual}')
    pairs = list(zip(window, window[1:]))
    if not any(t.stamp < u.stamp for t, u in pairs) or not any(t.target > t.stamp for t in window):
        raise ValueError(f'missing display link timestamps in {phase}')
    return {
        'interval': [u.arrival - t.arrival for t, u in pairs],
        'nextDrawable': [t.acquired - t.acquire for t in window if t.acquire],
        'enqueue': [t.submit - t.enqueue for t in done if t.enqueue],
        'callback-to-commit': [t.submit - t.arrival for t in done],
        'commit': [t.returned - t.submit for t in done],
        'commit-to-handler': [t.complete - t.submit for t in done],
        'callback-to-handler': [t.complete - t.arrival for t in done],
    }


def check(lines, caller):
    pid, records = capture(lines, caller)
    results = {}
    drained = 0
    for phase in 'ABC':
        start, ticks, counts = decode(records, phase)
        if start - 1_000_000 < drained:
            raise ValueError(f'overlapping windows in {phase}')
        stats = measure(phase, start, ticks, counts)
        drained = max(start + 6_000_000, max(max(t.returned, t.complete) for t in ticks))
        results[phase] = (start, ticks, counts, stats)
    return pid, records[2,], results


def summary(values):
    values = sorted(values)
    return [values[(len(values) * p + 99) // 100 - 1] for p in (50, 95, 99, 100)]


def save_csv(path, results):
    with path.open('x', newline='', encoding='ascii') as f:
        out = csv.writer(f)
        out.writerow(['phase', 'start', 'measured', *Tick._fields])
        for phase, (start, ticks, _, _) in results.items():
            for t in ticks:
                out.writerow([phase, start, int(t.arrival >= start), *t])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--caller', action='store_true', help='require app caller mode and a phase B driver hit')
    parser.add_argument('--csv', type=Path, help='new output file, including warm-up')
    args = parser.parse_args()
    try:
        with args.log.open(encoding='utf8', errors='replace') as lines:
            pid, screen, results = check(lines, args.caller)
        if args.csv:
            save_csv(args.csv, results)
    except (OSError, ValueError, zlib.error) as exc:
        parser.exit(1, f'ArcCheck comparison FAIL {exc}\n')
    print(f'ArcCheck[{pid}] {screen}')
    for phase, (_, _, counts, stats) in results.items():
        print(phase, 'enqueue+commit' if phase == 'B' else 'commit',
              ' '.join(f'{k}={v}' for k, v in zip(COUNTS, counts)), f'callbacks/s={counts[1] / 6:.2f}')
        for name, values in stats.items():
            if values:
                print(f'  {name}-us n={len(values)} p50/p95/p99/max=' + '/'.join(map(str, summary(values))))
    print('ArcCheck comparison PASS', 'caller during B' if args.caller else 'no app caller marker')


if __name__ == '__main__':
    main()
