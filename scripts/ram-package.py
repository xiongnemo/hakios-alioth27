#!/usr/bin/env python3
"""A folder that starts iOS on a phone from a Windows computer, all in the phone's RAM.

  scripts/ram-package.py OUT --board NAME --defconfig NAME [--ios DIR] [--system FILE] [--ramdisk FILE] [--kernel FILE]
                             [--loader FILE] [--wifi-mac FILE] [--platform-tools DIR]

What ./bench does from Linux or macOS, for a computer without either: OUT gets

  start.bat, start.ps1   the phone from Android into its own fastboot, the loader by `fastboot boot`, the system image and
                         the kernel into its RAM, iOS started; nothing is written to the phone's storage
  settings.txt           boot arguments of your own, one a line, added at every start
  boot/loader.img        the phone's UEFI with the loader, resident on USB
  boot/run.payload       the kernel, the small image, the identity and the boot arguments (the board's, the defconfig's)
  boot/system.apfs       the system image
  bin/                   adb and fastboot, when --platform-tools says where Google's are (else put them there)

The folder is its maker's own: it holds Apple's files, the phone's firmware and calibration, and the passphrase of the Wi-Fi
network when the small image has one. Do not pass it on; pass on the repository.
"""
import argparse
import hashlib
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
spec = importlib.util.spec_from_file_location('image', ROOT / 'tools/image.py')
image = importlib.util.module_from_spec(spec)
spec.loader.exec_module(image)

DOWNLOAD_MOST = (4 << 30) - 1           # one fastboot download, whose size is 32 bits
PAYLOAD_MOST = 64 << 20                 # what the loader takes besides
ARGUMENTS_MOST = 780                    # (the loader puts some 200 bytes of its own first, of 1024 in all)
TOOLS = ('adb.exe', 'fastboot.exe', 'AdbWinApi.dll', 'AdbWinUsbApi.dll')


def stop(text):
    sys.exit(f'ram-package.py: {text}')


def there(path, what, magic=b'', at=0):
    path = Path(path)
    if not path.is_file():
        stop(f'no {what}: {path}')
    with open(path, 'rb') as f:
        f.seek(at)
        if f.read(len(magic)) != magic:
            stop(f'{path} is no {what}')
    return path


def main():
    ios = os.environ.get('IOS') or str(ROOT.parent / 'ios27')
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('out', type=Path)
    parser.add_argument('--board', required=True)
    parser.add_argument('--defconfig', required=True)
    parser.add_argument('--ios', type=Path, default=Path(ios))
    parser.add_argument('--system', type=Path)
    parser.add_argument('--ramdisk', type=Path)
    parser.add_argument('--kernel', type=Path, default=os.environ.get('BENCH_KERNEL'))
    parser.add_argument('--loader', type=Path, default=ROOT / 'arch/arm64/boot/loader.efi')
    parser.add_argument('--wifi-mac', type=Path)
    parser.add_argument('--platform-tools', type=Path)
    given = parser.parse_args()

    name, board = image.board_of(given.board)
    if given.kernel is None:
        stop('which kernel? --kernel FILE (kernel/build.sh\'s mach.development.bcm2837)')
    kernel = there(given.kernel, 'kernel', b'\xcf\xfa\xed\xfe')
    loader = there(given.loader, 'loader', b'MZ')
    ramdisk = there(given.ramdisk or given.ios / 'root26-darwin.apfs', 'small image', b'NXSB', 32)
    system = there(given.system or given.ios / 'system27.apfs', 'system image', b'NXSB', 32)
    if system.stat().st_size > DOWNLOAD_MOST:
        stop(f'{system} is {system.stat().st_size - DOWNLOAD_MOST} bytes over what one download takes')
    arguments = image.boot_arguments(board, given.defconfig)
    address = given.wifi_mac or ROOT / 'firmware' / name / 'wifi-mac'
    if ' wifi=1' in f' {arguments}' and Path(address).is_file():
        arguments += ' wifi_mac=' + Path(address).read_text().strip()
    if len(arguments) > ARGUMENTS_MOST:
        stop(f'the boot arguments are {len(arguments)} bytes, more than {ARGUMENTS_MOST}')
    identity = image.identity_blob(there(given.ios / 'DeviceTree.bin', 'device tree of the iPhone (darwin/tools/unpack.sh)'))

    out = given.out
    if out.exists() and any(out.iterdir()):
        stop(f'{out} is not empty')
    (out / 'boot').mkdir(parents=True, exist_ok=True)
    run = image.payload_pack([('kernel', kernel.read_bytes()), ('ramdisk', ramdisk.read_bytes()), ('identity', identity),
                              ('cmdline', arguments.encode() + b'\0')])
    if len(run) > PAYLOAD_MOST:
        stop(f'the kernel and the small image are {len(run) - PAYLOAD_MOST} bytes over what the loader takes')
    (out / 'boot/run.payload').write_bytes(run)
    with tempfile.TemporaryDirectory() as tmp:
        resident = Path(tmp) / 'loader.payload'
        resident.write_bytes(image.payload_pack([('loader.efi', loader.read_bytes()), ('identity', identity), ('usb', b'1\0')]))
        subprocess.run([sys.executable, str(ROOT / 'arch/arm64/boot/mkboot.py'), '--board', name, '-p', str(resident),
                        '-o', str(out / 'boot/loader.img')], check=True, stdout=subprocess.DEVNULL)
    # (4 GB: another name for the same file where the disk can, a copy where it cannot)
    try:
        os.link(system, out / 'boot/system.apfs')
    except OSError:
        shutil.copyfile(system, out / 'boot/system.apfs')
    product = board.get('boot', {}).get('fastboot_product', name)
    # (Windows PowerShell 5.1 takes a file without a byte order mark for the computer's own code page)
    script = (ROOT / 'scripts/ram-start.ps1').read_text(encoding='utf-8').replace('@PRODUCT@', product)
    (out / 'start.ps1').write_bytes(('\ufeff' + script).replace('\n', '\r\n').encode('utf-8'))
    (out / 'start.bat').write_bytes(b'@echo off\r\npowershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0start.ps1" %*\r\npause\r\n')
    (out / 'settings.txt').write_bytes(b'# Boot arguments of your own, one a line, NAME=VALUE: each takes the place of the one of that name.\r\n'
                                       b'# What there is: Documentation/boot-args.md. For 60 Hz, for example, without the first sign:\r\n'
                                       b'#alioth_panel=0\r\n')
    (out / 'bin').mkdir()
    for tool in TOOLS if given.platform_tools else ():
        shutil.copyfile(there(given.platform_tools / tool, 'tool of the Android SDK'), out / 'bin' / tool)
    with open(out / 'SHA256SUMS', 'w', newline='\n') as sums:
        for path in sorted((out / 'boot').iterdir()):
            digest = hashlib.sha256()
            with open(path, 'rb') as f:
                while piece := f.read(1 << 22):
                    digest.update(piece)
            sums.write(f'{digest.hexdigest()}  boot/{path.name}\n')
    print(f'{out}: {name}, {len(run) >> 20} MB of kernel and small image, {system.stat().st_size >> 20} MB of system image')
    if not given.platform_tools:
        print(f'  put adb.exe, fastboot.exe and their two DLLs into {out / "bin"} (Google\'s SDK Platform-Tools for Windows)')
    print('  yours alone: it holds Apple\'s files, this phone\'s firmware, and the network\'s passphrase when there is one')


if __name__ == '__main__':
    main()
