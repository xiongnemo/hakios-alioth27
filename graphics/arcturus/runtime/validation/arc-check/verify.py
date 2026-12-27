#!/usr/bin/env python3
"""Check one ArcCheck capture, keeping the device, GPU readback and presentation request distinct."""

import argparse
from pathlib import Path
import re
import struct
import zlib


# Draw count, checked pixels, outside the viewport, blended, depth-rejected,
# and visible only in the final (farther) triangle. See test_draw.c.
DRAW_COUNTS = ((31, 620736, 147456, 7395, 0, 0),
               (32, 620736, 147456, 7395, 0, 0),
               (33, 619738, 147456, 6896, 3520, 3376))


def expected(mode):
    if mode == 'fps':
        yield 'BEGIN fps warm=1 seconds=6'
        yield 'PASS device name=Adreno 650 (Arcturus'
        for request in (0, 60, 120):
            yield f'BEGIN fps request={request}'
            yield f'PASS fps request={request}'
        yield 'END fps PASS'
        return
    if mode == 'draw':
        yield 'BEGIN draw'
        yield 'PASS device name=Adreno 650 (Arcturus'
        yield 'BEGIN draw source'
        yield 'BEGIN draw pipeline'
        for draws, count, outside, blended, rejected, far in DRAW_COUNTS:
            yield f'BEGIN triangles draws={draws}'
            yield 'PASS draw-blit completed'
            yield (f'PASS triangles draws={draws} size=1536x448 checked={count} outside={outside} '
                   f'blend={blended} depth-rejected={rejected} far={far}')
        yield 'END draw PASS'
        return
    ui = mode in ('ui', 'resume')
    for cycle in range(1, 3 if mode == 'resume' else 2):
        if cycle > 1:
            yield 'BACKGROUND cycle=1'
        name = f'ui cycle={cycle}' if ui else 'offscreen'
        yield f'BEGIN {name}' + ('' if ui else f' compute={int(mode != "clear")}')
        yield 'PASS device name=Adreno 650 (Arcturus'
        for index, pixel in enumerate(('ffffff00', 'ff00ffff')):
            yield 'PASS clear-blit completed'
            yield f'PASS pixels pass={index} count=2079 bgra={pixel}'
        yield 'PASS present-request completed' if ui else 'SKIP present headless'
        if mode == 'clear':
            yield 'SKIP compute disabled'
        else:
            yield 'PASS dispatch completed'
            yield 'PASS compute groups=64 count=1024'
        yield f'END {name} PASS'


def verify(lines, mode):
    # The loader writes the tail of a ring first, then replays saved lines and
    # the kernel message buffer. A late PASS in the tail may precede BEGIN.
    want = list(expected(mode))
    device = want[1]
    sections = [[]]
    pid = failure = None
    started = False
    for line in lines:
        if line.startswith('== XNULOADER run'):
            if started or pid is not None:
                raise ValueError('multiple boots in one capture')
            started = True
        if line.startswith(('--- kept lines ', '--- end of kept lines ',
                            '--- kernel message buffer ', '== END OF LOG ==')):
            sections.append([])
            continue
        m = re.search(r'ArcCheck\[(\d+)\] ((?:BEGIN|END|PASS|FAIL|SKIP|BACKGROUND) .+)', line)
        if not m:
            continue
        current, marker = m.groups()
        if pid is None:
            pid = current
        elif current != pid:
            raise ValueError('multiple processes in one capture')
        if marker.startswith('FAIL '):
            raise ValueError(marker[5:])
        if marker.endswith(' FAIL'):
            failure = marker
        if marker.startswith('BEGIN compute '):
            continue
        if marker.startswith(device + ' '):
            marker = device
        sections[-1].append(marker)
    if failure:
        raise ValueError(failure)

    # Never supply a missing marker. Allow a truncated kept prefix only
    # when the ring covers its end and every remaining step of the same run.
    prefix = suffix = matched = 0
    for section in sections:
        common = 0
        for step, found in zip(want, section):
            if step != found:
                break
            common += 1
        if common == len(want):
            return pid
        matched = max(matched, common)
        if common == len(section):
            prefix = max(prefix, common)
        if section == want[-len(section):]:
            suffix = max(suffix, len(section))
    if prefix + suffix > len(want):
        return pid
    raise ValueError(f'incomplete or out of order at {want[matched]!r}')


