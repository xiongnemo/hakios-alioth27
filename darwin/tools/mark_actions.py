#!/usr/bin/env python3
"""Add timed, named intervals to a foreground rwtouch / to_bench rc.jobs tour.

Each interval includes the wait already following its gesture, so it covers
updates after the touch ends. The label says what was requested. A screenshot
or SpringBoard acknowledgement is still needed to confirm the response.
"""
import argparse
from pathlib import Path
import re

TOUCH = '/hakios/bin/rwtouch'
EXPORT = '/hakios/bin/to_bench'
MAX_WORDS = 63                   # init/init.c run_command()
ARITY = {'tap': 2, 'hold': 3, 'swipe': 4, 'button': 1, 'open': 1, 'wait': 1,
         'flick': 5, 'zigzag': 5, 'drag': 6}


def action(parts, panel):
    verb = parts[0]
    if verb == 'open':
        # Do not include arbitrary parameters or third-party identifiers.
        app = parts[1][len('com.apple.'):] if parts[1].startswith('com.apple.') else 'app'
        if not re.fullmatch('[a-zA-Z0-9_-]{1,22}', app):
            app = 'app'
        return 'open-' + app.lower(), None
    if verb == 'button':
        if parts[1] not in ('lock', 'home', 'volup', 'voldown'):
            raise ValueError('unknown button')
        return 'button-' + parts[1], None
    if verb != 'swipe':
        return verb, None
    x, y, to_x, to_y = map(float, parts[1:5])
    if abs(to_x - x) > abs(to_y - y):
        return ('swipe-left' if to_x < x else 'swipe-right'), None
    if y < 0.05 and to_y > 0.4:
        name = 'control-center' if x >= 0.75 else 'notification-center'
        return name + '-open', name
    if y >= 0.9 and to_y < 0.8:
        if panel:
            return panel + '-close', None
        if to_y <= 0.35:
            return 'unlock', None
        return ('switcher' if len(parts) > 5 and int(parts[5]) >= 600 else 'home'), None
    if (y, to_y) == (0.4, 0.7):
        return 'search-pull', 'search'
    return ('swipe-up' if to_y < y else 'swipe-down'), None


def steps(words):
    i = 0
    while i < len(words):
        key = words[i]
        if key not in ARITY:
            raise ValueError('expected an unmarked tour with supported gestures')
        j = i + 1 + ARITY[key]
        if j > len(words):
            raise ValueError('short touch command')
        if key in ('swipe', 'button', 'drag', 'zigzag') and j < len(words) and words[j][:1].isdigit():
            if not words[j].isdigit() or int(words[j]) <= 0:
                raise ValueError('invalid optional duration')
            j += 1
        yield words[i:j]
        i = j


def annotate(source):
    result = []
    serial = 0
    panel = None

    def label(name):
        nonlocal serial
        serial += 1
        return 'a%03d-%s' % (serial, name)

    for line in source.splitlines():
        words = line.split()
        if not words or words[0] not in (TOUCH, EXPORT):
            result.append(line)
            continue
        if '&' in words or '>>' in words or len(words) > MAX_WORDS:
            raise ValueError('need foreground tour commands of at most 63 words without redirection')
        if words[0] == EXPORT:
            tag = label('to_bench')
            result.extend([f'{TOUCH} mark {tag}-start', line, f'{TOUCH} mark {tag}-end'])
            continue
        # Group each action with any following waits. Keep the same process
        # for adjacent steps unless adding the marks would exceed argv.
        groups = []
        for parts in steps(words[1:]):
            if parts[0] == 'wait':
                if not groups:
                    groups.append((None, []))
                groups[-1][1].extend(parts)
            else:
                name, panel = action(parts, panel)
                groups.append((label(name), parts))
        batch = [TOUCH]
        for tag, command in groups:
            if tag:
                command = ['mark', tag + '-start', *command, 'mark', tag + '-end']
            if len(command) + 1 > MAX_WORDS:
                raise ValueError('action and its waits do not fit in argv')
            if len(batch) + len(command) > MAX_WORDS:
                result.append(' '.join(batch))
                batch = [TOUCH]
            batch.extend(command)
        if len(batch) == 1:
            raise ValueError('empty touch command')
        result.append(' '.join(batch))
    if not serial:
        raise ValueError('no tour actions')
    text = '\n'.join(result) + '\n'
    if len(text.encode()) >= 65536 or '\0' in text:
        raise ValueError('invalid or oversized job list')
    return text


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('output', type=Path, help='new file, never the original rc.jobs')
    args = p.parse_args()
    try:
        text = annotate(args.source.read_text(encoding='utf-8'))
        with args.output.open('x', encoding='utf-8') as out:
            out.write(text)
    except (ValueError, OSError) as exc:
        p.error(str(exc))


if __name__ == '__main__':
    main()
