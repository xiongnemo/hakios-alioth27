#!/usr/bin/env python3
"""mkvarapfs.py OUT [BLOCKS] [MKAPFS]: the empty data volume of iOS, as the blocks init writes the first time.

An APFS container of BLOCKS blocks of 4096 (default 2097147: darwin from block 3145728 to its end, what the kernel gives
out as /dev/rufs_darwin_var -- board/ufs.c, UFS_VAR_FIRST) with one volume, "Data", case-sensitive as iOS's
are, made by apfsprogs' mkapfs in a sparse file; what mkapfs wrote of it (the file's data, not its holes: 79 blocks for
8 GiB) goes into OUT:

    "HKVAPFS1"  u32 version 1, u32 block size, u64 container blocks, u32 runs, u32 0, u64 FNV-1a of what follows
    runs:       u64 first block, u64 blocks; then every run's bytes, in order

init/init.c (var_apfs=1) writes them into /dev/rufs_darwin_var when its block 0 is no container yet.

mkvarapfs.py --dsu OUT {256,49152} takes MiB. Build an empty Data volume directly
in memory without any full-size image, sparse-file support or external formatter.
"""
import errno
import os
import stat
import struct
import subprocess
import sys
import tempfile

BS = 4096


def fnv(data, h=0xcbf29ce484222325):
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


def dsu_template(mib):
    if mib not in (256, 49152):
        raise ValueError("DSU template size must be 256 or 49152 MiB")
    import mkapfs

    blocks = mib * (1024 * 1024 // BS)
    root = mkapfs.Node('', stat.S_IFDIR | 0o755)
    volume = mkapfs.Volume(0, 'Data', root, False, 1683900000 * 1000000000)
    volume.collect()
    container = mkapfs.Container([volume], 0, os.urandom(16).hex())
    if container._layout(blocks) >= blocks:
        raise ValueError("the empty volume does not fit")
    data, free = container.metadata()
    if not free or volume.extents:
        raise ValueError("expected an empty volume with space for files")

    # gsid initializes only block zero. A stale NXSB anywhere in the descriptor
    # ring could otherwise cause recovery to select a checkpoint from an old use.
    for block in range(container.desc_base, container.desc_base + container.desc_blocks):
        data.setdefault(block, bytes(BS))
    runs = []
    for first, payload in sorted(data.items()):
        count, remainder = divmod(len(payload), BS)
        if remainder or not count or not 0 <= first <= blocks - count:
            raise ValueError("invalid template block")
        if runs and first < sum(runs[-1]):
            raise ValueError("overlapping template blocks")
        if runs and first == sum(runs[-1]):
            runs[-1][1] += count
        else:
            runs.append([first, count])
    return blocks, runs, b''.join(data[b] for b in sorted(data))


def main():
    if sys.argv[1:2] == ['--dsu']:
        if len(sys.argv) != 4 or sys.argv[3] not in ('256', '49152'):
            sys.exit("usage: mkvarapfs.py --dsu OUT {256,49152}")
        blocks, runs, payload = dsu_template(int(sys.argv[3]))
        write_template(sys.argv[2], blocks, runs, payload)
        return
    out = sys.argv[1]
    blocks = int(sys.argv[2]) if len(sys.argv) > 2 else 2097147
    mkapfs = sys.argv[3] if len(sys.argv) > 3 else os.path.expanduser('~/hakios/apfsprogs/mkapfs/mkapfs')
    with tempfile.TemporaryDirectory() as tmp:
        img = os.path.join(tmp, 'data.img')
        with open(img, 'wb') as f:
            f.truncate(blocks * BS)
        subprocess.run([mkapfs, '-s', '-L', 'Data', img], check=True, stdout=subprocess.DEVNULL)
        fd = os.open(img, os.O_RDONLY)
        runs, at, size = [], 0, blocks * BS
        while at < size:
            try:
                d = os.lseek(fd, at, os.SEEK_DATA)
            except OSError as e:
                if e.errno == errno.EINVAL:         # (WSL 1. The blocks that are not zero are not the answer: mkapfs also
                    print('mkvarapfs: this file system does not say where a file has data (WSL 1): no template', file=sys.stderr)
                    sys.exit(3)                     # writes zeroed ones, which a volume made over old data needs)
                break
            h = os.lseek(fd, d, os.SEEK_HOLE)
            d0, h0 = d // BS * BS, (h + BS - 1) // BS * BS
            runs.append((d0 // BS, (h0 - d0) // BS))
            at = h0
        payload = b''.join(os.pread(fd, n * BS, s * BS) for s, n in runs)
        os.close(fd)
    write_template(out, blocks, runs, payload)


def write_template(out, blocks, runs, payload):
    body = b''.join(struct.pack('<QQ', s, n) for s, n in runs) + payload
    if not runs or runs[0][0] != 0:
        sys.exit('mkvarapfs: mkapfs wrote no superblock at block 0')
    head = b'HKVAPFS1' + struct.pack('<IIQIIQ', 1, BS, blocks, len(runs), 0, fnv(body))
    with open(out, 'wb') as f:
        f.write(head + body)
    print('mkvarapfs: %s: %d blocks, %d runs, %d blocks written (%d bytes)' % (out, blocks, len(runs),
          sum(n for _, n in runs), len(head) + len(body)))


if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
    main()
