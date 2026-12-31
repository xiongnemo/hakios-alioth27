#!/usr/bin/env python3
"""Build local K40 menu files. No USB, block devices, or flash commands.

ram (default) uses the original timed bench line in PARTS/cmdline.txt.
persistent starts iOS 27 with its existing 48 GiB Data and no return timer.
rehearsal embeds a timed iOS 27 with RAM Data in boot.img. No Boot DSU
file is needed for it. All modes need the existing iOS 27 system image.
Keep the output private. It contains the phone's identity and firmware.
"""
import argparse
import hashlib
import io
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import time

import mkboot

MIB = 1 << 20
BLOCK = 4096
ROOM = 64 * MIB
LABEL = 'darwin27boot_gsi.bin'


def require(ok, why):
    if not ok:
        raise ValueError(why)


def emit_xnup(stream, entries):
    start = stream.tell()
    stream.write(bytes(8))
    for key, src in entries:
        n = len(src) if isinstance(src, bytes) else src.stat().st_size
        require(0 < n <= ROOM - BLOCK, f'bad size for {key}')
        stream.write(struct.pack('<16sII', key.encode(), n, 0))
        if isinstance(src, bytes):
            stream.write(src)
        else:
            pos = stream.tell()
            with src.open('rb') as f:
                while b := f.read(MIB):
                    stream.write(b)
            require(stream.tell() - pos == n, f'{key} changed while reading')
        stream.write(bytes(-n % 16))
    stream.write(bytes(24))
    end = stream.tell()
    require(end - start <= ROOM - BLOCK, 'XNUP does not fit the K40 reservation')
    stream.seek(start)
    stream.write(struct.pack('<4sI', b'XNUP', end - start - 8))
    stream.seek(end)
    return end - start


def digest(f, n):
    h = hashlib.sha256()
    while n:
        b = f.read(min(n, MIB))
        require(b, 'short file')
        n -= len(b)
        h.update(b)
    return h.digest()


def check_pe(path):
    with path.open('rb') as f:
        h = f.read(4096)
    require(len(h) >= 64 and h[:2] == b'MZ', f'{path.name}: missing DOS header')
    p, = struct.unpack_from('<I', h, 60)
    require(64 <= p <= len(h) - 96 and h[p:p + 6] == b'PE\0\0\x64\xaa'
            and h[p + 24:p + 26] == b'\x0b\x02' and h[p + 92:p + 94] == b'\x0a\0',
            f'{path.name}: not an arm64 EFI application')


def menu_picture(pe, picture=b''):
    """Patch just the blank data section of a private copy of the picker."""
    need = 20 + 32768
    require(len(pe) >= 64 and pe[:2] == b'MZ', 'invalid menu')
    header, = struct.unpack_from('<I', pe, 60)
    require(64 <= header <= len(pe) - 24 and pe[header:header+6] == b'PE\0\0\x64\xaa', 'bad menu PE')
    count, = struct.unpack_from('<H', pe, header + 6)
    optional, = struct.unpack_from('<H', pe, header + 20)
    table = header + 24 + optional
    require(0 < count <= 32 and table + 40 * count <= len(pe), 'bad section count')
    regions = []
    found = 0
    for i in range(count):
        pos = table + i * 40
        name, size, _, raw, off = struct.unpack_from('<8s4I', pe, pos)
        if raw:
            require(table + count * 40 <= off <= len(pe) - raw and
                    all(off + raw <= a or b <= off for a, b in regions), 'overlapping PE')
            regions.append((off, off + raw))
        if name == b'.picture':
            flags, = struct.unpack_from('<I', pe, pos + 36)
            require(not found and size == need and raw >= need and flags & 0x20000060 == 0x40 and
                    pe[off:off+8] == b'HKPICT01' and not any(pe[off+8:off+raw]), 'invalid picture slot')
            found = off
    require(found, 'rebuild menu with a picture section')
    if picture:
        require(8 < len(picture) <= need - 12, 'invalid RLE length')
        w, h, n = struct.unpack_from('<HHI', picture)
        require(0 < w <= 240 and 0 < h <= 240 and len(picture) == n + 8 and
                any(r >> 4 for r in picture[8:]) and sum((r & 15) + 1 for r in picture[8:]) == w*h,
                'invalid RLE data')
    return pe[:found+8] + struct.pack('<I', 1) + picture + pe[found+12+len(picture):]



def boot_line(args, seconds, epoch, persistent=False):
    require((seconds == 0 if persistent else 30 <= seconds <= 3600) and 0 < epoch <= 0xffffffff,
            'invalid return time or epoch')
    require(args.count('bootcpu=7') == 1, 'need bootcpu=7')
    deny = ('ufs', 'dsu_', 'root_apfs', 'var_', 'rd=', 'loader_return', 'epoch=', 'checkpoint=',
            'apfs_', 'rootdev', 'root-dmg')
    require(not any(k.lstrip('-').startswith(deny) or 'loader_return_after=' in k or
                    'system_gsi' in k or 'userdata_gsi' in k for k in args), 'conflicting boot argument')
    require(sum(k.lstrip('-').startswith('bootcpu') for k in args) == 1, 'conflicting bootcpu')
    data = 'ufs=2 dsu_data=darwin27data_gsi ' if persistent else ''
    # init trusts epoch= as a fresh measurement and replaces db/rtc-offset.
    # A resident bundle must reuse the calibration from a host-assisted boot.
    clock = '' if persistent else f'epoch={epoch} '
    line = f'loader_return_after={seconds} ' + clock + data + ' '.join(args)
    require(len(line) <= 780 and line.isascii() and line.isprintable(), 'bad boot line or longer than 780')
    return line.encode('ascii') + b'\0'


