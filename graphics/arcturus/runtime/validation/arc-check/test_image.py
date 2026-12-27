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
    timing = work / 'test_cadence'
    subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', HERE / 'test_cadence.c', '-o', timing],
                   check=True)
    subprocess.run([timing], check=True)
    for mode in ('clear', 'offscreen', 'draw', 'ui', 'resume', 'fps'):
        lines = [f'ArcCheck[123] {m}' for m in check['expected'](mode)]
        lines[1] += ' Engine 2.0, chip 0x6050002)'
        check['verify'](lines, mode)
        if mode == 'fps':
            for request in (0, 60, 120):
                refused(check['verify'], [s for s in lines if not s.endswith(f'request={request}')], mode)
            refused(check['verify'], lines[:4] + lines[6:8] + lines[4:6] + lines[-1:], mode)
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

    # A 120 request is allowed to yield 60 callbacks/s. Require real data for each phase.
    data = []
    for req in (0, 60, 120):
        prefix = f'ArcCheck[123] FPS request={req} '
        data.append(prefix + f'target-count={req*6} callbacks=360 busy=1 nil-drawable=2 failed=0 submitted=357 '
                    'completed=357 submit-in-window=357 complete-in-window=356')
        for name, count in (('callback-us', 359), ('link-stamp-us', 359), ('link-target-span-us', 360),
                            ('link-duration-us', 360), ('extra-link-slots', 359),
                            ('callback-to-commit-us', 357), ('commit-to-handler-us', 357)):
            data.append(prefix + f'{name} n={count} p50=10 p95=20 p99=30 max=40')
    check['measurements'](data, '123')
    refused(check['measurements'], data, '456')
    for wrong in (data[:-1], [line.replace('busy=1', 'busy=2') for line in data],
                  [line.replace('p95=20', 'p95=31') for line in data],
                  [line.replace('n=357', 'n=358') for line in data]):
        refused(check['measurements'], wrong, '123')

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body))

    for i, color in enumerate(((0, 204, 128), (0, 102, 255))):
        header = struct.pack('>IIBBBBB', 80, 100, 8, 2, 0, 0, 0)
        rgb = zlib.compress((b'\0' + bytes(color)*80)*100)
        (work / f'k27-test-shot-{i}s.png').write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) +
                                                     chunk(b'IDAT', rgb) + chunk(b'IEND', b''))
    shots = check['verify_shots']
    log = work / 'k27-test-run.log'
    shots(log)
    refused(shots, log, True, False)  # two solid colours contain no label
    refused(shots, log, False, True)
    (work / 'k27-test-shot-0s.png').unlink()
    refused(shots, log)

    def scene(stamp, blue, changed, right, shift=0, early=False):
        # Abstract white marks, no font or platform renderer required.
        w, h = 300, 600
        rows = [bytearray(b'\0' + bytes((0, 102, 255) if blue else (0, 204, 128))*w) for _ in range(h)]

        def rect(x, y, width, height, color=(255, 255, 255)):
            for row in rows[y:y+height]:
                row[1+x*3:1+(x+width)*3] = bytes(color)*width

        rect(210 if right else 60, 225, 30, 30, (255, 255, 0) if right else (255, 0, 0))
        rect(69+shift, 290, 76, 20)
        rect(155+shift, 290, 5, 20)
        if changed:
            rect(160+shift, 290, 10, 5)
            rect(160+shift, 305, 10, 5)
        rect(185+shift, 290, 70 if early else 46, 20)
        header = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
        rgb = zlib.compress(b''.join(rows))
        (work / f'k27-probe-shot-{stamp}s.png').write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) +
                                                          chunk(b'IDAT', rgb) + chunk(b'IEND', b''))

    log = work / 'k27-probe-run.log'
    scene(1, False, False, False, early=True)
    scene(3, True, True, True)
    refused(shots, log, True, False)  # neighbouring groups changed
    scene(2, False, False, False)
    shots(log, True, True)
    scene(4, True, False, True, shift=4)
    refused(shots, log, True, False)  # latest frame, same glyph after translation
    shots(log, False, True)
    scene(4, True, True, False)
    refused(shots, log, False, True)  # stale badge, updated text
    shots(log, True, False)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        image(temp, Path(sys.argv[1]).resolve())
        markers(temp)
    print('ArcCheck synthetic image and marker tests passed')
