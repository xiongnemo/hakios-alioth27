#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Synthetic successful and incomplete captures, no device needed."""
import base64
import csv
import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import zlib

spec = importlib.util.spec_from_file_location('compare_frames', Path(__file__).with_name('compare_frames.py'))
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)


def fixture(caller=False, wrong_phase=False, offset=0, extra_commit=0):
    lines, chunks = [], []
    prefix = 'ArcturusEngine[ArcCheck 71]: queue: '

    def app(msg):
        lines.append('ArcCheck[71] ' + msg)

    app('BEGIN compare warm=1 seconds=6')
    if caller:
        lines.append(prefix + 'caller=1 qos=0')
    app('PASS device name=Adreno 650 (Arcturus)')
    app('FPS screen maximumFramesPerSecond=60 drawable=828x1792 low-power=0 min-disabled=1 policy=-1')
    for index, phase in enumerate('ABC'):
        start = 2_000_000 + offset + index * 8_000_000
        mode = 'enqueue+commit' if phase == 'B' else 'commit'
        app(f'BEGIN compare {phase} method={mode} request=60')
        app(f'CMP {phase} configured=60.0..60.0 preferred=60.0')
        if caller and phase == 'B':
            lines.append(prefix + 'caller submit 1')
        ticks = []
        # Include one warm callback, a busy slot, nil drawable, a missing
        # callback and a final command that drains past the deadline.
        for i in range(-1, 360):
            if i == 11:
                continue
            at = start + i * 1_000_000 // 60
            head = [at, at - 190, at + 16477, 16667]
            if i == 3:
                tail = [0] * 6 + [1]
            elif i == 4:
                tail = [at + 1, at + 20, 0, 0, 0, 0, 2]
            else:
                enqueue = at + 30 if phase == 'B' and not wrong_phase else 0
                complete = at + (18000 if i == 359 else 120)
                returned = at + 180 + (extra_commit if phase == 'B' else 0)
                tail = [at + 1, at + 20, enqueue, at + 55, returned, complete, 4]
            ticks.append(head + tail)
        raw = b''.join(struct.pack('<360Q', *col) for col in zip(*ticks))
        data = base64.b64encode(zlib.compress(raw, 1)).decode('ascii')
        parts = [data[j:j + 240] for j in range(0, len(data), 240)]
        app(f'CMP {phase} start={start} rows=360 blocks={len(parts)} target-count=360 callbacks=359 '
            'busy=1 nil-drawable=1 failed=0 submitted=357 completed=357 submit-in-window=357 complete-in-window=356')
        app(f'PASS compare {phase}')
        chunks += [f'CMP {phase} block={n} {s}' for n, s in enumerate(parts)]
    for chunk in chunks:
        app(chunk)
    app('END compare PASS')
    return lines


def loader(logs):
    return ['== XNULOADER run (usb) ==', *logs, '== END OF LOG ==']


