#!/usr/bin/env python3
"""Synthetic, private-data-free replay tests. No GPU or assets required."""
from pathlib import Path
import runpy
import unittest

analyse = runpy.run_path(str(Path(__file__).with_name('pass-preview.py')))['analyse']


def line(q=1, p=0, n=1, d=5, f=0, t=10, fs=32, inp='0x0/0', fmt='1080x2400 fmt=80', ls='11', x=1):
    route = 'G' if t else 'H'
    return (f'frP: q={q} p={p}/{n} k=0 {fmt} s=1 d={d} f={f} t={t} us=660 fs={fs} prev=0 src=0'
            f' in={inp} ls={ls} gm=1/1 px=2611200 cond=1 changed=0 fx=0/0/0 route={route} x={x} end=3!\n')


def bounds(flag, text):
    s = analyse(text)['flags'][flag]
    return s['proven'], s['possible']


class Replay(unittest.TestCase):
    def test_merge_and_cut(self):
        t = line() + line() + line(2, n=2) + line(3)[:-4]
        self.assertEqual(analyse(t)['partial'], [2])
        self.assertEqual(analyse(t)['passes'], 1)

    def test_conflict(self):
        with self.assertRaises(ValueError):
            analyse(line() + line(t=0))

    def test_no_shape_from_cost(self):
        self.assertEqual(analyse('edK: q=2 in=1 lock=2 scan=0!\n')['selected'], 0)

    def test_window(self):
        t = 'fb-mark: return-start 31\nfb-mark: return-end 40\ntl: Q 1 at 31: 3 buffers, 1 big, 4 words\n'
        self.assertEqual(analyse(t + line() + line(2), 'return')['selected'], 1)
        self.assertEqual(analyse(t + line(), 'scroll')['selected'], 0)

    def test_single_fetch_requires_a_confirmed_change(self):
        self.assertEqual(bounds('single', line(d=8,f=1,fs=128,x=9)), (0,1))
        for other in (dict(d=12,f=1), dict(d=11,f=2), dict(d=8,f=1,t=0),
                      dict(d=11,f=1,t=30), dict(d=11,f=1,fs=160), dict(d=8,f=1,x='10')):
            self.assertEqual(bounds('single', line(**other)), (0,0))
        mark = 'frP: single q=1 p=0 from=10 changed=1!\n'
        self.assertEqual(bounds('single', line(d=11,f=1,t=0).replace('route=H','route=S')+mark), (1,1))
        with self.assertRaises(ValueError):
            bounds('single', line(d=11,f=1)+mark)

    def test_plain_prefix(self):
        t = line(d=88, f=8, t=30, fs=896) + 'frP: plain q=1 p=0 n=88 normal=f fetch=10!\n'
        self.assertEqual(bounds('plain', t), (1, 1))
        self.assertEqual(analyse(t, target=True)['flags']['plain']['possible'], 0)
        self.assertEqual(bounds('plain', line(d=3, f=2) + 'frP: plain q=1 p=0 n=3 normal=0 fetch=3!\n'), (0, 0))

    def test_five_veto(self):
        for case in (line(t=0), line(fs=64), line(inp='8x4/80'), line(ls='21'), line(f=1)):
            self.assertEqual(bounds('five', case), (0, 0))

    def test_five_trial(self):
        self.assertEqual(bounds('five', line()), (0, 1))
        self.assertEqual(bounds('five', line(t=0) + 'frP: five q=1 p=0 changed=1 ok=1f/1 clear=0!\n'), (1, 1))

    def test_aux_needs_read_mask(self):
        a = line(d=100, f=60, t=44)
        self.assertEqual(bounds('aux', a), (0, 1))
        veto = 'frP: aux q=1 p=0 write=3 read=3 discard=6 drop=0 tiles=44->44!\n'
        self.assertEqual(bounds('aux', a + veto), (0, 0))
        self.assertEqual(bounds('aux', a + veto.replace('read=3', 'read=1')), (0, 1))

    def test_aux_invalid_drop(self):
        with self.assertRaises(ValueError):
            analyse(line(d=64, f=33) + 'frP: aux q=1 p=0 write=3 read=3 discard=6 drop=2 tiles=44->10!\n')

    def test_span(self):
        a = line(d=60, f=29, t=30)
        span = 'frP: span q=1 p=0 mode=1 eligible=30 first=2 longest=6 applied=6!\n'
        self.assertEqual(bounds('span', a + span), (1, 1))
        self.assertEqual(bounds('span', a + span.replace('=6', '=0').replace('mode=1', 'mode=0')), (0, 1))
        self.assertEqual(bounds('span', a + span.replace('longest=6 applied=6', 'longest=5 applied=0')), (0, 0))
        self.assertEqual(bounds('span', line(d=60, f=30, t=30)), (0, 0))

    def test_short(self):
        a = line(d=1, t=0, fmt='320x320 fmt=115', ls='21')
        self.assertEqual(bounds('short', a), (0, 1))
        self.assertEqual(bounds('short', a + 'frP: short q=1 seen=1 trial=0 fused=0 tiles=0 mrt=3 veto=40 clean=0!\n'), (0, 0))

    def test_per_job_ceiling(self):
        t = line(n=2) + line(n=2, p=1) + line(q=2)
        self.assertEqual(analyse(t)['flags']['five']['ceiling_us'], 1320)


if __name__ == '__main__':
    unittest.main()
