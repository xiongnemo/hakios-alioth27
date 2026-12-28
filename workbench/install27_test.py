#!/usr/bin/env python3
"""Only synthetic apps and archives, no firmware or target runtime."""
import io
import os
from pathlib import Path
import plistlib
import runpy
import stat
import tarfile
import tempfile
import unittest
import zipfile

SRC = Path(__file__).resolve().parents[1] / 'darwin/userland'
prepare = runpy.run_path(str(SRC / 'install27.py'))['prepare']


class Package(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.root = Path(td.name)
        self.out = self.root/'out.ipa'
        self.header = self.root/'install27_input.h'
        self.app = self.root/'SystemCheck.app'
        self.app.mkdir()
        self.exe = self.app/'SystemCheck'
        self.exe.write_bytes(b'\xcf\xfa\xed\xfe' + bytes(30))
        self.exe.chmod(0o755)
        self.info = self.app/'Info.plist'
        self.info.write_bytes(plistlib.dumps(dict(CFBundlePackageType='APPL',
            CFBundleIdentifier='com.anzupop.ios.systemcheck', CFBundleVersion='79',
            CFBundleExecutable='SystemCheck', CFBundleSupportedPlatforms=['iPhoneOS'])))

    def run_ok(self, source):
        prepare(source, self.out, self.header)
        with zipfile.ZipFile(self.out) as z:
            for f in self.app.iterdir():
                name = 'Payload/SystemCheck.app/'+f.name
                self.assertEqual(z.read(name), f.read_bytes())
                self.assertEqual(stat.S_IMODE(z.getinfo(name).external_attr >> 16),stat.S_IMODE(f.stat().st_mode))
        self.assertIn('IPA_CASE 1', self.header.read_text())

    def test_round_trip(self):
        self.run_ok(self.app)
        with self.assertRaises(ValueError):
            self.run_ok(self.app)
        other = self.root/'input.ipa'
        self.out.rename(other)
        self.header.unlink()
        self.run_ok(other)
        self.assertEqual(other.read_bytes(), self.out.read_bytes())

    def test_tar(self):
        source = self.root/'input.tar'
        with tarfile.open(source,'w') as t:
            t.add(self.app, arcname=self.app.name)
        self.run_ok(source)

    def test_gzip_named_tar(self):
        source = self.root/'input.tar'
        with tarfile.open(source,'w:gz') as t:
            t.add(self.app, arcname=self.app.name)
        self.run_ok(source)

    def test_traversal(self):
        for bad in ('SystemCheck.app/../x','SystemCheck.app//x','/bad','Other.app/Info.plist',
                    'SystemCheck.app/INFO.PLIST','SystemCheck.app/x\\y'):
            source = self.root/'input.tar'
            with tarfile.open(source,'w') as t:
                t.add(self.app, arcname=self.app.name)
                t.addfile(tarfile.TarInfo(bad),io.BytesIO())
            with self.assertRaises(ValueError):
                prepare(source, self.out, self.header)
            self.assertFalse(self.out.exists())

    def test_link(self):
        os.symlink(self.info, self.app/'extra')
        with self.assertRaises(ValueError):
            prepare(self.app, self.out, self.header)
        source = self.root/'input.ipa'
        with zipfile.ZipFile(source,'w') as z:
            obj=zipfile.ZipInfo('Payload/SystemCheck.app/extra')
            obj.external_attr=(stat.S_IFLNK | 0o777)<<16
            z.writestr(obj,b'../x')
        with self.assertRaises(ValueError):
            prepare(source, self.out, self.header)

    def test_identity(self):
        good = plistlib.loads(self.info.read_bytes())
        for k in good:
            self.info.write_bytes(plistlib.dumps({**good,k:'wrong'}))
            with self.assertRaises(ValueError):
                prepare(self.app, self.out, self.header)

    def test_mode_and_size(self):
        self.exe.chmod(0o644)
        with self.assertRaises(ValueError):
            prepare(self.app, self.out, self.header)
        self.exe.chmod(0o755)
        with self.exe.open('ab') as f:
            f.truncate(17*1024*1024)
        with self.assertRaises(ValueError):
            prepare(self.app, self.out, self.header)

    def test_no_blind_launch(self):
        lines = (SRC/'rc.jobs.install27').read_text().splitlines()
        lines = [s for s in lines if s and not s.startswith('#')]
        self.assertEqual(lines[-1],'/hakios/bin/ipainstall')
        self.assertEqual(sum('ipainstall' in s for s in lines),1)
        self.assertFalse(any(' open ' in s or '&' in s for s in lines))


if __name__ == '__main__':
    unittest.main()
