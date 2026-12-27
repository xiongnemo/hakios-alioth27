#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check one ArcCheck 60 Hz capture or compare two complete loader logs."""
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
DRIVER = re.compile(r'ArcturusEngine\[ArcCheck ([1-9]\d*)\]: queue: (caller.*|direct=\d+ caller=\d+\b)')
BLOCK = re.compile(r'CMP ([ABC]) block=(\d+) ([A-Za-z0-9+/=]{1,240})')
HEADER = re.compile(r'CMP ([ABC]) start=(\d+) rows=(\d+) blocks=(\d+)' +
                    ''.join(' ' + key + r'=(\d+)' for key in COUNTS))


def location(msg):
    # Chronological keys. Only a loader replay can move backwards.
    if msg == 'BEGIN compare warm=1 seconds=6':
        return (0,)
    if msg.startswith('PASS device name=Adreno 650 (Arcturus') and msg.endswith(')'):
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


def capture(lines, caller, full=False):
    records, pid, last = {}, None, ()
    edges, markers = set(), set()
    boot = end = mode = hit = in_b = False
    for line in lines:
        if line.startswith('== XNULOADER run'):
            if boot or end or pid:
                raise ValueError('multiple boots')
            boot = True
        if line.startswith(SECTIONS):
            if line.startswith('== END OF LOG =='):
                if end:
                    raise ValueError('multiple log endings')
                end = True
            last = ()
            in_b = False
            markers.clear()
        driver = DRIVER.search(line)
        m = driver or APP.search(line)
        if not m:
            continue
        if end:
            raise ValueError('ArcCheck record after end of log')
        if pid and pid != m[1]:
            raise ValueError('mixed ArcCheck processes')
        pid, msg = m[1], m[2].strip()
        if driver:
            if msg.startswith('direct='):
                if not caller and int(msg.split('caller=')[1]):
                    raise ValueError('caller traffic in baseline ' + msg)
                continue
            if msg in markers:
                raise ValueError('duplicate driver record ' + msg)
            markers.add(msg)
            if msg == f'caller={int(caller)} qos=0':
                mode = True
            elif caller and re.fullmatch('caller submit [1-4]', msg):
                in_b |= last == (3, 'B', 1)
            else:
                raise ValueError('unexpected driver record ' + msg)
            continue
        key = location(msg)
        if key <= last or records.setdefault(key, msg) != msg:
            raise ValueError('conflicting, repeated or out-of-order ' + msg)
        edges.add((last, key))
        if key == (3, 'B', 2):
            hit |= in_b
        last = key
    if full and not (boot and end):
        raise ValueError('paired comparison requires complete loader logs')
    # Accept a kept prefix overlapping a ring suffix. Disconnected fragments
    # cannot establish that all three phases belong to the same measurement.
    keys = sorted(records)
    if any(edge not in edges for edge in zip(keys, keys[1:])):
        raise ValueError('disjoint replay sections')
    for key in [(0,), (1,), (2,), (5,)] + [(3, p, i) for p in 'ABC' for i in range(4)]:
        if key not in records:
            raise ValueError(f'missing log record {key}')
    if caller and not (mode and hit):
        raise ValueError('missing caller=1 qos=0 or caller submit in phase B')
    return pid, records


def decode(records, phase):
    header = HEADER.fullmatch(records[3, phase, 2])
    start, size, blocks, *counts = map(int, header.groups()[1:])
    keys = sorted(key for key in records if key[:2] == (4, phase))
    parts = [BLOCK.fullmatch(records[key])[3] for key in keys]
    if (not 1 <= size <= 2048 or not blocks or len(parts) != blocks or
            any(key[2] != i for i, key in enumerate(keys)) or any(len(p) != 240 for p in parts[:-1])):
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
    previous = None
    worker_free = 0
    for t in ticks:
        if not start - 1_000_000 <= t.arrival < end:
            raise ValueError(f'callback outside window in {phase}')
        if previous and ((t.arrival, t.stamp) <= (previous.arrival, previous.stamp) or t.stamp < previous.stamp):
            raise ValueError(f'repeated or out-of-order callback in {phase}')
        previous = t
        # Acquisition runs on one serial worker. A completion callback can
        # precede commit's return or overlap the next acquisition.
        if t.result in (NIL, DONE):
            if t.acquire < worker_free:
                raise ValueError(f'overlapping serial worker timestamps in {phase}')
            worker_free = t.returned or t.acquired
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


def drained_at(start, ticks):
    return max(start + 6_000_000, max(max(t.acquired, t.returned, t.complete) for t in ticks))


