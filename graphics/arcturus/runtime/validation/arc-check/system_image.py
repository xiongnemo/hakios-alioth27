#!/usr/bin/env python3
"""Add a small, locally built test app to a fresh copy of a mkapfs.py System image."""

import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
TOOLS = ROOT / 'tools' / 'apfs'
SRC = ROOT / 'fs' / 'apfs'
BLOCK = 4096


def compile_writer(work):
    """Build the same APFS sources as tools/apfs/build-wtest.sh, with our own main."""
    writer = work / 'app_blocks'
    obj = work / 'deflate.o'
    cc = ['cc', '-std=c11', '-O2']
    subprocess.run(cc + ['-I', TOOLS / 'host-shim', '-c', SRC / 'apfs_deflate.c', '-o', obj], check=True)
    sources = [SRC / f'apfs_{part}.c' for part in ('node', 'w', 'bt', 'fsw', 'lib', 'zbitmap')]
    subprocess.run(cc + ['-D_DEFAULT_SOURCE', '-Wall', '-Wextra', '-Wno-unused-parameter', '-I', SRC,
                         '-I', TOOLS, '-o', writer, HERE / 'app_blocks.c', *sources, obj, '-lz', '-lcrypto',
                         '-pthread'], check=True)
    return writer


def inspect_bundle(app):
    if app.is_symlink() or not app.is_dir() or app.suffix != '.app':
        raise ValueError('expected a local .app directory')
    files = {}
    for path in app.rglob('*'):
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise ValueError(f'unsupported bundle entry {path.name}')
        if path.is_file():
            files[path.relative_to(app)] = path.stat()
    size = sum(st.st_size for st in files.values())
    if size > 1024 * 1024:
        raise ValueError('use the full image build for apps larger than 1 MiB')
    info = plistlib.loads((app / 'Info.plist').read_bytes())
    ident = info.get('CFBundleIdentifier', '')
    exe = Path(info.get('CFBundleExecutable', ''))
    if info.get('CFBundlePackageType') != 'APPL' or not ident or ident.startswith('com.apple.'):
        raise ValueError('expected a test application with its own bundle identifier')
    if exe not in files or len(exe.parts) != 1 or not (files[exe].st_mode & 0o111):
        raise ValueError('missing bundle executable or execute permission')
    # Require a code directory. The tool never re-signs files or changes the target's signing policy.
    result = subprocess.run([os.getenv('LDID', 'ldid'), '-h', app / exe], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, check=True)
    if b'CodeDirectory ' not in result.stdout:
        raise ValueError('no CodeDirectory found in executable')
    return files


def make_changes(writer, image, app):
    result = subprocess.run([writer, app.name], cwd=app.parent, stdin=image, stdout=subprocess.PIPE, check=True)
    changes = {}
    size = os.fstat(image.fileno()).st_size
    for off, data in struct.iter_unpack('=Q4096s', result.stdout):
        if off % BLOCK or off + BLOCK > size:
            raise ValueError('invalid APFS block offset')
        changes[off] = data
    if 0 not in changes or changes[0][32:36] != b'NXSB':
        raise ValueError('missing committed superblock')
    return changes


def check_image(path, app, files):
    subprocess.run(['apfsck', '-cw', path], check=True)
    spec = importlib.util.spec_from_file_location('apfs', TOOLS / 'apfs.py')
    apfs = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(apfs)
    image = apfs.Container(str(path))
    try:
        vol = apfs.pick_volume(image, 'System')
        for item, st in files.items():
            where = f'/Applications/{app.name}/{item.as_posix()}'
            entry = vol.lookup(where)
            if not entry:
                raise ValueError(f'missing {where} after commit')
            inode = vol.inode(entry[0])
            if (inode.contents() != (app / item).read_bytes() or
                    bool(inode.mode & 0o111) != bool(st.st_mode & 0o111)):
                raise ValueError(f'{where} failed readback')
    finally:
        image.close()


def merged_blocks(base, size, changes):
    base.seek(0)
    offsets = sorted(changes, reverse=True)
    pos = 0
    while pos < size:
        length = min(4 * 1024**2, size - pos)
        chunk = bytearray(base.read(length))
        if len(chunk) != length:
            raise ValueError('short input')
        while offsets and offsets[-1] < pos + length:
            offset = offsets.pop()
            chunk[offset-pos:offset-pos+BLOCK] = changes[offset]
        yield chunk
        pos += length


def stage(writer, source, app, output, predict=False):
    files = inspect_bundle(app)
    if not source.is_file() or not 0 < source.stat().st_size < 2**32:
        raise ValueError('expected a regular test image under 4 GiB')
    if output is not None and os.path.lexists(output):
        raise ValueError(f'refusing to replace {output}')
    with source.open('rb') as base:
        before = os.fstat(base.fileno())
        changes = make_changes(writer, base, app)
        print(f'{app.name}: {len(changes)} changed blocks, {before.st_size} bytes in the image')
        if output is None:
            if predict:
                digest = hashlib.sha256()
                for chunk in merged_blocks(base, before.st_size, changes):
                    digest.update(chunk)
                if os.fstat(base.fileno()).st_mtime_ns != before.st_mtime_ns:
                    raise ValueError('source changed during digest')
                print(f'{digest.hexdigest()}  expected image')
                return digest.hexdigest()
            print('dry run, no new image')
            return
        if shutil.disk_usage(output.parent).free < before.st_size:
            raise ValueError('not enough space for the output image')
        # One sequential copy, merging only the changed blocks. The original is opened read-only.
        with tempfile.TemporaryDirectory(dir=output.parent) as directory:
            partial = Path(directory) / 'candidate.apfs'
            digest = hashlib.sha256()
            with partial.open('xb') as out:
                for chunk in merged_blocks(base, before.st_size, changes):
                    out.write(chunk)
                    digest.update(chunk)
            if os.fstat(base.fileno()).st_mtime_ns != before.st_mtime_ns:
                raise ValueError('source changed during copy')
            partial.chmod(0o600)
            check_image(partial, app, files)
            os.link(partial, output)  # same filesystem, fails atomically if the path already exists
            print(f'{digest.hexdigest()}  {output}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('system', type=Path)
    parser.add_argument('app', type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--predict', action='store_true', help='stream the expected SHA256 without storing the image')
    mode.add_argument('--output', type=Path, help='new path, omit to test space in APFS without making a copy')
    args = parser.parse_args()
    try:
        with tempfile.TemporaryDirectory() as directory:
            writer = compile_writer(Path(directory))
            stage(writer, args.system, args.app, args.output, args.predict)
    except (OSError, ValueError, subprocess.CalledProcessError, struct.error) as error:
        parser.exit(1, f'system_image: {error}\n')


if __name__ == '__main__':
    main()
