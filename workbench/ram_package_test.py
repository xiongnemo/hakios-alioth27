"""scripts/ram-package.py: a folder made of small made-up files, and what is in it; what it refuses. With PowerShell on this
computer (pwsh or powershell), scripts/ram-start.ps1 is rehearsed on that folder too, without a phone (-DryRun).

    python3 workbench/ram_package_test.py
"""
import contextlib
import importlib.util
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
spec = importlib.util.spec_from_file_location('image', ROOT / 'tools/image.py')
image = importlib.util.module_from_spec(spec)
spec.loader.exec_module(image)

def boot_payload(data):
    found = image.boot_image_payload(data)
    return next(part for part in (found if isinstance(found, tuple) else (found,)) if bytes(part[:4]) == b'XNUP')


def packages():
    """the board packages here that have a UEFI's place and a defconfig of their own"""
    found = image.boards.usable(None, 'ram_package_test')[1] if (ROOT / 'arch/arm64/boot/dts').is_dir() else {}
    return sorted(n for n, b in found.items() if 'uefi' in b and (ROOT / f'arch/arm64/configs/{n}_defconfig').is_file())


@unittest.skipUnless(packages(), 'no board package with a UEFI and a defconfig here')
class RamPackage(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.board = packages()[0]
        container = bytes(32) + b'NXSB' + bytes(8156)
        for name, data in (('kernel', b'\xcf\xfa\xed\xfe' + bytes(4092)), ('loader.efi', b'MZ' + bytes(1000)),
                           ('ios/root26-darwin.apfs', container), ('ios/system27.apfs', container * 4), ('mac', b'02:00:00:00:00:01\n'),
                           ('ios/DeviceTree.bin', image.IDENTITY_MAGIC + struct.pack('<I', 0) + bytes(8))):
            path = self.dir / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(data)
        self.out = self.dir / 'out'

    def make(self, *more, ok=True):
        done = subprocess.run([sys.executable, '-B', str(ROOT / 'scripts/ram-package.py'), str(self.out), '--board', self.board,
                               '--defconfig', self.board, '--ios', str(self.dir / 'ios'), '--kernel', str(self.dir / 'kernel'),
                               '--loader', str(self.dir / 'loader.efi'), '--wifi-mac', str(self.dir / 'mac'), *more],
                              capture_output=True, text=True, env={**os.environ, 'PYTHONDONTWRITEBYTECODE': '1'})
        self.assertEqual(done.returncode == 0, ok, done.stdout + done.stderr)
        return done.stdout + done.stderr

    def test_what_it_refuses(self):
        self.assertIn('is no kernel', self.make('--kernel', str(self.dir / 'loader.efi'), ok=False))
        self.assertIn('is no system image', self.make('--system', str(self.dir / 'kernel'), ok=False))
        big = self.dir / 'big.apfs'
        with open(big, 'wb') as f:
            f.write(bytes(32) + b'NXSB')
            f.truncate(4 << 30)
        self.assertIn('1 bytes over', self.make('--system', str(big), ok=False))
        self.out.mkdir()
        (self.out / 'mine').write_text('x')
        self.assertIn('is not empty', self.make(ok=False))
        self.assertEqual([p.name for p in self.out.iterdir()], ['mine'])

    def test_the_script_asks_for_what_the_phones_fastboot_says(self):
        spec = importlib.util.spec_from_file_location('ram_package', ROOT / 'scripts/ram-package.py')
        package = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(package)
        name, board = package.image.board_of(self.board)
        other = {**board, 'boot': {**board.get('boot', {}), 'fastboot_product': 'another_name'}}
        given = ['ram-package.py', str(self.out), '--board', name, '--defconfig', name, '--ios', str(self.dir / 'ios'), '--kernel',
                 str(self.dir / 'kernel'), '--loader', str(self.dir / 'loader.efi'), '--wifi-mac', str(self.dir / 'mac')]
        with mock.patch.object(package.image, 'board_of', return_value=(name, other)), mock.patch.object(sys, 'argv', given), \
                mock.patch.object(package.subprocess, 'run'), contextlib.redirect_stdout(io.StringIO()):
            package.main()
        self.assertIn("$Product = 'another_name'", (self.out / 'start.ps1').read_text(encoding='utf-8-sig'))

    @unittest.skipUnless(packages() and all((ROOT / 'firmware' / packages()[0] / 'uefi' / f).is_file() for f in image.UEFI_FILES),
                         "no UEFI build of the phone's here")
    def test_the_folder(self):
        said = self.make()
        self.assertIn('yours alone', said)
        entries = dict(image.payload_entries((self.out / 'boot/run.payload').read_bytes()))
        self.assertEqual(sorted(entries), ['cmdline', 'identity', 'kernel', 'ramdisk'])
        line = entries['cmdline'].rstrip(b'\0').decode()
        self.assertTrue(line.endswith(' wifi_mac=02:00:00:00:00:01'), line)
        self.assertIn(' gpu=1 ', line)
        resident = dict(image.payload_entries(boot_payload((self.out / 'boot/loader.img').read_bytes())))
        self.assertEqual(sorted(resident), ['identity', 'loader.efi', 'usb'])
        script = (self.out / 'start.ps1').read_bytes()
        self.assertTrue(script.startswith(b'\xef\xbb\xbf'))
        self.assertNotIn(b'@PRODUCT@', script)
        self.assertEqual(script.count(b'\n'), script.count(b'\r\n'))
        shell = shutil.which('pwsh') or shutil.which('powershell')
        if not shell:
            return
        (self.out / 'settings.txt').write_text('# a line\ncpus=3   # fewer\nnot-a-setting\n')
        done = subprocess.run([shell, '-NoProfile', '-File', str(self.out / 'start.ps1'), '-DryRun'], capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        steps = ('reboot bootloader', ' boot ', 'oem ramdisk', 'system.apfs', '.payload', 'oem run')
        places = [done.stdout.index(s) for s in steps]
        self.assertEqual(places, sorted(places), done.stdout)
        self.assertIn(' cpus=3 epoch=', done.stdout)
        self.assertNotIn('02:00:00', done.stdout)
        for never in ('flash ', 'erase', 'set_active', 'flashing', ' -w'):
            self.assertNotIn(never, done.stdout)


if __name__ == '__main__':
    unittest.main()
