#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Synthetic successful and incomplete captures, no device needed."""
import base64
import csv
import importlib.util
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest
import zlib

spec = importlib.util.spec_from_file_location('compare_frames', Path(__file__).with_name('compare_frames.py'))
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)


def fixture(caller=False, wrong_phase=False):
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
        start = 2_000_000 + index * 8_000_000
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
                tail = [at + 1, at + 20, enqueue, at + 55, at + 180, complete, 4]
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