def command(text, seconds, epoch):
    args = text.split()
    require(args.count('a64emu_stats=1') == 1, 'need the K40 bench line')
    return boot_line(args, seconds, epoch)


def wifi_address(path):
    # A private wifi-mac file or a previous local cmdline. Never pass
    # through other words from a bench run or print the address.
    require(path and path.is_file(), 'need --wifi-mac FILE for the K40 radio')
    words = path.read_text('ascii').split()
    values = [w[9:] for w in words if w.startswith('wifi_mac=')]
    if not values and len(words) == 1:
        values = words
    require(len(values) == 1 and re.fullmatch(r'(?:[\da-fA-F]{2}:){5}[\da-fA-F]{2}', values[0]),
            'need one Wi-Fi station address')
    mac = bytes.fromhex(values[0].replace(':', ''))
    require(any(mac) and not mac[0] & 1, 'invalid Wi-Fi station address')
    return values[0]


def menu_line(a):
    if a.mode == 'ram':
        require(not a.wifi_mac, 'RAM bench mode takes its arguments from cmdline.txt')
        return command((a.parts / 'cmdline.txt').read_text('ascii'), a.seconds, a.epoch)

    # mkboot puts the repository's tools directory on sys.path. Use the
    # same board and daily defaults as scripts/ram-package.py, independent
    # of whatever diagnostic flags happen to be in PARTS/cmdline.txt.
    import image
    config = mkboot.REPO / 'arch/arm64/configs/alioth_defconfig'
    args = image.boot_arguments(image.board_of('alioth')[1], str(config)).split()
    # The child applies its own board defaults once to the completed XNU line.
    args += ['wifi_mac=' + wifi_address(a.wifi_mac)]
    if a.mode == 'persistent' and not getattr(a, 'no_boot_logo', False):
        args = [word for word in args if word != '-v'] + ['boot_logo=1']
    require(len({w.partition('=')[0] for w in args}) == len(args), 'duplicate K40 argument')
    require({'fb_alioth_flip=2', 'fb_alioth_native=1', 'fb_swap_guard=2', 'wifi=1', 'bt=2', 'sound=4', 'sensors=1'} <= set(args),
            'need the K40 display, radio, audio and sensor profile')
    return boot_line(args, a.seconds, a.epoch, a.mode == 'persistent')


def check_manual_root(root):
    # A kernel trial image can contain real finger injections in rc.jobs.
    # Accept only the passive stock stanza, never a tour or a diagnostic.
    reader = mkboot.REPO / 'tools/apfs/apfs.py'
    jobs = subprocess.run([sys.executable, '-IB', reader, 'cat', root, '/etc/rc.jobs', '-v', 'hakios'],
                          capture_output=True)
    permitted = {b'/hakios/bin/var_store watch &', b'/var/jb/bin/sh /var/jb/prep.sh &',
                 b'/hakios/bin/xtra_fetch >> /var/xtra.log &'}
    require(not jobs.returncode and all(line.strip() in permitted for line in jobs.stdout.split(b'\n')
                                        if line.strip() and not line.lstrip().startswith(b'#')),
            'expected a manual root, unexpected rc.jobs command')


def check_data_init(root):
    # Check /sbin/init itself, including on a compressed small root.
    reader = mkboot.REPO / 'tools/apfs/apfs.py'
    init = subprocess.run([sys.executable, '-IB', reader, 'cat', root, '/sbin/init', '-v', 'hakios'],
                          capture_output=True)
    require(not init.returncode and b'/dev/rufs_darwin27_data' in init.stdout and
            b'dsu-data: mounted ' in init.stdout, 'need a small root with iOS 27 Data support')


