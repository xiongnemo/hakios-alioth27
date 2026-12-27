"""Stage this board's split SLPI image in a private, freshly built /hakios tree.

The supplied directory is the one prepared from this same handset. These
structural checks precede packing. Authentication belongs to the DSP loader.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct

BASE = 0x88C00000
RESERVED = 0x02F00000
REGISTRY_ROOTS = (
    'vendor/etc/sensors', 'mnt/vendor/persist/sensors',
    'sys/devices/soc0',
)


def check(test, reason):
    if not test:
        raise ValueError(reason)


def regular(path, size):
    check(not path.is_symlink() and path.is_file() and path.stat().st_size == size,
          'missing or wrong-sized SLPI input')


def image_files(src):
    mdt = src / 'slpi.mdt'
    check(not src.is_symlink() and src.is_dir() and not mdt.is_symlink() and mdt.is_file()
          and 52 <= mdt.stat().st_size <= 16384, 'no usable SLPI header')
    data = mdt.read_bytes()
    offset, = struct.unpack_from('<I', data, 28)
    stride, count = struct.unpack_from('<HH', data, 42)
    table = 52 + count * 32
    check(data[:7] == b'\x7fELF\x01\x01\x01' and offset == 52 and stride == 32
          and 3 <= count <= 48 and table <= len(data), 'invalid SLPI segment table')
    files, spans, hashes = [mdt], [], []
    relocatable = False
    for index in range(count):
        kind, file_offset, _, address, size, memory, flags, _ = struct.unpack_from('<8I', data, 52 + 32 * index)
        if (flags >> 24) & 7 == 2:
            check(file_offset in (table, (table + 4095) & ~4095), 'invalid split hash offset')
            hashes.append(size)
            continue
        if kind != 1:
            continue
        check(size <= memory and address + memory <= 0xffffffff, 'segment outside address space')
        if not memory:
            continue
        relocatable |= bool(flags & (1 << 27))
        spans.append((address, address + memory))
        # A zero-filled segment can have no file at all.
        if size:
            part = src / f'slpi.b{index:02d}'
            regular(part, size)
            files.append(part)
    check(spans and len(hashes) == 1 and hashes[0] > 0 and table + hashes[0] == len(data),
          'incomplete SLPI metadata')
    spans.sort()
    check(all(a[1] <= b[0] for a, b in zip(spans, spans[1:])), 'overlapping SLPI segments')
    base = spans[0][0] if relocatable else BASE
    span = (spans[-1][1] - base + 4095) & ~4095
    check(spans[0][0] >= base and 0 < span <= RESERVED, 'SLPI segments outside reservation')
    return files, len(spans), span


def registry_files(src):
    """Include only the handset's staged sensor tree, without following links."""
    results = []

    def visit(path):
        check(not path.is_symlink(), 'link in sensor files')
        if path.is_dir():
            for child in sorted(path.iterdir()):
                visit(child)
        else:
            check(path.is_file(), 'invalid sensor file')
            check(len(os.fsencode('fw/' + str(path.relative_to(src)))) < 200, 'sensor path too long')
            results.append(path)

    for name in REGISTRY_ROOTS:
        directory = src / 'sensors'
        for component in Path(name).parts:
            check(not directory.is_symlink(), 'link in sensor root')
            directory = directory / component
        check(not directory.is_symlink(), 'link in sensor root')
        if directory.exists():
            check(directory.is_dir(), 'invalid sensor root')
            visit(directory)
    check(results, 'empty sensor directory')
    return results


def catalog(src):
    """Encode only names accepted by the SLPI read service, in bytewise order."""
    records = []
    skipped = 0
    for path in registry_files(src):
        name = path.relative_to(src / 'sensors').as_posix()
        if not re.fullmatch(r'[0-9A-Za-z_./-]+', name) or '..' in name:
            skipped += 1
            continue
        key = name.encode('ascii') + b'\0'
        check(len(key) <= 188, 'sensor key too long')
        records.append((key, path))
    check(0 < len(records) <= 1024, 'sensor file count outside limits')
    result = bytearray(struct.pack('<8sI', b'SLPIFW01', len(records)))
    for key, path in sorted(records):
        size = path.stat().st_size
        check(len(result) + 5 + len(key) + size <= 8 * 1024 * 1024, 'sensor files exceed limit')
        result += struct.pack('<BI', len(key), size) + key
        with path.open('rb') as f:
            data = f.read(size + 1)
        check(len(data) == size, 'sensor file changed during packing')
        result += data
    if skipped:
        print(f'  SLPI omitted {skipped} names outside the registry protocol')
    return result, len(records)


def stage(src, dest, registry=False):
    files, segments, span = image_files(src)
    packed, count = catalog(src) if registry else (None, 0)
    check(not dest.is_symlink() and (not dest.exists() or dest.is_dir()), 'invalid staging root')
    if dest.exists():
        check(not any(p.name.lower().startswith('slpi.') or p.name.lower() == 'sensors'
                      for p in dest.iterdir()), 'refusing to mix two sensor inputs')
    dest.mkdir(parents=True, exist_ok=True)
    # The build tree is private. Neither this tree nor the finished image is a shareable kit.
    for path in files:
        target = dest / path.relative_to(src)
        target.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        with path.open('rb') as reader, target.open('xb') as writer:
            os.fchmod(writer.fileno(), 0o600)
            shutil.copyfileobj(reader, writer)
    if packed is not None:
        with (dest / 'slpi.registry').open('xb') as writer:
            os.fchmod(writer.fileno(), 0o600)
            writer.write(packed)
    return segments, span, count


def copy_base(src, dest):
    def skip(directory, names):
        return [n for n in names if n.lower().startswith('slpi.') or n.lower() in ('sensors', 'network')]
    shutil.copytree(src, dest, symlinks=True, ignore=skip)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('destination', type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--registry', action='store_true')
    mode.add_argument('--base', action='store_true')
    args = parser.parse_args()
    try:
        if args.base:
            copy_base(args.source, args.destination)
            return
        n, span, count = stage(args.source, args.destination, args.registry)
    except (OSError, ValueError, struct.error) as error:
        # Paths under the registry may contain handset-specific information.
        parser.error(str(error) if isinstance(error, ValueError) else 'could not stage SLPI files')
    print(f'  SLPI local image, {n} segments in {span} bytes, {count} sensor files')


if __name__ == '__main__':
    main()