class CompareTests(unittest.TestCase):
    def test_window(self):
        logs = fixture()
        _, _, results = probe.check(logs[-7:] + ['--- kept lines replay ---'] + logs, False)
        self.assertEqual(len(results['C'][1]), 360)
        self.assertEqual(results['A'][3]['enqueue'], [])
        stats = results['B'][3]
        self.assertEqual(probe.summary(stats['commit']), [125] * 4)
        self.assertEqual(probe.summary(stats['commit-to-handler']), [65, 65, 65, 17945])
        self.assertEqual(probe.summary(stats['enqueue']), [25] * 4)
        self.assertEqual(len(stats['nextDrawable']), 358)
        self.assertEqual(len(stats['interval']), 358)
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / 'ticks.csv'
            probe.save_csv(path, results)
            with path.open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 1080)
            self.assertEqual(sum(int(t['measured']) for t in rows), 1077)

    def test_caller(self):
        logs = fixture(caller=True)
        probe.check(logs, True)
        with self.assertRaises(ValueError):
            probe.check(logs, False)
        with self.assertRaises(ValueError):
            probe.check(fixture(), True)
        with self.assertRaises(ValueError):
            probe.check([line for line in logs if 'caller submit' not in line], True)

    def test_replay(self):
        logs = fixture(True)
        replay = ['--- kept lines replay ---']
        probe.check(logs + replay + logs, True)
        probe.check(logs[10:] + replay + logs[:12], True)
        self.assertRaises(ValueError, probe.check, logs[10:] + replay + logs[:10], True)
        self.assertRaises(ValueError, probe.check, loader(logs) * 2, True)
        shifted = [re.sub(r'CMP A block=([0-9]+) ', lambda m: f'CMP A block={1 + int(m[1])} ', line)
                   for line in logs]
        self.assertRaises(ValueError, probe.check, shifted, True)
        marker = next(i for i, line in enumerate(logs) if 'caller submit' in line)
        self.assertRaises(ValueError, probe.check, logs[:marker + 1] + logs[marker:], True)
        # A hit in the first control cannot establish B; neither can an
        # unbounded fragment ending after the caller marker.
        bad = logs[:marker] + logs[marker + 1:]
        bad.insert(6, logs[marker])
        self.assertRaises(ValueError, probe.check, bad, True)
        self.assertRaises(ValueError, probe.check, logs[:marker + 1] + replay + bad, True)

    def test_clock_edges(self):
        result = probe.check(fixture(), False)[2]['A']
        start, ticks, counts, _ = result
        end = start + 6_000_000
        self.assertEqual(ticks[1].arrival, start)
        self.assertEqual(probe.metrics(result)['drain-us'], 1333)
        # The last warmup can complete in the window. The last measured
        # callback can submit exactly at the deadline and complete later.
        edge = ticks.copy()
        edge[0] = edge[0]._replace(complete=start + 1)
        edge[-1] = edge[-1]._replace(submit=end, returned=end + 1)
        probe.measure('A', start, edge, counts[:-2] + [356, 356])
        edge[-1] = ticks[-1]._replace(complete=end)
        probe.measure('A', start, edge, counts)
        for i, bad in ((0, ticks[0]._replace(arrival=start - 1_000_001)),
                       (2, ticks[1]), (3, ticks[3]._replace(stamp=ticks[1].stamp)),
                       (1, ticks[1]._replace(returned=ticks[2].acquire + 1)),
                       (-1, ticks[-1]._replace(arrival=end)), (-1, ticks[-1]._replace(complete=0))):
            changed = ticks.copy()
            changed[i] = bad
            self.assertRaises(ValueError, probe.measure, 'A', start, changed, counts)
        self.assertRaises(ValueError, probe.measure, 'A', start, ticks[:-1], counts)
        self.assertRaises(ValueError, probe.measure, 'A', start, ticks, counts[:-1] + [357])

    def test_pair(self):
        first, second = loader(fixture()), loader(fixture(True, offset=917))
        _, _, _, a, b = probe.pair(first, second)
        self.assertEqual(probe.metrics(a['A'])['callbacks'], 359)
        self.assertEqual(probe.metrics(b['B'])['enqueue-us-p95'], 25)
        with_hit = first[:2] + ['ArcturusEngine[ArcCheck 71]: queue: direct=0 caller=3 worker=2'] + first[2:]
        self.assertRaises(ValueError, probe.pair, with_hit, second)
        self.assertRaises(ValueError, probe.pair, first, first)
        self.assertRaises(ValueError, probe.pair, first, loader(fixture(True)))
        for logs in (second[:-1], second[1:], second[:-3] + second[-1:],
                     [line.replace('low-power=0', 'low-power=1') for line in second],
                     [line.replace('END compare PASS', 'FAIL fps-drain-timeout') for line in second],
                     [line for line in second if ' block=' not in line]):
            self.assertRaises(ValueError, probe.pair, first, logs)

    def test_check_boot(self):
        mode = 'ArcturusEngine[backboardd 17]: queue: caller=1 qos=0'
        base = 'cmdline: epoch=20 gpu=1 metal=1'
        second = 'cmdline: epoch=30 gpu=1 metal=1 metal_inline=backboardd,ArcCheck'
        first = loader([base, mode, *fixture()])
        ticks = fixture(True, offset=731)
        probe.pair(iter(first), iter(loader([second, mode, *ticks])), check_boot=True)
        for prefix in ([mode], [second], [second, second, mode], [second, mode, mode.replace('17', '18')],
                       [second, mode.replace('qos=0', 'qos=1')], [second.replace('epoch=30', 'epoch=3x'), mode],
                       [second + ' epoch=31', mode], [second.replace('gpu=1', 'gpu=0'), mode],
                       [second.replace('backboardd,', ''), mode], [second + ' metal_inline=ArcCheck', mode],
                       [second + ' metal_queue_qos=ArcCheck', mode]):
            self.assertRaises(ValueError, probe.pair, first, loader([*prefix, *ticks]), check_boot=True)

    def test_pair_cli(self):
        with TemporaryDirectory() as tmp:
            f2, f3 = Path(tmp) / 'baseline', Path(tmp) / 'enabled'
            f2.write_text('\n'.join(loader(fixture())))
            logs = loader(fixture(True, offset=723, extra_commit=42))
            f3.write_text('\n'.join(logs))
            args = [sys.executable, '-IB', probe.__file__, f2, '--pair', f3]
            out = subprocess.run(args, check=True, capture_output=True, text=True)
            row = next(line for line in out.stdout.splitlines() if line.startswith('commit-us-p95'))
            self.assertEqual(row.split()[4:7], ['125', '167', '+42'])
            f3.write_text('\n'.join(line for line in logs if 'C block=' not in line))
            bad = subprocess.run(args, capture_output=True, text=True)
            self.assertEqual(bad.returncode, 1)
            self.assertIn('raw blocks in C', bad.stderr)
            self.assertEqual(bad.stdout, '')

    def test_reject(self):
        logs = fixture()
        for records in (fixture(wrong_phase=True), logs[:-1], logs[:5] + logs[4:],
                        [line for line in logs if 'B block=1 ' not in line],
                        [line.replace('completed=357', 'completed=356') for line in logs],
                        [line.replace('C block=2 ', 'C block=2 x') for line in logs],
                        [line.replace('[71] PASS compare C', '[72] PASS compare C') for line in logs]):
            with self.assertRaises((ValueError, zlib.error)):
                probe.check(records, False)


if __name__ == '__main__':
    unittest.main()