def build(a, tmp):
    picker, child = a.efi / 'pick.efi', a.efi / 'loader.efi'
    for path in (picker, child, a.bootpart):
        check_pe(path)
    require(b'bootpart: v1' in a.bootpart.read_bytes(), 'need the original bootpart loader')
    child_bytes = child.read_bytes()
    require(b'iOS 27: darwin27_gsi' in child_bytes, 'wrong 27 loader, use build-pick.sh')
    if a.mode != 'ram':
        require(b'ios27.ram' in picker.read_bytes() and b'Data handoff changed or unavailable' in child_bytes,
                'rebuild both picker and child with build-pick.sh')
    line = menu_line(a)
    logo = a.mode == 'persistent' and not a.no_boot_logo
    require(not a.boot_picture or logo, 'a private picture requires a persistent picture boot')
    picker_entry = picker
    if logo:
        picture = b''
        if a.boot_picture:
            require(8 < a.boot_picture.stat().st_size <= 32776, 'invalid private image size')
            picture = a.boot_picture.read_bytes()
        picker_entry = menu_picture(picker.read_bytes(), picture)
    path = a.kernel or a.parts / 'mach.development.bcm2837'
    require(path.is_file() and 32 <= path.stat().st_size <= ROOM - BLOCK, 'bad kernel size')
    kernel = path.read_bytes()
    require(kernel[:4] == b'\xcf\xfa\xed\xfe', 'wrong kernel')
    if a.kernel_sha256 is not None:
        require(hashlib.sha256(kernel).hexdigest() == a.kernel_sha256.lower(), 'kernel SHA-256 mismatch')
    if logo:
        require(b'XNULIVE6' in kernel and b'boot-logo: armed' in kernel,
                'need a matching kernel for picture startup, or use --no-boot-logo')
    root = a.parts / 'root26-darwin.apfs'
    ident = (a.parts / 'identity.bin').read_bytes()
    require(len(ident) >= 72 and ident[:12] == struct.pack('<4sII', b'IDNT', 1, len(ident)), 'bad identity')
    with root.open('rb') as f:
        f.seek(32)
        require(f.read(16) == struct.pack('<4sIQ', b'NXSB', BLOCK, root.stat().st_size // BLOCK)
                and root.stat().st_size % BLOCK == 0, 'wrong RAM root')
    if a.mode != 'ram':
        check_manual_root(root)
    if a.mode == 'persistent':
        require(b'darwin27data_gsi' in kernel and b'ufs_darwin27_data' in kernel,
                'need a kernel with iOS 27 Data support')
        check_data_init(root)
    outer = [('loader.efi', picker_entry), ('ios16.efi', a.bootpart), ('bundle', b'boot_a 4000000\0')]
    with (tmp / LABEL).open('w+b') as f:
        f.write(bytes(BLOCK))
        n = emit_xnup(f, [('loader.efi', child_bytes), ('kernel', kernel), ('ramdisk', root),
                          ('identity', ident), ('cmdline', line)])
        f.seek(BLOCK)
        sha = digest(f, n)
        f.seek(0)
        f.write(struct.pack('<8sIIQ32s', b'HK27RAM1', 1, BLOCK, n, sha))
        if a.mode == 'rehearsal':
            # Hash, exact length and payload as on disk, without the zero
            # tail. The entire outer XNUP must fit the same reservation.
            f.seek(0)
            outer.append(('ios27.ram', f.read(BLOCK + n)))
        f.truncate(ROOM)

    slot = io.BytesIO()
    emit_xnup(slot, outer)
    fd, shim, dtb = ((a.uefi / file).read_bytes() for file in mkboot.UEFI_FILES)
    boot = mkboot.pack(shim, fd, dtb, slot.getvalue(), mkboot.uefi_board('alioth')[1])
    require(len(boot) <= 96 * MIB, 'boot.img exceeds the K40 host limit')
    (tmp / 'boot.img').write_bytes(boot)
    hashes = []
    for name in ('boot.img', LABEL):
        path = tmp / name
        with path.open('rb') as f:
            hashes.append(f'{digest(f, path.stat().st_size).hex()}  {name}\n')
    (tmp / 'SHA256SUMS').write_bytes(''.join(hashes).encode('ascii'))
    for name in ('boot.img', LABEL, 'SHA256SUMS'):
        (tmp / name).replace(a.out / name)
    timer = f'return after {a.seconds}s' if a.seconds else '48 GiB Data, no timer'
    print(f'{a.mode} menu {len(boot)} B, iOS 27 XNUP {n} B in {ROOM} B, {timer}')


def main():
    os.umask(0o077)
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for key in ('efi', 'uefi', 'parts', 'bootpart', 'out'):
        p.add_argument('--' + key, required=True, type=Path)
    p.add_argument('--mode', choices=('ram', 'persistent', 'rehearsal'), default='ram')
    p.add_argument('--kernel', type=Path, help='override PARTS/mach.development.bcm2837')
    p.add_argument('--kernel-sha256', metavar='HEX', help='require this SHA-256 of the packaged kernel')
    p.add_argument('--wifi-mac', type=Path, help='private address file or local cmdline for persistent/rehearsal')
    p.add_argument('--boot-picture', type=Path, help='optional private RLE data for a persistent menu')
    p.add_argument('--no-boot-logo', action='store_true', help='keep firmware text on a persistent boot')
    p.add_argument('--seconds', type=int, help='30..3600 seconds (default 180), persistent only accepts 0')
    p.add_argument('--epoch', type=int, default=int(time.time()))
    a = p.parse_args()
    if a.seconds is None:
        a.seconds = 0 if a.mode == 'persistent' else 180
    try:
        a.out.mkdir(mode=0o700, parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=a.out) as tmp:
            build(a, Path(tmp))
    except (OSError, ValueError) as e:
        p.error(str(e))


if __name__ == '__main__':
    main()
