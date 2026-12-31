"""The parts of the Darwin image tool (darwin/tools/mkimage26.py) that need no IPSW: which files a pruned image
leaves out, which Mach-O files are arm64e and go through pacstrip, the trimming of string tables, and
where the stage0 it carries mounts the small image. And of the tools beside it: where they find pacstrip,
fips26.py run again over a cache it has already changed, aea.py's reading of an archive's metadata, which
nothing has authenticated when it is read, and the launchd jobs mkjobs.py writes for both image builders.

    python3 workbench/darwin_tools_test.py
"""
import importlib.util
import io
import re
import os
import plistlib
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]


def load(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'darwin/tools' / (name + '.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


mkimage26 = load('mkimage26')

ARM64, ARM64E = (0x0100000c, 0), (0x0100000c, 2)


def thin(cpu, path):
    path.write_bytes(struct.pack('<III', 0xfeedfacf, *cpu) + bytes(4096))


def fat(cpus, path, big=False):
    entries = b''.join(struct.pack('>ii', *cpu) + bytes(24 if big else 12) for cpu in cpus)
    path.write_bytes(struct.pack('>II', 0xcafebabf if big else 0xcafebabe, len(cpus)) + entries + bytes(64))


class ShaderSeed(unittest.TestCase):
    """Only synthetic module headers and mask bytes. No phone or SDK is needed."""
    generation = '34fedc01'
    stage = generation + '-' + 'a' * 32 + '.stage'
    kernel = generation + '-' + 'b' * 32 + '.kernel'
    fold = generation + '-fold-' + 'c' * 16 + '.stage'
    stage_data = struct.pack('<II', 0x53434d48, 0x06050002) + b'vs'
    kernel_data = struct.pack('<II', 0x4b434d48, 0x06050002) + b'cs'
    options = ('--seed-generation', generation.upper(), '--chip', '0x06050002')

    def setUp(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root)
        self.raw, self.out = root / 'out.bin', root / 'seed'

    @staticmethod
    def record(name, data):
        name = name.encode()
        return b'RWF1' + struct.pack('<IQ', len(name), len(data)) + name + data

    def unpack(self, records, *args):
        self.raw.write_bytes(b'RWOUT001' + records)
        return subprocess.run([sys.executable, str(ROOT / 'darwin/tools/bench-out.py'), str(self.raw),
                               str(self.out), *args], text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def test_explicit_generation_selects_both_cache_kinds_and_folds(self):
        keep = {self.stage: self.stage_data, self.kernel: self.kernel_data, self.fold: b'\x01\x00'}
        records = b''.join(self.record(name, data) for name, data in keep.items())
        records += self.record(self.stage, self.stage_data)  # identical duplicate
        for i in range(6):
            records += self.record('00000003-' + f'{i:032x}.stage', b'old')
        for unrelated in ('../' + self.stage, 'bad.stage', self.stage + '.tmp', self.fold.replace('fold', 'other')):
            records += self.record(unrelated, b'not a cache')
        result = self.unpack(records, *self.options)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('stage=1 kernel=1 fold=1', result.stdout)
        self.assertEqual({p.name: p.read_bytes() for p in self.out.iterdir()}, keep)

    def test_bad_headers_masks_conflicts_and_short_reads_reject_the_entire_seed(self):
        valid = self.record(self.stage, self.stage_data)
        for extra in (self.record(self.kernel, self.stage_data), self.record(self.stage, self.kernel_data),
                      self.record(self.kernel, struct.pack('<II', 0x4b434d48, 0x06030500) + b'cs'),
                      self.record(self.kernel, self.kernel_data[:8]), self.record(self.stage, self.stage_data + b'!'),
                      self.record(self.fold, b''), self.record(self.fold, b'\x02'), self.record(self.fold, bytes(257)),
                      valid[:-1], valid[:5], b'XXXX' + valid[4:]):
            with self.subTest(extra=extra[:80]):
                self.assertNotEqual(self.unpack(valid + extra, *self.options).returncode, 0)
                self.assertFalse(self.out.exists())

    def test_no_mixed_directory_or_unanchored_masks(self):
        valid = self.record(self.kernel, self.kernel_data)
        for args in (('--seed-generation', self.generation), ('--chip', '0x06050002'),
                     ('--seed-generation', '34fedc0', '--chip', '0x06050002'), (*self.options, '--stages')):
            self.assertNotEqual(self.unpack(valid, *args).returncode, 0)
        self.assertNotEqual(self.unpack(self.record(self.fold, b'\x01'), *self.options).returncode, 0)
        large = self.record(self.stage, self.stage_data + bytes(1 << 20))
        self.assertNotEqual(self.unpack(large, *self.options, '--max-mib', '1').returncode, 0)
        self.assertFalse(self.out.exists())
        self.assertEqual(self.unpack(valid, *self.options).returncode, 0)
        self.assertNotEqual(self.unpack(valid, *self.options).returncode, 0)
        self.assertEqual((self.out / self.kernel).read_bytes(), self.kernel_data)

    def test_merge_preserves_distinct_entries_and_counts_repeated_bytes_once(self):
        stage = self.stage_data + bytes(600000)
        first = self.record(self.stage, stage)
        more = self.raw.with_name('more.bin')
        more.write_bytes(b'RWOUT001' + first + self.record(self.fold, b'\x00\x01'))
        final = self.raw.with_name('final.bin')
        final.write_bytes(b'RWOUT001' + self.record(self.kernel, self.kernel_data))
        result = self.unpack(first, *self.options, '--merge-capture', str(more), '--merge-capture', str(final),
                             '--max-mib', '1')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('stage=1 kernel=1 fold=1', result.stdout)
        self.assertEqual({p.name: p.read_bytes() for p in self.out.iterdir()},
                         {self.stage: stage, self.fold: b'\x00\x01', self.kernel: self.kernel_data})

    def test_merge_failure_never_publishes_the_first_capture(self):
        first = self.record(self.stage, self.stage_data + bytes(600000))
        more = self.raw.with_name('more.bin')
        for records in (b'OTHER001', b'RWOUT001' + first[:-1],
                        b'RWOUT001' + self.record(self.stage, self.stage_data),
                        b'RWOUT001' + self.record(self.kernel, self.kernel_data + bytes(600000)),
                        b'RWOUT001' + self.record(self.kernel, struct.pack('<II', 0x4b434d48, 0x06030500) + b'cs'),
                        b'RWOUT001' + self.record('00000003-' + 'c' * 32 + '.stage', self.stage_data)):
            more.write_bytes(records)
            result = self.unpack(first, *self.options, '--merge-capture', str(more), '--max-mib', '1')
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(self.out.exists())
        self.assertNotEqual(self.unpack(first, '--merge-capture', str(more)).returncode, 0)
        self.assertFalse(self.out.exists())

    def harvest(self, records, count, size=None, marker=True, extra='', args=()):
        """A private capture uses RWF1 names and the compositor's normal generation."""
        self.raw.write_bytes(b'RWOUT001'+records)
        log = self.raw.with_name('run.log')
        log.write_text('ArcturusEngine[backboardd 36]: cache: chip=0x06050002 generation='+self.generation+'\n'
                       + ('ArcturusEngine[backboardd 36]: metal-recipe: private R1 sidecars for backboardd (cold writes only)\n' if marker else '')
                       + f'to_bench: /private/var/db/arcturus-engine-cache: so far {count} files, '
                       + f'{len(records) if size is None else size} bytes\n' + extra)
        return subprocess.run([sys.executable, '-IB', str(ROOT / 'graphics/arcturus/tools/seed-capture.py'),
                               str(self.raw), str(log), str(self.out), *args], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def test_recipe_raw_pairs_are_private_and_seed_excludes_them(self):
        files = {self.stage: self.stage_data, self.kernel: self.kernel_data, self.fold: b'\x01\x00',
                 self.stage+'.req': b'R1 S 24 17 0 0 0 1 2 2 1 0 3\n',
                 self.kernel+'.req': b'R1 K 12 28 0 0 1 0\n', self.fold+'.req': b'R1 F 24 17 0 0 2 2\n'}
        raw = b''.join(self.record(n, b) for n, b in files.items())
        raw += self.record(self.stage, files[self.stage]) + self.record(self.stage+'.req', files[self.stage+'.req'])
        result = self.harvest(raw, 8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('requests=3', result.stdout)
        self.assertIn('duplicates=2', result.stdout)
        self.assertEqual({p.name: p.read_bytes() for p in self.out.iterdir()}, files)
        if os.name == 'posix':
            self.assertEqual(self.out.stat().st_mode & 0o777, 0o700)
            self.assertTrue(all(p.stat().st_mode & 0o777 == 0o600 for p in self.out.iterdir()))
        self.out = self.out.with_name('private-cache-only')
        result = self.unpack(raw, *self.options)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual({p.name for p in self.out.iterdir()}, {self.stage, self.kernel, self.fold})

    def test_recipe_refuses_bad_pairs_wrong_logs_and_short_captures(self):
        one = self.record(self.stage, self.stage_data)
        req = self.record(self.stage+'.req', b'R1 S 2 3 0 0 0 1 0 0\n')
        a = one+req
        def bad(*args, **kwargs):
            result = self.harvest(*args, **kwargs)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertFalse(self.out.exists())

        bad(one, 1)
        bad(a[:-2], 2)
        bad(a, 3)
        bad(a, 2, size=len(a)+80)
        bad(a, 2, marker=False)
        bad(a, 2, args=('--generation', '11223344'))
        bad(a, 2, extra='to_bench: /dev/hakios-out is full\n')
        bad(a+self.record(self.stage, self.stage_data+b'!'), 3)
        bad(a+self.record(self.stage+'.req', b'R1 S 2 4 0 0 0 1 0 0\n'), 3)
        bad(a+self.record(self.kernel+'.req', b'R1 K 2 4 0 0 0 0\n'), 3)
        bad(a+self.record(self.kernel, self.stage_data), 3)
        bad(a+self.record(self.fold, b'\x02'), 3)
        bad(a+self.record('../'+self.stage, self.stage_data), 3)
        bad(a+self.record(self.fold,b'\x00')+self.record(self.fold+'.req', b'R1 F 2 3 0 0 2 2\n'), 4)
        for data in (b'R1 K 2 3 0 0 0 0\n', b'R1 F 2 3 0 0 1 2\n', b'R1 S 2 3 0 0 0 1 0 0',
                     b'R1 S 2 3 0 0 0 1 0 0\n\n', b'R1 S 2 3 0 0 0 1 1 1 1 0\n',
                     b'\x00', b'x'*65536+b'\n', b'R1 S 2 3 0 0 0 1 0 0\nillegal\n'):
            bad(one+self.record(self.stage+'.req', data), 2)

    def test_recipe_reports_a_missing_request_as_partial(self):
        raw = self.record(self.stage, self.stage_data) + self.record(self.stage+'.req', b'R1 S 2 3 0 0 0 1 0 0\n')
        raw += self.record(self.kernel, self.kernel_data)
        result = self.harvest(raw, 3)
        self.assertEqual(result.returncode, 3)
        self.assertIn('missing=1', result.stdout)
        self.assertTrue((self.out/self.kernel).exists())
        self.assertFalse((self.out/(self.kernel+'.req')).exists())
        self.assertNotEqual(self.harvest(raw, 3).returncode, 0)

    def test_wrong_loader_slot(self):
        self.raw.write_bytes(b'OTHER001')
        run = subprocess.run([sys.executable, str(ROOT / 'darwin/tools/bench-out.py'), str(self.raw),
                              str(self.out), *self.options], text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertNotEqual(run.returncode, 0)
        self.assertIn('expected RWOUT001', run.stderr)
        self.assertIn('oem sound', run.stderr)
        self.assertFalse(self.out.exists())

    def install(self, target):
        return subprocess.run(['bash', str(ROOT / 'darwin/userland/seed-cache.sh'), str(self.out), str(target)],
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def test_private_seed_is_readable_in_the_image_only(self):
        entries = {self.stage: self.stage_data, self.kernel: self.kernel_data, self.fold: bytes([0, 1])}
        result = self.unpack(b''.join(self.record(n, d) for n, d in entries.items()), *self.options)
        self.assertEqual(result.returncode, 0, result.stderr)
        for f in self.out.iterdir():
            f.chmod(0o600)
        (self.out / 'unrelated').write_bytes(b'ignored')
        target = self.out.parent / 'image cache'
        run = self.install(target)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn('3 compiled cache entries', run.stdout)
        self.assertEqual({f.name: f.read_bytes() for f in target.iterdir()}, entries)
        self.assertEqual(target.stat().st_mode & 0o777, 0o755)
        for f in target.iterdir():
            self.assertEqual(f.stat().st_mode & 0o777, 0o644)
            self.assertEqual((self.out / f.name).stat().st_mode & 0o777, 0o600)
        self.assertNotEqual(self.install(target).returncode, 0)  # refuse to mix with an old seed

    def test_missing_empty_and_symlinked_seeds(self):
        target = self.out.parent / 'image'
        self.assertEqual(self.install(target).returncode, 0)
        self.out.mkdir()
        self.assertEqual(self.install(target).returncode, 0)
        self.assertFalse(target.exists())
        (self.out / self.stage).symlink_to(self.raw)
        self.assertNotEqual(self.install(target).returncode, 0)
        self.assertFalse(target.exists())

    def test_legacy_extraction_and_stages(self):
        records = self.record('notes', b'text') + self.record(self.stage, b'old') + self.record(self.kernel, b'k')
        self.assertEqual(self.unpack(records, '--stages').returncode, 0)
        self.assertEqual([p.name for p in self.out.iterdir()], [self.stage])
        self.assertEqual((self.out / self.stage).read_bytes(), b'old')
        self.assertEqual(self.unpack(records + records[:-1]).returncode, 0)
        self.assertEqual((self.out / 'notes').read_bytes(), b'text')
        self.assertEqual((self.out / self.kernel).read_bytes(), b'k')


class Stage0(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)

    def stage0(self, strings):
        path = self.dir / 'stage0'
        path.write_bytes(struct.pack('<III', 0xfeedfacf, *ARM64) + bytes(64) + b'\x00'.join(strings) + b'\x00')
        return str(path)

    def test_the_mount_point_is_where_it_runs_init_from(self):
        self.assertEqual(mkimage26.stage0_root(self.stage0([b'apfs', b'/hakios/sbin/init', b'/dev/md1'])), 'hakios')
        # one built from a tree that still says another name: that name, which the system volume then links
        self.assertEqual(mkimage26.stage0_root(self.stage0([b'/older/sbin/init', b'/older'])), 'older')

    def test_without_one_it_is_the_image_root(self):
        self.assertEqual(mkimage26.stage0_root(str(self.dir / 'none')), mkimage26.IMAGE_ROOT)
        self.assertEqual(mkimage26.stage0_root(self.stage0([b'/bin/sh', b'/sbin/initx'])), mkimage26.IMAGE_ROOT)


class Arm64e(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)

    def test_a_thin_file_is_arm64e_by_its_subtype(self):
        thin(ARM64E, self.dir / 'e')
        thin(ARM64, self.dir / 'plain')
        thin((0x0100000c, 0x80000002), self.dir / 'e-with-caps')     # (the capability bits are not the subtype)
        self.assertTrue(mkimage26.is_arm64e_macho(self.dir / 'e'))
        self.assertFalse(mkimage26.is_arm64e_macho(self.dir / 'plain'))
        self.assertTrue(mkimage26.is_arm64e_macho(self.dir / 'e-with-caps'))

    def test_a_fat_file_is_arm64e_when_one_of_its_slices_is(self):
        fat([ARM64, ARM64E], self.dir / 'both')
        fat([ARM64], self.dir / 'one')
        fat([(7, 3), ARM64E], self.dir / 'big', big=True)
        self.assertTrue(mkimage26.is_arm64e_macho(self.dir / 'both'))
        self.assertFalse(mkimage26.is_arm64e_macho(self.dir / 'one'))
        self.assertTrue(mkimage26.is_arm64e_macho(self.dir / 'big'))

    def test_what_is_no_mach_o_is_not_one(self):
        # a Java class file: the fat magic, then its version where the count of slices would be
        (self.dir / 'A.class').write_bytes(struct.pack('>IHH', 0xcafebabe, 0, 52) + bytes(30))
        (self.dir / 'short').write_bytes(struct.pack('>II', 0xcafebabe, 4) + bytes(24))
        (self.dir / 'text').write_text('#!/bin/sh\necho hello, this is long enough to be read\n')
        (self.dir / 'tiny').write_bytes(b'\xcf\xfa\xed\xfe')
        for name in ('A.class', 'short', 'text', 'tiny', 'missing'):
            self.assertFalse(mkimage26.is_arm64e_macho(self.dir / name), name)


class LeaveOut(unittest.TestCase):
    """The board's own rules (--leave-out, darwin/tools/leave_out.py), on a made-up system of a few files."""

    def setUp(self):
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root)
        for name in ('Applications/Big.app/Big', 'private/var/staged_system_apps/Staged.app/Staged', 'usr/bin/tool',
                     'System/Library/Nets/one.hwx', 'System/Library/Nets/one.net', 'System/Library/Only/Big/scene'):
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'x' * 100)
        self.module = load('leave_out')

    def rules(self, text):
        return self.module.LeaveOut(text, str(self.root))

    def missed(self, rules, jobs=None):
        return rules.missed([(str(self.root), '/')], jobs)

    @staticmethod
    def macho(command, target):
        text = target.encode() + b'\0'
        body = struct.pack('<III', command, 12 + len(text), 12) + text
        return struct.pack('<IiiIIIII', 0xfeedfacf, *ARM64E, 2, 1, len(body), 0, 0) + body

    def test_what_the_rules_take(self):
        rules = self.rules('Big\nStaged.app  # an application a user may delete\nNone\n\npath:System/Library/Only/\next:.HWX\n')
        self.assertEqual(rules.absent, ['None'])
        for rel, rule in (('Applications/Big.app/Big', 'Big.app'), ('Applications/Staged.app/Staged', 'Staged.app'),
                          ('System/Library/Only/Big/scene', 'path:System/Library/Only'), ('System/Library/Nets/one.hwx', 'ext:.hwx'),
                          ('Applications/Bigger.app/x', None), ('System/Library/OnlyThis/x', None),
                          ('System/Library/Nets/one.net', None)):
            self.assertEqual(rules.rule(rel), rule, rel)
        self.assertTrue(rules.takes('Applications/Big.app/Big', self.root / 'Applications/Big.app/Big'))
        self.assertFalse(rules.takes('usr/bin/tool', self.root / 'usr/bin/tool'))
        self.assertEqual(rules.tally, {'Big.app': (1, 100)})
        self.assertEqual(self.missed(rules), [])

    def test_what_is_not_a_rule(self):
        for line in ('path:', 'path:/', 'path:System/../usr', 'ext:hwx', 'ext:.', 'Applications/Big', '..', 'name:Big'):
            with self.assertRaises(ValueError, msg=line):
                self.rules(line)

    def test_what_stays_and_needs_what_goes(self):
        rules = self.rules('Big\nStaged\npath:System/Library/Only\n')
        (self.root / 'usr/bin/tool').write_bytes(self.macho(0xc, '/System/Library/Only/Big/lib.dylib'))
        (self.root / 'usr/bin/run').write_bytes(self.macho(0x8000001c, '@executable_path/../../Applications/Big.app/Frameworks'))
        (self.root / 'usr/bin/link').symlink_to('/var/staged_system_apps/Staged.app/Staged')
        (self.root / 'usr/bin/unpacked').symlink_to(self.root / 'Applications/Big.app/Big')     # (the computer's path in it)
        (self.root / 'usr/bin/relative').symlink_to('../../Applications/Big.app')
        (self.root / 'Applications/Big.app/own').symlink_to('Big')                              # (goes as well)
        jobs = self.root / 'jobs'
        jobs.mkdir()
        for name, program in (('a', '/Applications/Staged.app/Staged'), ('b', '/usr/bin/tool')):
            with open(jobs / (name + '.plist'), 'wb') as f:
                plistlib.dump({'Label': name, 'ProgramArguments': [program]}, f)
        found = self.missed(rules, str(jobs))
        self.assertEqual(sorted(line.split(' ')[0] for line in found if not line.startswith('the job')),
                         ['/usr/bin/link', '/usr/bin/relative', '/usr/bin/run', '/usr/bin/tool', '/usr/bin/unpacked'])
        self.assertEqual([line for line in found if line.startswith('the job')], ['the job a.plist runs /Applications/Staged.app/Staged'])

    def test_the_lists_in_the_repository(self):
        for path in sorted((ROOT / 'arch/arm64/boot/dts').glob('*/ram-image.txt')):
            rules = self.rules(path.read_text())
            self.assertTrue(rules.absent and rules.paths, path)

class Pruned(unittest.TestCase):
    def test_what_a_pruned_image_leaves_out(self):
        for rel in ('Applications/Bridge.app/Bridge', 'Applications/CollectionsPosterApp.app/x',
                    'System/Library/Isp/fw.bin', 'System/Library/Fonts/AppFonts/a.ttf',
                    'System/Library/CoreImage/PortraitFilters.cifilter/x.metallib',
                    'System/Library/PrivateFrameworks/CameraEffectsKit.framework/Assets.car'):
            self.assertTrue(mkimage26.pruned(rel), rel)

    def test_what_it_keeps(self):
        for rel in ('Applications/Setup.app/Setup', 'Applications/Preferences.app/Preferences',
                    'Applications/Maps.app/Maps', 'Applications/MapsLike.app/x',
                    'System/Library/CoreImage/PortraitFilters.cifilter/Info.plist',
                    'System/Library/PrivateFrameworks/CameraEffectsKit.framework/Info.plist',
                    'System/Library/Fonts/Core/SFUI.ttf', 'usr/lib/dyld'):
            self.assertFalse(mkimage26.pruned(rel), rel)


class NotificationOverlay(unittest.TestCase):
    def test_stage(self):
        overlay = load('notify_overlay')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / 'stage'
            version = root / 'System/Library/CoreServices/SystemVersion.plist'
            version.parent.mkdir(parents=True)
            version.write_bytes(plistlib.dumps(dict(ProductBuildVersion='24B119')))
            hashes = {}
            for ident in overlay.BUNDLES:
                bundle = root / 'System/Library/UserNotifications/Bundles' / (ident + '.bundle')
                bundle.mkdir(parents=True)
                info = bundle / 'Info.plist'
                info.write_bytes(plistlib.dumps(dict(CFBundleIdentifier=ident, CFBundlePackageType='BNDL',
                                                     CFBundleExecutable=ident)))
                hashes[ident] = overlay.digest(bundle)
            with mock.patch.object(overlay, 'BUNDLES', hashes):
                overlay.stage(root, out)
                self.assertEqual(sorted(p.name for p in out.iterdir()),
                                 sorted(['SystemVersion.plist'] + [k + '.bundle' for k in hashes]))
                shutil.rmtree(out)
                (bundle / 'link').symlink_to(info)
                self.assertRaises(ValueError, overlay.stage, root, out)
                (bundle / 'link').unlink()
                info.write_bytes(plistlib.dumps(dict(CFBundleIdentifier='other', CFBundlePackageType='BNDL')))
                self.assertRaises(ValueError, overlay.stage, root, out)
                hashes[ident] = overlay.digest(bundle)
                self.assertRaises(ValueError, overlay.stage, root, out)
                self.assertFalse(out.exists())


class Kept(unittest.TestCase):
    """What a program ends without stays, whatever its size and suffix."""

    def test_the_selection_has_it(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root)
        frameworks = 'System/Library/PrivateFrameworks/'
        sources = 'System/Library/UserNotifications/Bundles/'
        kept = (sources + 'com.apple.Passbook.bundle/Info.plist',
                sources + 'com.apple.PassbookUIService.bundle/Info.plist',
                sources + 'com.apple.Passbook.bundle/en.lproj/Localizable.strings',
                frameworks + 'ChatKit.framework/Assets.car',
                frameworks + 'MCCKitCategorization.framework/BlackPearlAssets/a/NER_bloom_V1.bin',
                frameworks + 'FinHealthCore.framework/ModelResources/a/b.mlmodelc/coremldata.bin')
        left = (sources + 'com.apple.Passbook.bundle.other/Info.plist',
                frameworks + 'Other.framework/Assets.car', frameworks + 'MCCKitCategorization.framework/other.bin',
                frameworks + 'Other.framework/b.mlmodelc/coremldata.bin')
        for rel in kept + left:
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            with open(root / rel, 'wb') as f:
                f.truncate(5 << 20)
        with mock.patch.object(mkimage26, 'ROOT', str(root)), mock.patch.dict(os.environ):
            os.environ.pop('LAUNCHDAEMONS', None)
            names = [rel for rel, _ in mkimage26.selection(False)]
        for rel in kept:
            self.assertIn(rel, names)
        for rel in left:
            self.assertNotIn(rel, names)


class Loctable(unittest.TestCase):
    def test_only_english_base_and_the_loc_keys_stay(self):
        d = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, d)
        with open(d / 'a.loctable', 'wb') as f:
            plistlib.dump({'en': {'k': 'v'}, 'Base': {}, 'fr': {'k': 'w'}, 'ja': {}, 'LocProvenance': {}}, f,
                          fmt=plistlib.FMT_BINARY)
        self.assertTrue(mkimage26.trim_loctable(d / 'a.loctable', d / 'b.loctable'))
        with open(d / 'b.loctable', 'rb') as f:
            self.assertEqual(set(plistlib.load(f)), {'en', 'Base', 'LocProvenance'})
        (d / 'not.loctable').write_text('not a property list')
        self.assertFalse(mkimage26.trim_loctable(d / 'not.loctable', d / 'c.loctable'))
        self.assertFalse(os.path.exists(d / 'c.loctable'))


class ModemFirmware(unittest.TestCase):
    """MODEM_FW: which files of a modem go into the image."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        (self.dir / 'work').mkdir()

    def placed(self, *files):
        for name in files:
            (self.dir / 'fw' / name).parent.mkdir(parents=True, exist_ok=True)
            (self.dir / 'fw' / name).write_bytes(b'made up')
        with mock.patch.object(mkimage26, 'WORK', str(self.dir / 'work')), \
                mock.patch.dict(os.environ, {'MODEM_FW': str(self.dir / 'fw')}), mock.patch('sys.stdout', io.StringIO()):
            mkimage26.modem_firmware()
        return {str(p.relative_to(self.dir / 'work')) for p in (self.dir / 'work').rglob('*') if p.is_file()}

    def test_an_sdx55s_files_are_taken_as_they_are(self):
        files = self.placed('sdx55m/sahara.txt', 'sdx55m/sbl1.mbn', 'mdm/modem_pr/a.dig', 'elsewhere/b')
        self.assertEqual(files, {'fw/sdx55m/sahara.txt', 'fw/sdx55m/sbl1.mbn', 'fw/mdm/modem_pr/a.dig'})

    def test_a_modem_in_the_soc_is_placed_as_before(self):
        files = self.placed('image/modem.mdt', 'image/modem.b00', 'image/x.jsn')
        self.assertEqual(files, {'fw/modem.mdt', 'fw/modem.b00', 'fw/image/modem.mdt', 'fw/image/modem.b00', 'fw/image/x.jsn'})

    def test_neither_is_refused_and_nothing_asked_for_is_nothing(self):
        with self.assertRaises(SystemExit):
            self.placed('sdx55m/sbl1.mbn')
        with mock.patch.dict(os.environ):
            os.environ.pop('MODEM_FW', None)
            mkimage26.modem_firmware()
        self.assertEqual(list((self.dir / 'work').iterdir()), [])


class Pacstrip(unittest.TestCase):
    """pacstrip is arch/arm64/tools/pacstrip (darwin/userland/env.sh builds it there), or PACSTRIP"""
    def test_the_tools_find_it_where_it_is_built(self):
        self.assertTrue((ROOT / 'arch/arm64/tools/pacstrip.c').exists())
        with mock.patch.dict(os.environ):
            os.environ.pop('PACSTRIP', None)
            for name in ('mkimage26', 'fips26'):
                self.assertEqual(Path(load(name).PACSTRIP), ROOT / 'arch/arm64/tools/pacstrip', name)

    def test_pacstrip_names_another(self):
        with mock.patch.dict(os.environ, PACSTRIP='/elsewhere/pacstrip'):
            for name in ('mkimage26', 'fips26'):
                self.assertEqual(load(name).PACSTRIP, '/elsewhere/pacstrip', name)


class Fips26(unittest.TestCase):
    """with a pacstrip that writes down what it was asked"""
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.cache = self.dir / 'dyld-strip'
        self.cache.mkdir()
        self.calls = self.dir / 'calls'
        self.pacstrip = self.dir / 'pacstrip'
        self.pacstrip.write_text(f'#!/bin/sh\necho "$@" >> "{self.calls}"\n')
        self.pacstrip.chmod(0o755)
        self.fips26 = load('fips26')

    def run_fips26(self, pacstrip):
        return subprocess.run([sys.executable, str(ROOT / 'darwin/tools/fips26.py'), str(self.cache)],
                              env=dict(os.environ, PACSTRIP=str(pacstrip)), capture_output=True, text=True, timeout=60)

    def test_the_stored_value_is_replaced_and_the_file_resigned(self):
        part = self.cache / 'dyld_shared_cache_arm64e.01'
        part.write_bytes(bytes(100) + self.fips26.STORED + bytes(100))
        r = self.run_fips26(self.pacstrip)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(part.read_bytes(), bytes(100) + self.fips26.COMPUTED + bytes(100))
        self.assertEqual(self.calls.read_text().split(), ['resign', str(part)])

    def test_run_again_it_resigns_what_has_the_computed_value(self):
        # (an earlier run that replaced the value and stopped before its resign: the pages' hashes are still the old)
        part = self.cache / 'dyld_shared_cache_arm64e.01'
        part.write_bytes(bytes(100) + self.fips26.COMPUTED + bytes(100))
        (self.cache / 'dyld_shared_cache_arm64e.02').write_bytes(bytes(300))
        r = self.run_fips26(self.pacstrip)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(self.calls.exists(), 'not resigned')
        self.assertEqual(self.calls.read_text().split(), ['resign', str(part)])

    def test_without_pacstrip_nothing_is_written(self):
        part = self.cache / 'dyld_shared_cache_arm64e.01'
        before = bytes(100) + self.fips26.STORED + bytes(100)
        part.write_bytes(before)
        r = self.run_fips26(self.dir / 'no-pacstrip')
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(part.read_bytes(), before)

    def test_a_cache_with_neither_value_is_refused(self):
        (self.cache / 'dyld_shared_cache_arm64e.01').write_bytes(bytes(300))
        r = self.run_fips26(self.pacstrip)
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse(self.calls.exists())


def deadline(test, seconds):
    """a SIGALRM that fails the test, where a loop would otherwise hold the run for ever"""
    def expired(signum, frame):
        raise AssertionError(f'still running after {seconds} s')
    previous = signal.signal(signal.SIGALRM, expired)
    signal.alarm(seconds)
    test.addCleanup(signal.signal, signal.SIGALRM, previous)
    test.addCleanup(signal.alarm, 0)


class Jobs(unittest.TestCase):
    """The launchd jobs both image builders write (userland/userland/mkjobs.py; root26-darwin.sh runs it with --rest)."""

    MKJOBS = ROOT / 'userland/userland/mkjobs.py'
    FAIRPLAYD = {'Label': 'com.apple.fairplayd.H2', 'Program': '/usr/sbin/fairplayd.H2', 'KeepAlive': True,
                 'UserName': 'mobile', 'MachServices': {'com.apple.fairplayd': True, 'com.apple.fairplayd.xpc': True,
                                                        'com.apple.unfreed': {'HostSpecialPort': 17}}}
    IDENTITY = {'Label': 'com.apple.fairplaydeviceidentityd', 'Program': '/usr/libexec/fairplaydeviceidentityd',
                'MachServices': {'com.apple.fairplaydeviceidentityd': True}}
    KEPT = {'Label': 'com.apple.notifyd', 'Program': '/usr/sbin/notifyd', 'KeepAlive': True,
            'MachServices': {'com.apple.system.notification_center': True}}

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        daemons = self.dir / 'rootfs/System/Library/LaunchDaemons'
        daemons.mkdir(parents=True)
        for job in (self.FAIRPLAYD, self.IDENTITY, self.KEPT):
            (daemons / (job['Label'] + '.plist')).write_bytes(plistlib.dumps(job))
            program = self.dir / 'rootfs' / job['Program'].lstrip('/')
            program.parent.mkdir(parents=True, exist_ok=True)
            program.write_bytes(b'')

    def jobs(self, *labels, rest=False, first_unlock=False):
        out = self.dir / 'jobs'
        env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin')}       # (no DARWIN_FW, ALLOW or OSLOG of this shell's)
        if first_unlock:
            env['REPLICATOR_FIRST_UNLOCK'] = '1'
        subprocess.run([sys.executable, str(self.MKJOBS), *(['--rest'] if rest else []), str(self.dir / 'rootfs'),
                        str(out), *labels], env=env, check=True, stdout=subprocess.DEVNULL)
        return {p.stem: plistlib.loads(p.read_bytes()) for p in out.glob('*.plist')}

    def test_replicator_first_unlock(self):
        label = 'com.apple.replicatord'
        stream = 'com.apple.notifyd.matching'
        first = {'Notification': 'com.apple.mobile.keybagd.first_unlock'}
        entry = dict(self.KEPT, Label=label, RunAtLoad=True,
                     LaunchEvents={stream: {'keybag-first-unlock': first, 'other': {}}, 'unrelated': {}})
        path = self.dir / 'rootfs/System/Library/LaunchDaemons' / (label + '.plist')
        path.write_bytes(plistlib.dumps(entry))
        normal = self.jobs(rest=True)
        self.assertNotIn('LaunchEvents', normal[label])
        self.assertNotIn('RunAtLoad', normal[label])
        self.assertNotIn('KeepAlive', normal[label])
        normal[label]['LaunchEvents'] = {stream: {'keybag-first-unlock': first}}
        self.assertEqual(self.jobs(rest=True, first_unlock=True), normal)
        first['Notification'] = 'something.else'
        path.write_bytes(plistlib.dumps(entry))
        for labels in [(), (label,)]:
            with self.assertRaises(subprocess.CalledProcessError):
                self.jobs(*labels, rest=True, first_unlock=True)
        path.unlink()
        with self.assertRaises(subprocess.CalledProcessError):
            self.jobs(rest=True, first_unlock=True)

    def check_fairplayd(self, job):
        self.assertIs(job['KeepAlive'], False)
        self.assertEqual(job['ThrottleInterval'], 600)
        self.assertEqual(job['MachServices'], self.FAIRPLAYD['MachServices'], 'its Mach services stay registered')
        self.assertEqual(job['Program'], self.FAIRPLAYD['Program'])

    def test_fairplayd_named_is_not_restarted_every_ten_seconds(self):
        jobs = self.jobs('com.apple.fairplayd.H2', 'com.apple.notifyd')
        self.check_fairplayd(jobs['com.apple.fairplayd.H2'])
        self.assertIs(jobs['com.apple.notifyd']['KeepAlive'], True, 'another named job keeps its KeepAlive')
        self.assertNotIn('ThrottleInterval', jobs['com.apple.notifyd'])

    def test_fairplayd_on_demand_is_not_either(self):
        jobs = self.jobs('com.apple.notifyd', rest=True)
        self.check_fairplayd(jobs['com.apple.fairplayd.H2'])
        identity = jobs['com.apple.fairplaydeviceidentityd']
        self.assertNotIn('ThrottleInterval', identity, 'fairplaydeviceidentityd is another daemon')
        self.assertNotIn('KeepAlive', identity)


class AeaMetadata(unittest.TestCase):
    """the metadata of an AEA archive, read before anything in it has been authenticated"""
    @classmethod
    def setUpClass(cls):
        try:
            cls.aea = load('aea')
        except ImportError as e:            # (Python's cryptography package)
            raise unittest.SkipTest(f'aea.py does not load here: {e}')

    @staticmethod
    def archive(*fields, raw=b''):
        auth = b''.join(struct.pack('<I', 4 + len(f)) + f for f in fields) + raw
        return io.BytesIO(struct.pack('<4sII', b'AEA1', 1, len(auth)) + auth)

    def test_fields_are_read(self):
        _, _, meta = self.aea.header(self.archive(b'a\0one', b'bee\0two'))
        self.assertEqual(meta, {'a': b'one', 'bee': b'two'})

    def test_a_field_of_length_zero_stops_the_reading(self):
        deadline(self, 5)
        with self.assertRaises(SystemExit):
            self.aea.header(self.archive(b'a\0one', raw=struct.pack('<I', 0) + b'more'))

    def test_a_length_under_four_or_past_the_end_is_refused(self):
        deadline(self, 5)
        for raw in (struct.pack('<I', 2) + b'abcdefgh', struct.pack('<I', 50) + b'k\0v', b'\x01\x00'):
            with self.assertRaises(SystemExit, msg=raw):
                self.aea.header(self.archive(b'a\0one', raw=raw))

    def test_the_key_is_fetched_over_https_only(self):
        fetched = mock.Mock(side_effect=AssertionError('fetched'))
        with mock.patch.object(self.aea.urllib.request, 'urlopen', fetched), \
                mock.patch.object(self.aea.urllib.request, 'build_opener', fetched):
            for url in (b'http://example.com/key.pem', b'file:///etc/passwd', b'ftp://example.com/key.pem',
                        b'/etc/passwd', b''):
                with self.assertRaises(SystemExit, msg=url):
                    self.aea.symmetric_key({'com.apple.wkms.fcs-key-url': url, 'com.apple.wkms.fcs-response': b'{}'})
        fetched.assert_not_called()

    def test_a_redirect_away_from_https_is_not_followed(self):
        handler = self.aea.HttpsOnly()
        request = self.aea.urllib.request.Request('https://example.com/key.pem')
        with self.assertRaises(self.aea.urllib.error.HTTPError):
            handler.redirect_request(request, None, 302, 'Found', {}, 'http://example.com/key.pem')
        self.assertIsNotNone(handler.redirect_request(request, None, 302, 'Found', {}, 'https://example.com/k.pem'))


class CadenceTests(unittest.TestCase):
    tool = load('cadence')

    def test_stall_in_middle_counts_even_across_idle_length_gaps(self):
        for hz in (60, 120):
            period = round(1000000 / hz)
            gaps = [100000, 100000] + [period] * 4 + [period * 2, 200000] + [period] * 4 + [100000] * 2
            stamps = [1]
            for gap in gaps:
                stamps.append(stamps[-1] + gap)
            frames = [(t, j, hz) for j, t in enumerate([0] + stamps + [stamps[-1] + 1])]
            r = self.tool.measure(frames, stamps[0], stamps[-1], hz)
            self.assertEqual((r['on'], r['late'], r['long'], r['frames']), (8, 1, 1, 11))
            self.assertEqual((r['worst'], r['p95'], r['raw_frames']), (200000, 200000, len(stamps)))
            self.assertEqual((r['trim_start'], r['trim_end']), (200000, 200000))

    def test_idle_missing_and_mixed_windows(self):
        frames = [(i * 100000, i, 60) for i in range(10)]
        for wrong in [frames, frames[:3] + frames[4:], frames[:8] + [(800000, 8, 120)] + frames[9:]]:
            with self.assertRaises(ValueError):
                self.tool.measure(wrong, 1, 850000)
        with self.assertRaisesRegex(ValueError, 'bracket'):
            self.tool.measure(frames, 1, 900000)
        with self.assertRaisesRegex(ValueError, 'rate'):
            self.tool.measure(frames, 1, 800000, 120)

    def test_overlapping_logs_replays_and_conflicts(self):
        def batch(end):
            return ('fb-cad: %d 120 ' % end + ' '.join(str(16667 * n) for n in range(end - 7, end + 1))).encode()

        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / 'test.log'
            saved = Path(tmp) / 'saved'
            records = [batch(8), batch(16), b'fb-mark: return-start 66000', b'fb-mark: return-end 240000']
            log.write_bytes(b'unrelated\n' + b'\r\n'.join(b'prefix ' + rec for rec in records * 2) + b'\n')
            with saved.open('xb') as out:
                seen = self.tool.read_records([log, log], False, out)
            self.assertEqual(set(records), seen)
            self.assertEqual(saved.read_bytes().splitlines(), records)
            marks, frames = self.tool.decode(seen)
            r = self.tool.measure(frames, marks['return-start'], marks['return-end'], 120)
            self.assertEqual((r['frames'], r['on'], r['late']), (11, 0, 10))
            with self.assertRaisesRegex(ValueError, 'batch'):
                self.tool.decode(seen | {batch(8).replace(b'120 ', b'60 ')})
            with self.assertRaisesRegex(ValueError, 'mark'):
                self.tool.decode(seen | {b'fb-mark: return-start 66001'})

    def test_script_and_report_agree(self):
        actions = (ROOT / 'darwin/userland/rc.jobs.cadence').read_text().splitlines()
        tokens = [line.split() for line in actions if line.startswith('/hakios/bin/rwtouch ')]
        self.assertEqual(len(tokens), len(self.tool.PHASES))
        records = []
        for j, (phase, args) in enumerate(zip(self.tool.PHASES, tokens)):
            self.assertEqual(args[1:3], ['mark', phase + '-start'])
            self.assertEqual(args[-2:], ['mark', phase + '-end'])
            self.assertLess(len(args), 64)
            t = j * 4000000
            records.append(('fb-cad: %d 60 ' % (8 * (j + 1)) + ' '.join(str(t + i * 16667) for i in range(8))).encode())
            records.append(('fb-mark: %s-start %d' % (phase, t + 1)).encode())
            records.append(('fb-mark: %s-end %d' % (phase, t + 110000)).encode())
        with mock.patch('builtins.print'):
            self.assertEqual(self.tool.report(records), 0)
            self.assertEqual(self.tool.report(records[:-1]), 1)


class ActionMarks(unittest.TestCase):
    def setUp(self):
        self.tool = load('mark_actions')

    def check_tour(self, text):
        marked = self.tool.annotate(text)
        def plan(script):
            gestures, others = [], []
            for row in script.splitlines():
                self.assertLess(len(row.split()), 64)
                if row.startswith(self.tool.TOUCH):
                    gestures.extend(re.sub(r' mark [a-zA-Z0-9_-]+', '', row).split()[1:])
                else:
                    others.append(row)
            return gestures, others
        self.assertEqual(plan(text), plan(marked))
        labels = re.findall(r' mark ([a-zA-Z0-9_-]+)', marked)
        self.assertTrue(all(len(k) <= 48 for k in labels))
        self.assertEqual(len(labels), len(set(labels)))
        self.assertTrue(labels)
        self.assertEqual([x[:-6] + '-end' for x in labels[::2]], labels[1::2])
        self.assertTrue(all(k.endswith('-start') for k in labels[::2]))
        self.assertIn('to_bench-start', labels[-2])
        return marked

    def test_shipped_tours(self):
        for name in ('fps', 'apps'):
            self.check_tour((ROOT / ('darwin/userland/rc.jobs.' + name)).read_text())

    def test_switch_tour(self):
        tour = (ROOT / 'darwin/userland/rc.jobs.switch').read_text()
        self.assertLess(len(tour.encode()), 65536)
        lines = [line.split()[1:] for line in tour.splitlines() if line.startswith(self.tool.TOUCH)]
        self.assertTrue(all(0 < len(parts) < self.tool.MAX_WORDS for parts in lines))
        self.assertEqual(lines[-1][:5], ['swipe', '0.5', '0.995', '0.5', '0.55'])
        apps = ['com.apple.' + bundle for bundle in ('Preferences', 'calculator', 'mobilenotes', 'mobilecal')]
        opens, actions, seen = [], [], []
        for parts in lines:
            if parts[0] == 'open':
                opens.append(parts[1])
            elif parts[0] == 'mark':
                tag = parts[1][:-6]
                self.assertRegex(tag, r'^a[0-9]{3}-[a-z0-9-]{1,37}$')
                self.assertEqual(tag[:4], 'a%03d' % (len(seen) + 1))
                self.assertEqual(parts[1], tag + '-start')
                self.assertEqual(parts[-4:], ['mark', tag + '-end', 'wait', parts[-1]])
                self.assertEqual(parts[-6], 'wait')
                seen.append(tag[5:])
                actions.append((opens, parts[2:-6]))
                opens = []
        sequence = ['arc1', 'arc2', 'arc3', 'arc4', 'bar-r1', 'bar-l1', 'bar-r2', 'bar-l2',
                    'switch-up', 'switch-r1', 'switch-l', 'switch-r2', 'switch-tap']
        self.assertEqual(seen, ['desk-l', 'desk-r'] + ['r%d-%s' % (r, what)
                                                      for r in (1, 2) for what in sequence])
        self.assertEqual(actions[2:15], actions[15:])
        arc = 'path 0.25,0.99@0 0.30,0.82@100 0.45,0.72@200 0.64,0.74@300 0.80,0.84@400 0.90,0.93@450'
        for i, (reopened, words) in enumerate(actions[2:15]):
            self.assertEqual(reopened, apps if i == 0 else [apps[-1]] if i in (3, 4, 8) else [])
            if i < 4:
                self.assertEqual(words, arc.split())
            elif i < 8:
                start, end = (0.8, 0.2) if i % 2 else (0.2, 0.8)
                self.assertEqual(words, ['path', f'{start},0.985@0', f'{end},0.985@250'])
            elif i == 8:
                self.assertEqual(words, ['path', '0.5,0.995@0', '0.5,0.56@250', '0.5,0.56@850'])
            elif i < 12:
                self.assertEqual(words[0], 'swipe')
                self.assertEqual(float(words[1]) < float(words[3]), i != 10)
            else:
                self.assertEqual(words, ['tap', '0.50', '0.50'])

    def test_gestures(self):
        h = self.tool.TOUCH
        marked = self.check_tour(
            'sleep 4\n' + h + (' swipe .85 .5 .15 .5 200 wait 3' * 6) +
            '\n' + h + ' swipe .15 .5 .85 .5 wait 3 swipe .9 .004 .9 .6 300 wait 5\n' +
            h + ' swipe .5 .95 .5 .3 200 wait 4 open com.apple.calculator wait 6\n' +
            self.tool.EXPORT + ' /tmp/synthetic\n')
        self.assertIn('a006-swipe-left-end', marked)
        self.assertIn('a007-swipe-right-start', marked)
        self.assertIn('a008-control-center-open-start', marked)
        self.assertIn('a009-control-center-close-end', marked)
        self.assertIn('wait 6 mark a010-open-calculator-end', marked)
        self.assertGreater(marked.count(h + ' mark a00'), 3)

    def test_refusals(self):
        for row in ('sleep 30', self.tool.TOUCH + ' mark x-start',
                    self.tool.TOUCH + ' tap 0', self.tool.TOUCH + ' open id &',
                    self.tool.EXPORT + ' >> /tmp/out', self.tool.EXPORT + ' x' * 63,
                    '#' * 65525 + '\n' + self.tool.EXPORT):
            with self.assertRaises(ValueError):
                self.tool.annotate(row)


class SlpiImage(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.base = Path(root.name)
        self.src = self.base / 'split'
        self.src.mkdir()
        self.dest = self.base / 'fw'
        self.tool = load('slpi_image')
        self.header = self.src / 'slpi.mdt'
        self.make_image()

    def make_image(self, address=0x1000, relocatable=True, last=None):
        data = bytearray(52 + 32 * 4 + 8)
        data[:7] = b'\x7fELF\x01\x01\x01'
        struct.pack_into('<I', data, 28, 52)
        struct.pack_into('<HH', data, 42, 32, 4)
        flags = 1 << 27 if relocatable else 0
        struct.pack_into('<8I', data, 84, 0, 4096, 0, 0, 8, 8, 2 << 24, 0)
        struct.pack_into('<8I', data, 116, 1, 0, 0, address, 3, 64, flags, 0)
        struct.pack_into('<8I', data, 148, 1, 0, 0, address + 64 if last is None else last, 0, 128, flags, 0)
        self.header.write_bytes(data)
        (self.src / 'slpi.b02').write_bytes(b'abc')

    def test_only_referenced_inputs(self):
        for name in ['network', 'slpi.b00', 'slpi.b03', 'slpi.b99', 'other']:
            (self.src / name).write_bytes(b'ignore')
        self.assertEqual(self.tool.stage(self.src, self.dest), (2, 4096, 0))
        self.assertEqual({p.name for p in self.dest.iterdir()}, {'slpi.b02', 'slpi.mdt'})
        self.assertEqual((self.dest / 'slpi.b02').read_bytes(), b'abc')
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)

    def test_header_and_span(self):
        for kwargs in [dict(address=0xfffffff0, last=0x1000), dict(last=0x1020),
                       dict(relocatable=False), dict(last=0x04000000)]:
            self.make_image(**kwargs)
            self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)
        self.make_image(address=self.tool.BASE, relocatable=False)
        self.assertEqual(self.tool.image_files(self.src)[1:], (2, 4096))
        raw = self.header.read_bytes()
        for pos in [0, 28, 42, 44, 84 + 5, 84 + 16, 116 + 20]:
            self.header.write_bytes(raw[:pos] + b'\0' + raw[pos + 1:])
            self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)
        self.header.write_bytes(raw[:88] + struct.pack('<I', 52 + 4 * 32) + raw[92:])
        self.assertEqual(self.tool.image_files(self.src)[1:], (2, 4096))
        self.header.write_bytes(raw[:-1])
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)
        self.assertFalse(self.dest.exists())

    def test_missing_segment_and_links(self):
        part = self.src / 'slpi.b02'
        part.write_bytes(b'xx')
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)
        part.unlink()
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)
        (self.base / 'other').write_bytes(b'abc')
        part.symlink_to(self.base / 'other')
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest)
        self.assertFalse(self.dest.exists())

    def test_registry_needs_its_own_switch_and_cannot_follow_links(self):
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest, True)
        reg = self.src / 'sensors/vendor/etc/sensors'
        reg.mkdir(parents=True)
        (reg / 'config').write_bytes(b'example')
        (reg.parent / 'other').write_bytes(b'omit')
        (reg / 'link').symlink_to(reg.parent / 'other')
        self.assertRaises(ValueError, self.tool.stage, self.src, self.dest, True)
        (reg / 'link').unlink()
        self.assertEqual(self.tool.stage(self.src, self.dest, True)[2], 1)
        data = (self.dest / 'slpi.registry').read_bytes()
        self.assertEqual(data[:12], struct.pack('<8sI', b'SLPIFW01', 1))
        self.assertEqual(data[17:], b'vendor/etc/sensors/config\0example')
        self.assertFalse((self.dest / 'sensors').exists())
        self.tool.stage(self.src, self.base / 'no-registry')
        self.assertFalse((self.base / 'no-registry/sensors').exists())
        self.assertFalse((self.base / 'no-registry/slpi.registry').exists())
        soc = self.src / 'sensors/sys/devices'
        soc.mkdir(parents=True)
        (soc / 'soc0').symlink_to(reg)
        self.assertRaises(ValueError, self.tool.registry_files, self.src)

    def test_image_builder_policy(self):
        # Exercise the same shell selection without a device, SDK or assembled image.
        script = (ROOT / 'darwin/userland/root26-darwin.sh').read_text()
        section = script[script.index('PLAIN=()'):script.index("# the audio server's output device")]
        generic = self.base / 'firmware/alioth/fw'
        generic.mkdir(parents=True)
        for name in ['SLPI.mdt', 'slpi.b02', 'gpu', 'network']:
            (generic / name).write_bytes(b'generic')
        (generic / 'sensors').mkdir()

        def build(label, ok=True, **options):
            target = self.base / label
            target.mkdir()
            env = dict(PATH=os.environ['PATH'], BOARD='alioth', T=str(target), RN=str(ROOT / 'darwin'),
                       IOS_REPO=str(self.base))
            env.update(options)
            done = subprocess.run(['bash', '-ec', section], env=env, capture_output=True)
            self.assertEqual(done.returncode == 0, ok, done.stderr)
            return {p.name for p in (target / 'fw').iterdir()} if ok else None

        self.assertEqual(build('default'), {'network', 'gpu'})
        self.assertEqual(build('local', SLPI_FW_DIR=str(self.src)), {'gpu', 'network', 'slpi.mdt', 'slpi.b02'})
        self.assertEqual(build('share', SHARE='1', SLPI_FW_DIR=str(self.src), SLPI_REGISTRY='1'), {'gpu'})
        build('wrong', False, BOARD='other', SLPI_FW_DIR=str(self.src))
        build('missing', False, SLPI_REGISTRY='1')
        build('invalid', False, SLPI_REGISTRY='2', SLPI_FW_DIR=str(self.src))


    def test_mobileassetd_is_told_its_room(self):
        # 2026-12-29: 330-480 MB of automatic assets fetched into a /private/var in RAM at every start, unless told otherwise.
        import plistlib
        script = (ROOT / 'darwin/userland/root26-darwin.sh').read_text()
        section = script[script.index('# ASSET_ROOM_MB=N (100'):script.index('# The persona manifest.')]

        def build(label, ok=True, **options):
            target = self.base / label
            (target / 'etc').mkdir(parents=True)
            (target / 'etc/var.skel').write_text('')
            env = dict(PATH=os.environ['PATH'], T=str(target))
            env.update(options)
            done = subprocess.run(['bash', '-ec', section], env=env, capture_output=True)
            self.assertEqual(done.returncode == 0, ok, done.stderr)
            return target

        rels = ['root/Library/Preferences', 'mobile/Library/Preferences', 'preferences']
        for label, options, told in (('default', {}, 100_000_000), ('more', {'ASSET_ROOM_MB': '250'}, 250_000_000)):
            target = build(label, **options)
            skel = (target / 'etc/var.skel').read_text().splitlines()
            self.assertEqual(len(skel), 3)
            for rel, line, (mode, owner) in zip(rels, skel, ((600, 0), (600, 501), (644, 0))):
                path = f'{rel}/com.apple.MobileAsset.plist'
                self.assertEqual(line, f'f\t{mode}\t{owner}\t{owner}\t/private/var/{path}\t/var/{path}')
                with open(target / 'var' / path, 'rb') as f:
                    self.assertEqual(plistlib.load(f), {'FakeAvailableSpaceInBytesForSpaceCheck': told})
        target = build('none', ASSET_ROOM_MB='0')
        self.assertEqual((target / 'etc/var.skel').read_text(), '')
        self.assertFalse((target / 'var').exists())
        build('words', False, ASSET_ROOM_MB='lots')



class LinksOfTheImage(unittest.TestCase):
    """The IPSW's absolute links, which the extraction writes with this machine's path in front, as the phone has to read them."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.rootfs = self.dir / 'unpacked/rootfs'
        bundles = self.rootfs / 'System/Library/LocationBundles'
        bundles.mkdir(parents=True)
        (self.rootfs / 'System/Library/Weather.framework').mkdir()
        os.symlink(f'{self.rootfs}/System/Library/Weather.framework', bundles / 'Weather.framework')
        os.symlink('../Weather.framework', bundles / 'Beside.framework')
        os.symlink('/System/Library/Weather.framework', bundles / 'Plain.framework')

    def links(self, root):
        with mock.patch.object(mkimage26, 'ROOT', str(root)):
            return dict((rel.split('/')[-1], target) for rel, target in mkimage26.links(False))

    def test_a_link_is_the_phones_also_through_a_second_name_of_the_rootfs(self):
        wanted = {'Weather.framework': '/System/Library/Weather.framework', 'Beside.framework': '../Weather.framework',
                  'Plain.framework': '/System/Library/Weather.framework'}
        self.assertEqual(self.links(self.rootfs), wanted)
        # another directory for what is built, its rootfs only a link to the one that was unpacked
        (self.dir / 'fresh').mkdir()
        os.symlink(self.rootfs, self.dir / 'fresh/rootfs')
        self.assertEqual(self.links(self.dir / 'fresh/rootfs/.'), wanted)
        self.assertEqual(self.links(self.dir / 'fresh/rootfs'), wanted)

    def test_a_link_to_this_machine_stops_the_image(self):
        os.symlink('/home/user/elsewhere/rootfs/sbin/fsck_hfs', self.rootfs / 'System/fsck_hfs')
        with self.assertRaises(SystemExit) as stopped:
            self.links(self.rootfs)
        self.assertIn('System/fsck_hfs is a link to /home/user', str(stopped.exception))


if __name__ == '__main__':
    unittest.main()