def measurements(lines, pid):
    """Validate the measured data independently of the requested rate."""
    wanted = ('callback-us', 'link-stamp-us', 'link-target-span-us', 'link-duration-us',
              'extra-link-slots', 'callback-to-commit-us', 'commit-to-handler-us')
    prefix = f'ArcCheck[{pid}] FPS request='
    records = {}
    for line in lines:
        if prefix not in line:
            continue
        req, _, body = line.partition(prefix)[2].partition(' ')
        if req not in ('0', '60', '120'):
            continue
        key = body.partition(' ')[0]
        if key.startswith('target-count='):
            key = 'counts'
        elif key not in wanted:
            continue
        values = dict(re.findall(r'([a-z0-9-]+)=(\d+)(?= |$)', body))
        if len(values) > len(records.get((int(req), key), {})):
            records[int(req), key] = {k: int(v) for k, v in values.items()}
    for req in (0, 60, 120):
        try:
            t = records[req, 'counts']
            n, done = t['callbacks'], t['completed']
            if (t['target-count'] != req * 6 or t['failed'] or done < 3 or t['submitted'] != done or
                    t['busy'] + t['nil-drawable'] + done != n or
                    not t['complete-in-window'] <= t['submit-in-window'] <= done):
                raise ValueError(f'inconsistent counters for request={req}')
            for name in wanted:
                v = records[req, name]
                count = v['n']
                if not v['p50'] <= v['p95'] <= v['p99'] <= v['max'] or count > n:
                    raise ValueError(f'inconsistent {name} quantiles for request={req}')
                if ((name == 'callback-us' and count != n-1) or
                        (name in ('link-stamp-us', 'link-target-span-us') and not count) or
                        (name in ('callback-to-commit-us', 'commit-to-handler-us') and count != done)):
                    raise ValueError(f'inconsistent {name} sample count for request={req}')
            print(f"ArcCheck request={req or 'default'} callbacks/s={n/6:.2f} "
                  f"submitted={done} completed-in-window={t['complete-in-window']} "
                  f"callback-us-p95={records[req, 'callback-us']['p95']}")
        except KeyError as error:
            raise ValueError(f'missing measurements for request={req} {error}') from error


def screenshot(path):
    """Read k27.py's single-IDAT, filter-0 RGB screenshots."""
    png = path.read_bytes()
    if len(png) < 57 or png[:8] != b'\x89PNG\r\n\x1a\n' or png[37:41] != b'IDAT':
        raise ValueError(f'{path.name} is not a k27 screenshot')
    w, h, depth, kind, _, _, interlace = struct.unpack_from('>IIBBBBB', png, 16)
    if (depth, kind, interlace) != (8, 2, 0) or not 0 < w*h <= 4096*4096:
        raise ValueError('unexpected screenshot format')
    n, = struct.unpack_from('>I', png, 33)
    if len(png) != 57+n or zlib.crc32(png[37:41+n]) != struct.unpack_from('>I', png, 41+n)[0]:
        raise ValueError('damaged screenshot data')
    stride = 1+3*w
    decoder = zlib.decompressobj()
    rows = decoder.decompress(png[41:41+n], h*stride+1)
    if not decoder.eof or len(rows) != h*stride or any(rows[::stride]):
        raise ValueError('unexpected or incomplete screenshot scanlines')
    return w, h, rows


