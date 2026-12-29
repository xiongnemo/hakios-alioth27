#!/usr/bin/env python3
"""Dry-run A650 GMEM policies on captured frP tables, one flag at a time.

Run on the final log; adjoining .live is joined by fence and pass, never by
timestamp proximity. edK/edU supply coverage only. The interval is a bound
on the sampled jobs, not a prediction for unlogged frames. The upper time
is the impossible ideal in which the *entire* candidate pass is free.
--require rejects a launch with no candidates. Exit 3 means insufficient
data, 2 means invalid input. --detail lists pass identities and vetoes.
"""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import re
import sys

FLAGS = ('plain', 'five', 'aux', 'short', 'span', 'single')
PASS = re.compile(
    r'frP: q=(\d+) p=(\d+)/(\d+) k=(\d+) (\d+)x(\d+) fmt=(\d+) s=(\d+) d=(\d+) '
    r'f=(\d+) t=(\d+) us=(\d+) fs=(\d+) prev=\d+ src=[a-f0-9]+ in=(\d+)x(\d+)/\d+ '
    r'ls=(\d\d) gm=[a-f0-9]+/[a-f0-9]+ px=(\d+) cond=\d+ changed=\d+ '
    r'fx=\d+/\d+/\d+ route=(.) x=([a-f0-9]+) end=[a-f0-9]+!')
EXTRA = re.compile(r'frP: (plain|five|aux|span|short|single) q=(\d+) (?:p=(\d+) )?([^!\n\r]{1,340})!')
MARK = re.compile(r'fb-mark: ([A-Za-z0-9_-]+)-(start|end) (\d+)(?=[\r\n])')
SUB = re.compile(r'tl: Q (\d+) at (\d+): \d+ buffers, \d+ big, \d+ words')
COST = re.compile(r'ed([UK]): q=(\d+) [^!\r\n]{10,300}!')
KEYS = 'q p n kind w h fmt samples d f t us fs iw ih ls px'.split()


def unique(dst, key, value):
    if dst.setdefault(key, value) != value:
        raise ValueError('conflicting records at %s' % (key,))


def parse(text):
    jobs, details, sizes, times, marks = defaultdict(dict), {}, {}, {}, {}
    for m in PASS.finditer(text):
        a = dict(zip(KEYS, map(int, m.groups()[:17])))
        a.update(route=m[18], x=int(m[19], 16))
        q, p = a['q'], a['p']
        if (not 0 <= p < a['n'] <= 64 or a['d'] < a['f'] or
                (a['kind'] == 0 and ((a['route'] == 'G') != bool(a['t']) or a['route'] not in 'GSH'))):
            raise ValueError('bad pass counters at q%d' % q)
        unique(sizes, q, a['n'])
        unique(jobs[q], p, a)
    for flag, q, p, fields in EXTRA.findall(text):
        if (not p) != (flag == 'short'):
            raise ValueError('missing or unexpected pass index')
        unique(details, (int(q), int(p or -1), flag), dict(re.findall(r'(\w+)=([^ ]+)', fields)))
    for q, start in SUB.findall(text):
        unique(times, int(q), int(start))
    for label, edge, stamp in MARK.findall(text):
        unique(marks, (label, edge), int(stamp))
    windows = [(start, marks[name, 'end'], name) for (name, edge), start in marks.items()
               if edge == 'start' and (name, 'end') in marks]
    cost = {k: {int(q) for kind, q in COST.findall(text) if kind == k} for k in 'UK'}
    cut = sorted(q for q in jobs if len(jobs[q]) != sizes[q])
    for q in cut:
        del jobs[q]
    for q in jobs:
        labels = [name for lo, hi, name in windows if lo <= times.get(q, -1) < hi]
        if len(labels) > 1:
            raise ValueError('ambiguous action at q%d' % q)
        for p, a in jobs[q].items():
            a['action'] = labels[0] if labels else '?'
            a['meta'] = {flag: details.get((q, p if flag != 'short' else -1, flag), {})
                         for flag in FLAGS}
    return jobs, cut, cost


def short_shape(a):
    return (a['kind'], a['w'], a['h'], a['fmt'], a['samples'], a['ls']) == (0, 320, 320, 115, 1, 21)


