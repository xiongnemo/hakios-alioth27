#!/usr/bin/env python3
"""Linux host test using only the local ArcCheck bundle and generated, disposable APFS files."""

import hashlib
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
stage = runpy.run_path(str(HERE / 'system_image.py'))
check = runpy.run_path(str(HERE / 'verify.py'))


def refused(fn, *args):
    try:
        fn(*args)
    except (ValueError, subprocess.CalledProcessError):
        return
    raise AssertionError(f'{fn.__name__} accepted invalid input')


def image(work, app):
    apps = work / 'source' / 'Applications'
    apps.mkdir(parents=True)
    for i in range(120):
        (apps / f'Fixture{i}.app').mkdir()
    data = b'A' * 32001
    (apps / 'Fixture0.app' / 'payload').write_bytes(data)
    src = work / 'base.apfs'
    out = work / 'copy.apfs'
    writer = stage['compile_writer'](work)
    run = stage['stage']
    mk = [sys.executable, '-I', '-B', stage['TOOLS'] / 'mkapfs.py', '-z', '-o', src, 'System=' + str(apps.parent)]
    subprocess.run(mk, check=True)
    digest = hashlib.sha256(src.read_bytes()).digest()
    run(writer, src, app, None)
    run(writer, src, app, out)
    assert src.stat().st_size == out.stat().st_size
    assert run(writer, src, app, None, predict=True) == hashlib.sha256(out.read_bytes()).hexdigest()
    assert hashlib.sha256(src.read_bytes()).digest() == digest
    cmd = [sys.executable, '-I', '-B', stage['TOOLS'] / 'apfs.py', 'cat', out, '/Applications/Fixture0.app/payload']
    assert subprocess.check_output(cmd) == data
    refused(run, writer, src, app, src)
    refused(run, writer, src, app, out)
    refused(run, writer, out, app, None)
    extra = work / 'bundle' / 'ArcCheck.app'
    shutil.copytree(app, extra)
    (extra / 'link').symlink_to('ArcCheck')
    refused(run, writer, src, extra, None)
    (extra / 'link').unlink()
    (extra / 'Resources').mkdir()
    (extra / 'Resources' / 'padding').write_bytes(b'X' * 180000)
    run(writer, src, extra, work / 'nested.apfs')
    # Exercise the same 256-block slack as the system image and then insufficient space.
    (apps / 'data').write_bytes(b'X' * (4*1024**2))
    mk.remove('-z')
    subprocess.run(mk + ['--slack', '256'], check=True)
    run(writer, src, app, work / 'slack.apfs')
    subprocess.run(mk + ['--slack', '3'], check=True)
    refused(run, writer, src, app, work / 'unexpected.apfs')
    assert not (work / 'unexpected.apfs').exists()


def markers(work):
    raster = work / 'test_draw'
    subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', HERE / 'test_draw.c', '-o', raster],
                   check=True)
    counts = subprocess.check_output([raster], text=True).splitlines()
    assert tuple(tuple(map(int, s.split())) for s in counts) == check['DRAW_COUNTS']
    for mode in ('clear', 'offscreen', 'draw', 'ui', 'resume'):
        lines = [f'ArcCheck[123] {m}' for m in check['expected'](mode)]
        lines[1] += ' Engine 2.0, chip 0x6050002)'
        check['verify'](lines, mode)
        if mode == 'draw':
            for token in ('draws=32', 'checked=620736', 'outside=147456', 'blend=6896', 'depth-rejected=3520', 'far=3376'):
                refused(check['verify'], [s.replace(token, 'missing') for s in lines], mode)
            refused(check['verify'], lines, 'offscreen')
        else:
            refused(check['verify'], lines, 'draw')
        boot = ['== XNULOADER run (usb) ==']
        kept = ['--- kept lines (dtouch, hakios26, exec) ---']
        tail = ['--- kernel message buffer ---', '== END OF LOG ==']
        ring = boot + ['ArcCheck[123] BEGIN compute pipeline'] + lines[-3:]
        replay = lines.copy()
        replay[5] = 'unrecognised property key' + replay[5]
        check['verify'](ring + kept + replay + tail, mode)
        check['verify'](ring + kept + replay[:-2] + tail, mode)
        refused(check['verify'], ring + kept + replay[:-4] + tail, mode)
        refused(check['verify'], ring + kept + replay + tail + boot + lines, mode)
        refused(check['verify'], ring + kept + replay + ['ArcCheck[123] FAIL gpu'], mode)
        refused(check['verify'], ring + kept + replay + ['ArcCheck[123] END offscreen FAIL'], mode)
        refused(check['verify'], ring + kept + [s.replace('123', '789') for s in lines], mode)
        old = replay.copy()
        old[1] = 'ArcCheck[123] FAIL device name=Adreno 642L'
        old[-1] = old[-1].replace('PASS', 'FAIL')
        try:
            check['verify'](boot + old[-3:] + kept + old + tail, mode)
        except ValueError as error:
            assert str(error) == 'device name=Adreno 642L'
        else:
            raise AssertionError('accepted a failed device check')
        for bad in (lines[1:], lines[:-1], lines[:1] + ['ArcCheck[123] FAIL bad'] + lines[1:],
                    lines[:2] + lines[3:], [s.replace('650', '642L') for s in lines],
                    lines[:-1] + [lines[-1].replace('123', '789')]):
            refused(check['verify'], bad, mode)

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body))

    for i, color in enumerate(((0, 204, 128), (0, 102, 255))):
        header = struct.pack('>IIBBBBB', 80, 100, 8, 2, 0, 0, 0)
        rgb = zlib.compress((b'\0' + bytes(color)*80)*100)
        (work / f'k27-test-shot-{i}s.png').write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) +
                                                     chunk(b'IDAT', rgb) + chunk(b'IEND', b''))
    check['verify_shots'](work / 'k27-test-run.log')
    (work / 'k27-test-shot-0s.png').unlink()
    refused(check['verify_shots'], work / 'k27-test-run.log')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        image(temp, Path(sys.argv[1]).resolve())
        markers(temp)
    print('ArcCheck synthetic image and marker tests passed')
