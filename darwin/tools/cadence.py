#!/usr/bin/env python3
"""Measure driver completion intervals for the six actions in rc.jobs.cadence.

Boot with fb_cadence=1. Before the first action run
  python3 darwin/tools/cadence.py --follow RUN.log --save RUN.cad
while the host refreshes RUN.log.live and ultimately writes RUN.log. Only
cadence and marker records enter RUN.cad. Replay it or a set of snapshots
from that same boot with cadence.py RUN.cad [RUN.log ...].

Each rwtouch mark uses the same clock as the driver's swap completion.
A burst begins and ends with at least three consecutive gaps shorter than
2.5 advertised periods, including a 60 Hz application on a 120 Hz display.
Trim idle time at the edges only. Keep every gap between bursts, even if it
contains a pause. Report the untrimmed window too. Bin intervals by nearest
period (ties up). These are estimates of driver pacing. A latch count, panel
transfer count and visual check are still required for actual scanout.
"""
import argparse
from bisect import bisect_left, bisect_right
from pathlib import Path
import re
import sys
import time

PHASES = ('unlock', 'calculator', 'settings', 'scroll', 'return', 'home')
RECORD = re.compile(rb'fb-(?:mark: [a-zA-Z0-9_-]{1,48} [0-9]{1,18}|cad:(?: [0-9]{1,18}){10})(?=[\r\n])')


def read_records(logs, follow, save):
    seen = set()

    def take(path):
        try:
            data = path.read_bytes()
        except FileNotFoundError:
            if follow:
                return
            raise
        for match in RECORD.finditer(data):
            rec = match.group()
            if rec not in seen:
                seen.add(rec)
                if save:
                    save.write(rec + b'\n')
        if save:
            save.flush()

    if follow:
        log, = logs
        live = Path(str(log) + '.live')
        deadline = time.monotonic() + 1200
        while True:
            take(live)
            if log.exists() and log.stat().st_size:
                time.sleep(2)
                take(log)
                break
            if time.monotonic() >= deadline:
                raise ValueError('no final log within 20 minutes')
            time.sleep(3)
    else:
        for path in logs:
            take(path)
    return seen


def decode(records):
    marks, batches = {}, {}
    for raw in records:
        key, label, *values = raw.decode('ascii').split()
        if key == 'fb-mark:':
            if label in marks:
                raise ValueError('conflicting mark ' + label)
            marks[label] = int(values[0])
        else:
            end = int(label)
            rate, *stamps = map(int, values)
            if end in batches or not end or end % 8 or len(stamps) != 8 or not 1 <= rate <= 240:
                raise ValueError('invalid or conflicting batch ' + label)
            batches[end] = (rate, stamps)
    frames = []
    for end, (rate, stamps) in sorted(batches.items()):
        frames.extend((stamp, end - 7 + i, rate) for i, stamp in enumerate(stamps))
    if any(a[0] >= b[0] for a, b in zip(frames, frames[1:])):
        raise ValueError('non-increasing timestamps, check for mixed boots')
    return marks, frames


def measure(frames, start, end, expect=None):
    if start >= end:
        raise ValueError('end does not follow start')
    stamps = [f[0] for f in frames]
    lo, hi = bisect_left(stamps, start), bisect_right(stamps, end)
    if not lo or hi == len(frames):
        raise ValueError('capture does not bracket both markers')
    before, after = frames[lo - 1], frames[hi]
    if after[1] - before[1] != hi - lo + 1:
        raise ValueError('lost swap batches in window')
    hz = before[2]
    if (expect and hz != expect) or any(f[2] != hz for f in frames[lo:hi+1]):
        raise ValueError('unexpected or mixed advertised rate')
    raw = [b - a for a, b in zip(stamps[lo:hi], stamps[lo+1:hi])]
    anchors = [i for i in range(len(raw) - 2) if max(raw[i:i+3]) * hz < 2500000]
    if not anchors:
        raise ValueError('no sustained burst in %d completions' % (hi - lo))
    first, last = anchors[0], anchors[-1] + 3
    gaps = raw[first:last]
    slots = [(gap * hz + 500000) // 1000000 for gap in gaps]
    return dict(hz=hz, frames=len(gaps) + 1, on=sum(s <= 1 for s in slots),
                late=slots.count(2), long=sum(s >= 3 for s in slots),
                p95=sorted(gaps)[(95 * len(gaps) - 1) // 100], worst=max(gaps),
                raw_frames=hi - lo, raw_max=max(raw), first=stamps[lo] - start,
                trim_start=stamps[lo + first] - start, trim_end=end - stamps[lo + last],
                fps=1e6 * len(gaps) / sum(gaps))


def report(records, expect=None):
    marks, frames = decode(records)
    print('Driver completion intervals (us). Counts are intervals, frames include the first.')
    failed, previous = False, -1
    for phase in PHASES:
        try:
            start, end = marks[phase + '-start'], marks[phase + '-end']
            if start <= previous:
                raise ValueError('overlapping or out-of-order actions')
            previous = end
            result = measure(frames, start, end, expect)
            print(phase, ('{hz}Hz frames={frames} fps={fps:.1f} on={on} +1={late} +2_or_more={long} '
                          'p95={p95} max={worst} raw={raw_frames} raw_max={raw_max} '
                          'first={first} trim_us={trim_start}/{trim_end}').format(**result))
        except (KeyError, ValueError) as error:
            print(phase, 'incomplete', error)
            failed = True
    return int(failed)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('logs', nargs='+', type=Path)
    parser.add_argument('--follow', action='store_true')
    parser.add_argument('--save', type=Path, help='create a new file containing only the timing records')
    parser.add_argument('--hz', type=int, choices=(60, 120), help='require this advertised rate')
    args = parser.parse_args()
    if args.follow and len(args.logs) != 1:
        parser.error('--follow takes one final log path')
    try:
        if args.save:
            with args.save.open('xb') as save:
                records = read_records(args.logs, args.follow, save)
        else:
            records = read_records(args.logs, args.follow, None)
        return report(records, args.hz)
    except (ValueError, OSError) as error:
        print('cadence:', error, file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
