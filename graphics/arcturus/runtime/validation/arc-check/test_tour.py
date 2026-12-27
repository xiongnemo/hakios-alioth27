#!/usr/bin/env python3
"""Exercise the tour log checker with ring replay, process changes and rejected launches."""

from pathlib import Path
import runpy
import unittest

root = Path(__file__).resolve().parent
verify = runpy.run_path(str(root / 'tour.py'))['verify']
jobs = (root / 'rc.tour').read_text().splitlines()
opened = ['hakios: open: ' + step.split(' open ')[1] + ' opened (FBSSystemService)'
          for step in jobs if ' open ' in step and step.startswith('/hakios/bin/rwtouch')]
replay = '--- kept lines (dtouch, hakios26, exec) ---'
device = 'device: Adreno 650 (Arcturus Engine 2.0, chip 0x6050002)'
fps = 'fps: 0.0 frames/s over 2.0 s (0 presented, 2 command buffers); GPU busy 3 ms'
gpu = [f'ArcturusEngine[{app} {pid}]: {msg}' for app, pid in [('Calculator', 12), ('Preferences', 42)]
       for msg in [device, fps]]


class Tour(unittest.TestCase):
    def test_launch_and_gpu_are_independent(self):
        self.assertEqual(verify(opened), set())
        self.assertRaises(ValueError, verify, opened, True)
        self.assertEqual(verify(opened[-1:] + [replay] + opened + gpu, True), {'Calculator', 'Preferences'})
        self.assertEqual(verify(opened + gpu + [replay] + opened + gpu), {'Calculator', 'Preferences'})

    def test_do_not_stitch_acks_or_processes(self):
        self.assertRaises(ValueError, verify, opened[:1] + [replay] + opened[1:])
        self.assertRaises(ValueError, verify, opened + gpu[:-1] + [gpu[-1].replace('42', '43')], True)
        self.assertRaises(ValueError, verify, opened + [s.replace('2 command', '0 command') for s in gpu], True)
        self.assertRaises(ValueError, verify, ['== XNULOADER run'] * 2 + opened)
        self.assertRaises(ValueError, verify, [s.replace(' opened', ' NOT opened') for s in opened])
        self.assertRaises(ValueError, verify, opened + ['hakios: crash SpringBoard[32] signal 6'])


if __name__ == '__main__':
    unittest.main()