def classify(flag, a, siblings):
    """Mirror observable necessary conditions in render.cpp, never infer missing state."""
    m = a['meta'][flag]
    d, f, t = a['d'], a['f'], a['t']
    tiles = t > 0 and a['route'] == 'G'
    bound = a['iw'] or a['ih']
    if flag == 'short':
        if not short_shape(a) or d != 1 or f or bound or t > 4 or a['x'] & 22:
            return 'no', 'shape'
        # The trial emits totals per q, not a result for each pass.
        if m:
            count = sum(short_shape(b) for b in siblings)
            n, trial, actual = (int(m[k]) for k in ('seen', 'trial', 'fused'))
            if not 0 <= actual <= trial <= n or n != count:
                raise ValueError('inconsistent short summary')
            if not actual:
                return 'no', 'short-veto-' + m['veto']
            if actual == count:
                return 'hit', 'fused'
        if tiles and not m:
            return 'no', 'already-GMEM'
        return 'maybe', 'missing-CCU-MRT-alias-state'
    if (a['kind'], a['w'], a['h'], a['fmt'], a['samples'], a['ls']) != (0, 1080, 2400, 80, 1, 11):
        return 'no', 'shape'
    if not d or a['x'] & 6:
        return 'no', 'query-or-write'
    if flag == 'single':
        if not (8 <= d <= 11 and f == 1 and a['fs'] <= 128) or a['x'] & 16:
            return 'no', 'shape-or-alias'
        if m:
            if not (m.get('from') == '10' and m.get('changed') == '1' and a['route'] == 'S'):
                raise ValueError('invalid single route')
            return 'hit', 'direct-single-fetch'
        if not tiles or t != 10 or a['px'] != 1088 * 2400:
            return 'no', 'not-ten-full-tiles'
        return 'maybe', 'missing-binding-and-attachment-state'
    if flag == 'plain':
        if not tiles or f >= d or (d == 1 and a['fs'] > 128):
            return 'no', 'route-or-fetch'
        # m.plain is populated only when the flag is actually on. A pass
        # with >16 draws can still have a changed prefix. fs is a maximum.
        if m:
            normal, fetch = (int(m[k], 16) for k in ('normal', 'fetch'))
            bits = (1 << min(16, d)) - 1
            if int(m['n']) != d or (normal | fetch) & ~bits or normal & fetch:
                raise ValueError('inconsistent plain masks')
            if normal:
                return 'hit', 'draw-mask-%x' % normal
            if fetch & 3 == 3:
                return 'no', 'two-fetch-prefix'
        return 'maybe', 'missing-per-draw-state'
    if flag == 'five':
        if d != 5 or f or bound or a['fs'] > 32 or a['x'] & 16:
            return 'no', 'shape'
        if m:
            if int(m['clear'], 16):
                return 'no', 'clear'
            if m['changed'] == '1':
                if m['ok'] != '1f/1' or t:
                    raise ValueError('invalid five route')
                return 'hit', 'forced-sysmem'
        if not tiles or a['px'] != 1088 * 2400:
            return 'no', 'already-sysmem-or-partial'
        return 'maybe', 'missing-slot-alias-area-state'
    if flag == 'aux':
        if not tiles or d < 60 or 2*f < d:
            return 'no', 'shape'
        if m:
            w, rd, discard, drop = (int(m[k], 16) for k in ('write', 'read', 'discard', 'drop'))
            before, after = map(int, m['tiles'].split('->'))
            aux = w & ~1
            if (before not in (30, 44) or after != t or max(w, rd, discard, drop) > 255 or
                    discard & 1 or (not drop and before != t) or
                    (drop and (rd != 1 or not w & 1 or drop != aux or drop & ~discard or t != 10))):
                raise ValueError('inconsistent aux result')
            if drop:
                return 'hit', 'dropped-%x' % drop
            if rd != 1:
                return 'no', 'read-mask-%x' % rd
            if not w & 1 or not aux or aux & ~discard:
                return 'no', 'not-discardable'
        if t not in (30, 44) or a['px'] != 1088 * 2400 or not a['x'] & 1:
            return 'no', 'no-extra-or-layout'
        return 'maybe', 'missing-edit-proof' if m else 'missing-aux-masks'
    if flag == 'span':
        if a['p'] or not tiles or t != 30 or not 60 <= d <= 256 or not 0 < 2*f < d or a['px'] != 1088 * 2400:
            return 'no', 'shape'
        if m and int(m['mode']):
            length = int(m['longest'])
            if not 0 <= length <= int(m['eligible']) <= d or int(m['first']) + length > d:
                raise ValueError('invalid span')
            if int(m['applied']):
                if length < 6 or int(m['applied']) != length:
                    raise ValueError('invalid applied span')
                return 'hit', 'applied'
            return 'no', 'trial-veto'
        return 'maybe', 'missing-contiguous-draw-mask'
    raise ValueError(flag)