def field(path):
    w, h, rows = screenshot(path)
    stride = 1+3*w
    green = blue = 0
    for y in (20, 35, 65, 80):
        for x in (20, 35, 65, 80):
            pos = (h*y//100)*stride + 1 + (w*x//100)*3
            r, g, b = rows[pos:pos+3]
            green += r < 65 and g >= 165 and g > b + 28 and b > 65
            blue += r < 65 and b >= 190 and b > g + 50 and g > 50
    return 'green' if green >= 14 else 'blue' if blue >= 14 else None


def label_groups(frame):
    """White marks in the centre strip. Return three translation-independent masks."""
    w, h, rows = frame
    stride = 1 + 3*w
    points = set()
    for y in range(h*46//100, h*54//100):
        row = 1 + y*stride
        for x in range(w//8, w - w//8):
            # Red is near zero on both field colours. Ignore their changes
            # underneath antialiased white text and the translucent panel.
            pos = row + 3*x
            if rows[pos] >= 172 and rows[pos+1] >= 150 and rows[pos+2] >= 150:
                points.add((x, y))
    if len(points) < 40:
        raise ValueError('no visible label in the centre band')
    xs = sorted(set(x for x, _ in points))
    ys = [y for _, y in points]
    gap = max(2, (max(ys)-min(ys)+1)//5)
    spaces = [r for l, r in zip(xs, xs[1:]) if r-l-1 >= gap]
    if len(spaces) != 2:
        raise ValueError('cannot isolate the three label groups')
    groups = []
    for start, stop in zip([xs[0]] + spaces, spaces + [w]):
        part = {(x, y) for x, y in points if start <= x < stop}
        top = min(y for _, y in part)
        groups.append({(x-start, y-top) for x, y in part})
    if not 8 <= len(groups[1]) < min(len(groups[0]), len(groups[2])):
        raise ValueError('missing central label glyph or its neighbours')
    return groups


def glyph_change(first, second):
    # Allow one pixel of rasterization jitter after aligning the top-left corners.
    overlap = max(sum((x+dx, y+dy) in second for x, y in first)
                  for dx in (-1, 0, 1) for dy in (-1, 0, 1))
    return 1 - 2*overlap / (len(first) + len(second))


def check_label_frames(first, second):
    left, middle, right = [glyph_change(a, b) for a, b in zip(label_groups(first), label_groups(second))]
    if max(left, right) > 0.15:
        raise ValueError('label neighbours changed, compare settled frames from the same phase')
    if middle < 0.20:
        raise ValueError('central label glyph unchanged after resume')
    print(f'ArcCheck label masks changed by {left:.1%}, {middle:.1%}, {right:.1%}')


def check_badge(frame, field_name):
    w, h, rows = frame
    first = field_name == 'green'
    for fraction in (25, 75):
        expected = (fraction == 25) == first
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                x = w*(fraction + 2*dx)//100
                y = h*40//100 + dy*w//50
                at = y*(1+3*w) + 1 + 3*x
                r, g, b = rows[at:at+3]
                if expected:
                    ok = r > 200 and b < 60 and (g < 60 if first else g > 200)
                else:
                    ok = r < 65 and (g > 165 and b < g if first else b > 190 and g < b)
                if not ok:
                    raise ValueError(f'probe badge or exposed field mismatch at {fraction}% on {field_name}')


def verify_shots(log, check_label=False, check_layer=False):
    if not log.name.endswith('-run.log'):
        raise ValueError('use the final k27 *-run.log for --shots')
    prefix = log.name[:-len('-run.log')]
    green = blue = None
    for png in sorted(log.parent.glob(prefix+'-shot-*.png')):
        kind = field(png)
        if kind == 'green' and blue is None:
            green = png
        elif kind == 'blue' and green is not None:
            blue = png
            if not (check_label or check_layer):
                break
    if not green or not blue:
        raise ValueError('missing green then blue fields in the screenshot sequence')
    print(f'ArcCheck green field in {green.name}, blue in {blue.name}')
    if check_label or check_layer:
        # The first green frame can still show Testing while the compiler runs.
        # Compare the last green before the transition with the last blue.
        frames = screenshot(green), screenshot(blue)
        if frames[0][:2] != frames[1][:2]:
            raise ValueError('screenshot size changed')
        if check_layer:
            check_badge(frames[0], 'green')
            check_badge(frames[1], 'blue')
            print('ArcCheck probe square moved from red on the left to yellow on the right')
        if check_label:
            check_label_frames(*frames)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--mode', choices=('offscreen', 'clear', 'draw', 'ui', 'resume', 'fps'), default='offscreen')
    parser.add_argument('--shots', action='store_true', help='check green then blue in the same k27 run')
    parser.add_argument('--check-label', action='store_true', help='also require a change in the central glyph mask')
    parser.add_argument('--check-layer', action='store_true', help='also require the ARC_UI_PROBE square to move')
    args = parser.parse_args()
    shots = args.shots or args.check_label or args.check_layer
    if shots and args.mode != 'resume':
        parser.error('screenshot checks need --mode resume')
    try:
        lines = args.log.read_text(errors='replace').splitlines()
        pid = verify(lines, args.mode)
        if args.mode == 'fps':
            measurements(lines, pid)
        if shots:
            verify_shots(args.log, args.check_label, args.check_layer)
    except (OSError, ValueError, zlib.error) as error:
        parser.exit(1, f'ArcCheck FAIL {error}\n')
    print(f'ArcCheck PASS {args.mode} markers')
