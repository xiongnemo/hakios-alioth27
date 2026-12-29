#!/usr/bin/env python3
"""Compile the actual ramfs page paths with a small, bounded pair of VM maps."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


HERE = Path(__file__).resolve().parent


def paths(src):
    """No host conditional in the filesystem. Include each body, never a rewritten policy."""
    def part(start, end):
        i = src.index(start)
        return src[i:src.index(end, i)]

    yield part('#define RAMFS_SLAB_PAGES', 'static LCK_MTX_DECLARE(ramfs_slab_lock')
    yield part('static struct ramfs_slab **ramfs_slabs;', 'extern bool hakios_vm_privileged')
    yield part('static _Atomic vm_map_t ramfs_map;', '\n/* IOKit')
    yield part('static kern_return_t\nramfs_iokit_map(', '/*\n * A file\'s table of its pages')
    for fn in ('ramfs_zeros', 'ramfs_store', 'ramfs_fetch', 'ramfs_copy_pages', 'ramfs_write', 'ramfs_pageout'):
        i = src.index('\n' + fn + '(')
        yield src[src.rindex('\nstatic ', 0, i):src.index('\n}', i)+2]


class Guard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        work = Path(tmp.name)
        code = (HERE.parent/'fs/ramfs/ramfs.c').read_text()
        (work/'pages.inc').write_text('\n'.join(paths(code)))
        cls.exe = work/'model'
        subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-Wall', '-Werror',
                        '-I', str(work), str(HERE/'ramfs_guard_host.c'), '-o', str(cls.exe)], check=True)

    def scenario(self, name):
        subprocess.run([self.exe, name], cwd=self.exe.parent, check=True, timeout=10)

    def test_legacy_starves_pagein(self):
        self.scenario('old')

    def test_short_write_keeps_pagein(self):
        self.scenario('guard')

    def test_last_claim_and_unmap(self):
        self.scenario('race')

    def test_failed_allocations_return_claim(self):
        self.scenario('allocation')

    def test_full_dirty_page_retries(self):
        self.scenario('pager')

    def test_mounted_headroom(self):
        self.scenario('room')

    def test_cap_and_no_map(self):
        self.scenario('limit')


if __name__ == '__main__':
    unittest.main()