def analyse(text, action=None, target=False):
    jobs, cut, cost = parse(text)
    selected = {q: group for q, group in jobs.items() if not action or group[0]['action'] == action}
    result = dict(mapped=len(jobs), partial=cut, selected=len(selected),
                  edK=len(cost['K']), edU=len(cost['U']), paired=len(cost['K'] & cost['U']),
                  passes=sum(map(len, selected.values())), flags={})
    for flag in FLAGS:
        rows, veto, upper, lower = [], Counter(), Counter(), Counter()
        for q, group in sorted(selected.items()):
            for p, a in sorted(group.items()):
                if target and flag == 'plain' and (a['d'], a['f']) not in ((5, 0), (8, 1), (11, 1)):
                    continue
                decision, reason = classify(flag, a, group.values())
                if decision == 'no':
                    veto[reason] += 1
                    continue
                rows.append(dict(q=q, p=p, action=a['action'], us=a['us'], tiles=a['t'],
                                 draws=a['d'], fetch=a['f'], decision=decision, reason=reason))
                upper[q] += a['us']
                lower[q] += decision == 'hit'
            # A partial short success identifies a count, not the pass indices.
            summary = group[0]['meta']['short']
            if flag == 'short' and summary:
                n = int(summary['fused'])
                if n > sum(r['q'] == q for r in rows):
                    raise ValueError('more short successes than possible passes')
                lower[q] = n
        cap = len(rows)
        if flag == 'short':
            cap = sum(int(g[0]['meta']['short']['fused']) if g[0]['meta']['short'] else
                      sum(r['q'] == q for r in rows) for q, g in selected.items())
        result['flags'][flag] = dict(proven=sum(lower.values()), possible=cap, jobs=len(upper),
                                     ceiling_us=max(upper.values(), default=0), veto=dict(veto), rows=rows)
    return result


def load(path):
    if path.name.endswith('.live'):
        raise ValueError('pass the final file, .live is joined automatically')
    text = path.read_text(encoding='utf-8', errors='replace')
    live = Path(str(path) + '.live')
    if live.exists():
        tail = live.read_text(encoding='utf-8', errors='replace')
        text += '\n' + tail[:tail.rfind('\n')+1]
    return text


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('logs', type=Path, nargs='+')
    cli.add_argument('--detail', action='store_true')
    cli.add_argument('--json', action='store_true')
    cli.add_argument('--action', help='exact fb-mark label, needs tl: Q')
    cli.add_argument('--target', action='store_true', help='plain only on the 5/0, 8/1 and 11/1 targets')
    cli.add_argument('--require', choices=FLAGS, help='exit 1 if this rule has zero candidates across all inputs')
    opt = cli.parse_args()
    data = []
    for path in opt.logs:
        report = analyse(load(path), opt.action, opt.target)
        data.append(dict(log=path.name, **report))
        if opt.json:
            continue
        print(path.name, 'edK/edU/pair={edK}/{edU}/{paired} full={mapped} partial={partial} selected={selected} passes={passes}'.format(**report))
        if not report['selected']:
            print(' INCONCLUSIVE: no complete selected jobs')
            continue
        for flag, s in report['flags'].items():
            print(' %-6s changed=%d..%d jobs<=%d free-pass-ceiling<=%d us/job' %
                  (flag, s['proven'], s['possible'], s['jobs'], s['ceiling_us']))
            if opt.detail:
                print('  reject', s['veto'])
                for r in s['rows']:
                    print('  {action} q{q}/p{p} d/f={draws}/{fetch} t={tiles} {us}us {decision} {reason}'.format(**r))
    if opt.json:
        print(json.dumps(data, indent=2))
    if not all(d['selected'] for d in data):
        return 3
    if opt.require and not any(d['flags'][opt.require]['possible'] for d in data):
        return 1
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError) as exc:
        print('invalid trace:', exc, file=sys.stderr)
        sys.exit(2)
