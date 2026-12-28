#!/usr/bin/env python3
"""Prepare a single private RAM-boot fixture. Never edit or sign an app."""
import argparse
import hashlib
from pathlib import Path
import plistlib
import stat
import tarfile
import zipfile

# A package is selected on the build host, never by a request to the phone.
CASES = {
    'SystemCheck': ('com.anzupop.ios.systemcheck', '79', 1),
    'TrollStore': ('com.opa334.TrollStore', '2.1.1', 2),
}
LIMIT = 16 * 1024 * 1024


def contents(path):
    """No archive member is ever extracted onto the build host."""
    if path.is_symlink():
        raise ValueError('link at root')
    if path.is_dir():
        for f in sorted(path.rglob('*')):
            if f.is_symlink() or not (f.is_file() or f.is_dir()):
                raise ValueError('link or special file')
            yield f.relative_to(path.parent).as_posix(), f.is_dir(), f.stat().st_size, f.stat().st_mode, f.read_bytes
    elif path.suffix == '.tar':
        with path.open('rb') as source:
            compressed = source.read(2) == b'\x1f\x8b'
        with tarfile.open(path, mode='r:gz' if compressed else 'r:') as tar:
            for m in tar:
                if not (m.isfile() or m.isdir()):
                    raise ValueError('link or special member')
                yield m.name, m.isdir(), m.size, m.mode, lambda: tar.extractfile(m).read()
    elif path.suffix == '.ipa':
        with zipfile.ZipFile(path) as ipa:
            for z in ipa.infolist():
                if z.orig_filename != z.filename or not z.filename.startswith('Payload/'):
                    raise ValueError('only Payload supported')
                if z.filename == 'Payload/' and z.is_dir():
                    continue
                mode = z.external_attr >> 16
                if stat.S_IFMT(mode) not in (0, stat.S_IFDIR if z.is_dir() else stat.S_IFREG):
                    raise ValueError('link or special entry')
                yield z.filename[8:], z.is_dir(), z.file_size, mode, lambda: ipa.read(z)
    else:
        raise ValueError('expected an app directory, tar or IPA')


def prepare(path, out, header):
    if not path.is_dir() and path.stat().st_size > LIMIT:
        raise ValueError('input too large')
    if out.exists() or header.exists() or out.is_symlink() or header.is_symlink():
        raise ValueError('use fresh output files')
    files = {}
    total = 0
    seen = set()
    app = None
    for name, folder, size, mode, read in contents(path):
        if folder and name.endswith('/'):
            name = name[:-1]
        parts = name.split('/')
        if (any(s in ('', '.', '..') for s in parts) or '\\' in name or not name.isascii()
                or not name.isprintable() or len(name) > 512 or name.casefold() in seen):
            raise ValueError('ambiguous member')
        seen.add(name.casefold())
        if len(seen) > 512 or not parts[0].endswith('.app'):
            raise ValueError('not a small application')
        if app is None:
            app = parts[0][:-4]
        if app not in CASES or parts[0] != app + '.app':
            raise ValueError('unexpected application')
        if folder:
            continue
        total += size
        if size < 0 or total > LIMIT or len(parts) < 2:
            raise ValueError('invalid member')
        data = read()
        if len(data) != size:
            raise ValueError('short member')
        files[name] = (mode, data)
    if not files:
        raise ValueError('empty application')
    identifier, version, test = CASES[app]
    info = plistlib.loads(files[app+'.app/Info.plist'][1])
    if (info.get('CFBundleIdentifier') != identifier or info.get('CFBundleVersion') != version
            or info.get('CFBundleExecutable') != app or info.get('CFBundlePackageType') != 'APPL'
            or 'iPhoneOS' not in info.get('CFBundleSupportedPlatforms', [])):
        raise ValueError('wrong identity, version or platform')
    mode, binary = files[app+'.app/'+app]
    if not mode & 0o111 or not binary.startswith(b'\xcf\xfa\xed\xfe'):
        raise ValueError('missing 64-bit executable')
    if path.suffix == '.ipa' and not path.is_dir():
        data = path.read_bytes()
        with out.open('xb') as f:
            f.write(data)
    else:
        with zipfile.ZipFile(out, 'x') as archive:
            for name, (mode, data) in sorted(files.items()):
                z = zipfile.ZipInfo('Payload/'+name)
                z.create_system = 3
                z.external_attr = (stat.S_IFREG | (mode & 0o777)) << 16
                archive.writestr(z, data, compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(out) as ipa:
        if (len(ipa.infolist()) > 513 or
                any(ipa.read('Payload/'+name) != data for name, (_, data) in files.items())):
            raise ValueError('payload changed')
    if out.stat().st_size > LIMIT:
        raise ValueError('IPA too large')
    digest = hashlib.sha256(out.read_bytes()).digest()
    with header.open('x') as f:
        f.write(f'#define IPA_CASE {test}\n#define IPA_ID @"{identifier}"\n')
        f.write(f'#define IPA_VERSION @"{version}"\n#define IPA_SIZE {out.stat().st_size}\n')
        f.write('static const unsigned char ipa_digest[32] = {' + ','.join(map(str, digest)) + '};\n')
    print(f'ipainstall: case={test} version={version} files={len(files)} bytes={out.stat().st_size} source verified')


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    for key in ('source', 'output', 'header'):
        cli.add_argument(key, type=Path)
    args = cli.parse_args()
    prepare(args.source, args.output, args.header)
