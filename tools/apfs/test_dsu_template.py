#!/usr/bin/env python3
"""Exercise both empty APFS sizes without creating a device-sized file."""
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
BS = 4096


class DsuTemplate(unittest.TestCase):
    def make(self, out, mib, expect=True):
        result = subprocess.run([sys.executable, '-IB', str(HERE / 'mkvarapfs.py'),
                                 '--dsu', str(out), str(mib)], capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, expect, result.stderr)

    def check_size(self, mib):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'data.tmpl'
            self.make(out, mib)
            self.assertLess(out.stat().st_size, 2 << 20)
            blob = out.read_bytes()
        magic, version, bs, blocks, n, pad, checksum = struct.unpack_from('<8sIIQIIQ', blob)
        self.assertEqual((magic, version, bs, blocks, pad), (b'HKVAPFS1', 1, BS, mib * 256, 0))
        self.assertTrue(0 < n <= 4096)
        h = 14695981039346656037
        for b in blob[40:]:
            h = (h ^ b) * 1099511628211 % (1 << 64)
        self.assertEqual(checksum, h)
        end, at, written = 0, 40 + 16 * n, {}
        for i in range(n):
            start, length = struct.unpack_from('<QQ', blob, 40 + i * 16)
            self.assertTrue(end <= start < start + length <= blocks)
            self.assertLessEqual(at + length * BS, len(blob))
            end = start + length
            for block in range(start, end):
                written[block] = blob[at:at + BS]
                at += BS
        self.assertEqual(len(blob), at)
        nx = written[0]
        self.assertEqual(struct.unpack_from('<4sIQ', nx, 32), (b'NXSB', BS, blocks))
        count, _, base = struct.unpack_from('<IIQ', nx, 104)
        self.assertTrue(2 <= count < 1024)
        self.assertEqual(written[base + 1], nx)
        for i in range(base + 2, base + count):
            self.assertEqual(written[i], bytes(BS))
        volumes = [b for b in written.values() if b[32:36] == b'APSB']
        self.assertEqual(len(volumes), 1)
        self.assertEqual(volumes[0][0x2c0:0x2c5], b'Data\0')

    def test_small(self):
        self.check_size(256)

    def test_full(self):
        self.check_size(49152)

    def test_bad_size_preserves_prior_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'prior'
            out.write_bytes(b'keep')
            for bad in (0, -1, 255, 49153, '48GiB'):
                self.make(out, bad, False)
                self.assertEqual(out.read_bytes(), b'keep')


if __name__ == '__main__':
    unittest.main()
