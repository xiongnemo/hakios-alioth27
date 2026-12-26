#!/usr/bin/env python3
"""Check the stock application tour's launch requests and optional in-process GPU evidence."""

import argparse
from pathlib import Path
import re

BUNDLES = ('com.apple.calculator', 'com.apple.Preferences', 'com.apple.calculator')
OPEN = re.compile(r'hakios: open: (\S+) (NOT opened|opened)\b')
ENGINE = re.compile(r'ArcturusEngine\[(Calculator|Preferences) (\d+)\]: (.*)')
CRASH = re.compile(r'hakios: crash (Calculator|Preferences|SpringBoard|backboardd)\[')


def verify(lines, require_gpu=False):
    # The loader replays selected records after its ring. A sequence must be
    # complete in one section, never spliced together from partial copies.
    opens = [[]]
    devices, submitted = set(), set()
    boots = 0
    for line in lines:
        if line.startswith('== XNULOADER run'):
            boots += 1
            if boots > 1:
                raise ValueError('more than one boot in the log')
        if line.startswith(('--- kept lines ', '--- end of kept lines ', '--- kernel message buffer ')):
            opens.append([])
        crash = CRASH.search(line)
        if crash:
            raise ValueError(f'{crash[1]} crashed')
        result = OPEN.search(line)
        if result and result[1] in BUNDLES:
            if result[2] != 'opened':
                raise ValueError(f'SpringBoard refused {result[1]}')
            opens[-1].append(result[1])
        gpu = ENGINE.search(line)
        if gpu:
            app, pid, detail = gpu.groups()
            if detail.startswith('device: Adreno 650 ') and 'chip 0x6050002)' in detail:
                devices.add((app, pid))
            if re.search(r'^fps: .*?, [1-9]\d* command buffers?\); GPU busy ', detail):
                submitted.add((app, pid))
    if not any(tuple(section) == BUNDLES for section in opens):
        raise ValueError('missing the three ordered SpringBoard open acknowledgements')
    active = {app for app, pid in submitted & devices}
    if require_gpu:
        missing = {'Calculator', 'Preferences'} - active
        if missing:
            raise ValueError('missing A650 device and command-buffer evidence for ' + ', '.join(sorted(missing)))
    return active


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('log', type=Path)
    cli.add_argument('--require-app-gpu', action='store_true')
    args = cli.parse_args()
    try:
        apps = verify(args.log.read_text(errors='replace').splitlines(), args.require_app_gpu)
    except (OSError, ValueError) as error:
        cli.exit(1, f'Application tour incomplete ({error})\n')
    print('SpringBoard acknowledged Calculator, Settings, Calculator')
    print('Applications with A650 command buffers', ', '.join(sorted(apps)) or 'none recorded')
    print('Check the foreground views, scroll and return to Home in the screenshots')
