#!/usr/bin/env python3
"""Build local RAM-menu files. No USB, block devices, or flash commands."""
import argparse
import hashlib
import io
import os
from pathlib import Path
import struct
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


def command(text, seconds, epoch):
    args = text.split()
    require(30 <= seconds <= 3600 and 0 < epoch <= 0xffffffff, 'invalid return time or epoch')
    require(all(args.count(k) == 1 for k in ('bootcpu=7', 'a64emu_stats=1')), 'need the K40 bench line')
    deny = ('ufs', 'dsu_', 'root_apfs', 'var_', 'rd=', 'loader_return', 'epoch=', 'checkpoint=')
    require(not any(k.lstrip('-').startswith(deny) for k in args), 'non-RAM or conflicting boot argument')
    require(sum(k.lstrip('-').startswith('bootcpu=') for k in args) == 1, 'conflicting bootcpu')
    line = f'loader_return_after={seconds} epoch={epoch} ' + ' '.join(args)
    require(len(line) <= 780 and line.isascii() and line.isprintable(), 'bad boot line or longer than 780')
    return line.encode('ascii') + b'\0'


def build(a):
    a.out.mkdir(mode=0o700, parents=True, exist_ok=True)
    picker, child = a.efi / 'pick.efi', a.efi / 'loader.efi'
    for path in (picker, child, a.bootpart):
        check_pe(path)
    require(b'bootpart: v1' in a.bootpart.read_bytes(), 'need the original bootpart loader')
    require(b'darwin27_gsi' in child.read_bytes() and b'iOS 27: darwin27_gsi' in child.read_bytes(),
            'wrong 27 loader, use build-pick.sh')
    line = command((a.parts / 'cmdline.txt').read_text('ascii'), a.seconds, a.epoch)
    kernel, root = a.parts / 'mach.development.bcm2837', a.parts / 'root26-darwin.apfs'
    ident = (a.parts / 'identity.bin').read_bytes()
    require(len(ident) >= 72 and ident[:12] == struct.pack('<4sII', b'IDNT', 1, len(ident)), 'bad identity')
    with kernel.open('rb') as f:
        require(f.read(4) == b'\xcf\xfa\xed\xfe', 'wrong kernel')
    with root.open('rb') as f:
        f.seek(32)
        require(f.read(16) == struct.pack('<4sIQ', b'NXSB', BLOCK, root.stat().st_size // BLOCK)
                and root.stat().st_size % BLOCK == 0, 'wrong RAM root')
    slot = io.BytesIO()
    emit_xnup(slot, [('loader.efi', picker), ('ios16.efi', a.bootpart), ('bundle', b'boot_a 4000000\0')])
    fd, shim, dtb = ((a.uefi / file).read_bytes() for file in mkboot.UEFI_FILES)
    boot = mkboot.pack(shim, fd, dtb, slot.getvalue(), mkboot.uefi_board('alioth')[1])
    with (a.out / (LABEL + '.tmp')).open('w+b') as f:
        f.write(bytes(BLOCK))
        n = emit_xnup(f, [('loader.efi', child), ('kernel', kernel), ('ramdisk', root),
                          ('identity', ident), ('cmdline', line)])
        f.seek(BLOCK)
        sha = digest(f, n)
        f.seek(0)
        f.write(struct.pack('<8sIIQ32s', b'HK27RAM1', 1, BLOCK, n, sha))
        f.truncate(ROOM)
    (a.out / 'boot.img.tmp').write_bytes(boot)
    hashes = []
    for name in ('boot.img', LABEL):
        tmp = a.out / (name + '.tmp')
        with tmp.open('rb') as f:
            hashes.append(f'{digest(f, tmp.stat().st_size).hex()}  {name}\n')
        tmp.replace(a.out / name)
    (a.out / 'SHA256SUMS').write_text(''.join(hashes), encoding='ascii')
    print(f'RAM menu {len(boot)} B, iOS 27 XNUP {n} B in {ROOM} B, return after {a.seconds}s')


def main():
    os.umask(0o077)
    p = argparse.ArgumentParser(description=__doc__)
    for key in ('efi', 'uefi', 'parts', 'bootpart', 'out'):
        p.add_argument('--' + key, required=True, type=Path)
    p.add_argument('--seconds', type=int, default=180)
    p.add_argument('--epoch', type=int, default=int(time.time()))
    try:
        build(p.parse_args())
    except (OSError, ValueError) as e:
        p.error(str(e))


if __name__ == '__main__':
    main()