def measurements(records):
    results = {}
    drained = 0
    for phase in 'ABC':
        start, ticks, counts = decode(records, phase)
        if start - 1_000_000 < drained:
            raise ValueError(f'overlapping windows in {phase}')
        stats = measure(phase, start, ticks, counts)
        drained = drained_at(start, ticks)
        results[phase] = (start, ticks, counts, stats)
    return results


def check(lines, caller):
    pid, records = capture(lines, caller)
    return pid, records[2,], measurements(records)


def boot_settings(lines, enabled):
    """The A650 trials may differ in epoch and application caller selection."""
    commands = [l.split()[1:] for l in lines if l.startswith('cmdline: ')]
    if len(commands) != 1:
        raise ValueError('missing or ambiguous loader command line')
    kept, inline, epoch, compositor = [], [], [], set()
    for word in commands[0]:
        key = word.partition('=')[0]
        if key == 'metal_inline':
            inline.append(word)
        elif key == 'epoch':
            epoch.append(word)
        elif key == 'metal_queue_qos':
            raise ValueError('the reference test requires default worker priority')
        else:
            kept.append(word)
    if inline != (['metal_inline=backboardd,ArcCheck'] if enabled else []):
        raise ValueError('unexpected caller selection')
    if len(epoch) != 1 or not re.fullmatch('epoch=[0-9]+', epoch[0]):
        raise ValueError('expected one numeric loader epoch')
    for l in lines:
        m = re.search(r'ArcturusEngine\[backboardd ([1-9]\d*)\]: queue: (caller=.*)', l)
        if m:
            if m[2].strip() != 'caller=1 qos=0':
                raise ValueError('changed backboardd submission mode')
            compositor.add(m[1])
    if len(compositor) != 1:
        raise ValueError('missing or ambiguous backboardd mode')
    return kept


def pair(baseline, enabled, *, check_boot=False):
    if check_boot:
        baseline, enabled = list(baseline), list(enabled)
        if boot_settings(baseline, False) != boot_settings(enabled, True):
            raise ValueError('boot settings differ outside the requested comparison')
    pid, first = capture(baseline, False, full=True)
    other, second = capture(enabled, True, full=True)
    if first[1,] != second[1,] or first[2,] != second[2,]:
        raise ValueError('different devices or screen configurations')
    a, b = measurements(first), measurements(second)
    for phase in 'ABC':
        if a[phase][1] == b[phase][1]:
            raise ValueError(f'identical raw ticks in both logs for {phase}')
    return pid, other, first[2,], a, b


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


def metrics(result):
    start, ticks, counts, stats = result
    row = dict(zip(COUNTS, counts))
    row['drain-us'] = drained_at(start, ticks) - (start + 6_000_000)
    for name, values in stats.items():
        if values:
            p50, p95, _, _ = summary(values)
            row[name + '-us-p50'] = p50
            row[name + '-us-p95'] = p95
    return row


def report_pair(pid, other, screen, baseline, enabled, *, check_boot=False):
    print(f'F2[{pid}] F3[{other}] {screen}')
    if check_boot:
        print('Loader options matched and both compositor modes were observed. Check image identities separately.')
    else:
        print('Counts and timings only. Check backboardd and other boot settings separately.')
    labels = ('A commit', 'B enqueue+commit', 'C commit')
    rows = [(metrics(baseline[p]), metrics(enabled[p])) for p in 'ABC']
    print(' ' * 28 + ''.join(f'{label:^30}' for label in labels))
    print(' ' * 28 + f'{"F2":>10}{"F3":>10}{"F3-F2":>10}' * 3)
    for key in rows[1][0]:
        cells = []
        for before, after in rows:
            if key in before:
                cells.append(f'{before[key]:10}{after[key]:10}{after[key] - before[key]:+10}')
            else:  # Only B called enqueue.
                cells.append(f'{"-":>10}' * 3)
        print(f'{key:28}' + ''.join(cells))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--caller', action='store_true', help='require app caller mode and a phase B driver hit')
    parser.add_argument('--csv', type=Path, help='new output file, including warm-up')
    parser.add_argument('--pair', type=Path, metavar='F3', help='compare complete F2 and caller-enabled F3 logs')
    parser.add_argument('--check-boot', action='store_true', help='also match A650 loader options and compositor mode')
    args = parser.parse_args()
    if args.check_boot and not args.pair:
        parser.error('--check-boot requires --pair')
    if args.pair and (args.caller or args.csv):
        parser.error('--pair takes the baseline first and cannot be combined with --caller or --csv')
    try:
        with args.log.open(encoding='utf8', errors='replace') as lines:
            if args.pair:
                with args.pair.open(encoding='utf8', errors='replace') as second:
                    report_pair(*pair(lines, second, check_boot=args.check_boot), check_boot=args.check_boot)
                return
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
