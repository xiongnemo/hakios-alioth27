#!/usr/bin/env python3
"""Recover private A650 requests, then replay from local metallibs, never from harvested binaries."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

NAME = re.compile(r'[a-f0-9]{8}-(?:[a-f0-9]{32}\.(?:stage|kernel)|fold-[a-f0-9]{16}\.stage)')


def require(ok, why):
    if not ok:
        raise ValueError(why)


def add_profile(parser):
    parser.add_argument('--apple3', choices=('0', '1'), help='override the worker Apple3 setting')
    parser.add_argument('--icb-gpu', choices=('0', '1'), help='override the worker GPU ICB setting')


def worker(args):
    cmd = [args.host]
    for key, value in (('--apple3', args.apple3), ('--icb-gpu', args.icb_gpu)):
        if value is not None:
            cmd.extend([key, value])
    return cmd


def run(host, *args, stdin=''):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(('ARCTURUS_ENGINE_', 'IR3_', 'MESA_', 'NIR_'))}
    return subprocess.run([*host, *args], input=stdin, env=env, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=90, check=True).stdout


def local(root, name):
    require(isinstance(name, str) and name and not Path(name).is_absolute()
            and '..' not in Path(name).parts and not any(c in name for c in '\n\r\0'), 'unsafe path')
    path = (root/name).resolve(strict=True)
    require(root in path.parents and path.is_file(), 'not a local file')
    return path


def digest(path):
    with path.open('rb') as stream:
        h = hashlib.sha256()
        for block in iter(lambda: stream.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def parse(row):
    """Return input locators and ordered scalar arguments. An R1 row is limited before parsing."""
    require(0 < len(row) <= 65536, 'row length')
    tokens = iter(row.split())

    def num(limit=0xffffffff):
        word = next(tokens)
        require(re.fullmatch('[0-9]{1,20}', word) and int(word) <= limit, 'invalid integer')
        return int(word)

    def module():
        length, h = num(256 << 20), num(2**64-1)
        require(length, 'empty module')
        fc = [[num(), *(num(2**64-1) for _ in range(4))] for _ in range(num(4096))]
        return (length, h), fc

    require(next(tokens) == 'R1', 'request version')
    kind = next(tokens)
    primary = module()
    links = []
    for _ in range(num(256)):
        scoped = num(1)
        name = bytes.fromhex(next(tokens)).decode('utf8')
        require(name and len(name) <= 4096 and not any(c.isspace() or c == '\0' for c in name), 'link name')
        links.append((scoped, name, module()))
    if kind == 'S':
        ibo, samples, binding, length = num(255), num(4), num(255), num(256)
        require(samples in (1, 2, 4), 'sample count')
        mask = [num(1) for _ in range(length)]
        values = [num(255) if bit else 0 for bit in mask]
        suffix = [ibo, samples, binding, length, length, *values, *mask]
    elif kind == 'K':
        suffix = [num(1), num(1)]
        if suffix[1]:
            suffix += [num(), num()]
            for _ in range(2):
                count = num(31)
                suffix += [count, *(num() for _ in range(4*count))]
    else:
        require(kind == 'F', 'kind')
        suffix = [num(255), num(256)]
    require(next(tokens, None) is None, 'trailing data')
    return kind, primary, links, suffix


def encode(row, sources):
    kind, main, links, suffix = parse(row)
    require(len(sources) == 1+len(links), 'extra sources')

    def span(i, mod):
        (length, _), _fc = mod
        path, offset, size = sources[i]
        require(length == size, 'source size')
        return f'{offset} {size} {path}\n'

    def constants(mod):
        fc = mod[1]
        return ' '.join(str(n) for n in [len(fc)] + [v for item in fc for v in item]) + ' '

    request = kind + ' ' + span(0, main) + constants(main) + str(len(links)) + ' '
    for i, (scoped, name, mod) in enumerate(links, 1):
        request += str(scoped) + ' ' + constants(mod) + name + ' ' + span(i, mod)
    return request + ' '.join(map(str, suffix)) + '\n'


def recover(args, generation):
    directory = args.reference
    files = sorted(p.name for p in directory.iterdir() if NAME.fullmatch(p.name) and p.name.startswith(generation+'-'))
    require(files, 'no reference for this generation')
    wanted = {n for n in files if '-fold-' not in n}
    rows, hints, simple, by_name, stats = {}, set(), {}, set(), Counter()
    for key in files:
        path = directory/(key+'.req')
        if path.exists():
            require(path.stat().st_size <= 65536, 'large sidecar')
            row = path.read_text().strip()
            kind, mod, links, _ = parse(row)
            require(key.endswith('.kernel') == (kind == 'K') and ('-fold-' in key) == (kind == 'F'), 'sidecar kind')
            hints.add(mod[0])
            hints.update(link[2][0] for link in links)
            rows[key] = row
    names = run(args.host, 'describe', stdin=''.join(f'{directory/k}\n' for k in sorted(wanted))).splitlines()
    require(len(names) == len(wanted), 'description count')
    known = dict(zip(sorted(wanted), names))
    candidates = defaultdict(set)
    for lib in sorted(set(args.libraries.read_text().splitlines())):
        try:
            path = local(args.root, lib)
            table = run(args.host, 'index', path)
        except (OSError, subprocess.SubprocessError, ValueError):
            stats['absent_or_unsupported_library'] += 1
            continue
        stats['libraries'] += 1
        for line in table.splitlines():
            stage, name, off, size, fingerprint, *keys = line.split()
            by_name.add(name)
            hint = (int(size), int(fingerprint,16))
            if not (hint in hints or wanted.intersection(keys)):
                continue
            source = (str(path.relative_to(args.root)), int(off), int(size), name)
            candidates[hint].add(source)
            for split, key in enumerate(keys):
                if key in wanted and key not in rows:
                    kind = 'K' if stage == '2' else 'S'
                    extras = f'{split} 0' if kind == 'K' else '0 1 0 0'
                    simple[key] = f'R1 {kind} {hint[0]} {hint[1]} 0 0 {extras}'
    manifest = {'format': 1, 'generation': generation, 'entries': {}, 'libraries': {}}
    for key in files:
        row = rows.get(key) or simple.get(key)
        if not row:
            stats['no_fold_inputs' if key not in known else
                  'other_inputs' if known[key] in by_name else 'no_name_in_catalogue'] += 1
            continue
        _, mod, links, _ = parse(row)
        parts, spans = [], []
        for hint, _ in [mod] + [link[2] for link in links]:
            if not candidates[hint]:
                break
            # Recognize duplicate libraries only if the actual bytes agree.
            choices = sorted(candidates[hint])
            hashes = set()
            for lib, offset, size, fn in choices:
                with local(args.root, lib).open('rb') as f:
                    f.seek(offset)
                    hashes.add(hashlib.sha256(f.read(size)).hexdigest())
            require(len(hashes) == 1, 'ambiguous module')
            lib, offset, size, fn = next((s for s in choices if s[3] == known.get(key)), choices[0])
            parts.append([lib, offset, size, bytes.fromhex(fn).decode(), hashes.pop()])
            spans.append((local(args.root,lib), offset, size))
        if len(parts) != len(links)+1:
            stats['missing_source'] += 1
            continue
        require(run(args.host, 'key', stdin=encode(row, spans)).strip() == key, 'request does not name original')
        for lib, *_ in parts:
            if lib not in manifest['libraries']:
                manifest['libraries'][lib] = digest(local(args.root, lib))
        manifest['entries'][key] = [row, parts]
        stats['captured' if key in rows else 'inferred'] += 1
    with args.recipe.open('x') as out:
        json.dump(manifest, out, indent=1, sort_keys=True)
    stats['reference'] = len(files)
    print(json.dumps(stats, sort_keys=True))
    return len(manifest['entries']) != len(files)


def compare(old, new, key):
    if old == new:
        return 'identical'
    if '-fold-' in key:
        return 'fold_diff'
    header = 1064 if key.endswith('.kernel') else 1664

    def pieces(data):
        require(len(data) >= header+4, 'short serialization')
        end = header + 4 + 4*int.from_bytes(data[header:header+4], 'little')
        require(end <= len(data), 'word extent')
        return data[:header], data[header+4:end], data[end:]

    return '+'.join(n for n,a,b in zip(('descriptor','words','trailer'),pieces(old),pieces(new)) if a != b)


def replay(args, generation):
    recipe = json.loads(args.recipe.read_text())
    require(recipe['format'] == 1 and recipe['entries'], 'empty or unknown format')
    oldgen = recipe['generation']
    require(re.fullmatch('[0-9a-f]{8}', oldgen), 'generation')
    require(args.out and not args.out.exists(), 'fresh output required')
    libraries = {}
    for lib, expected in recipe['libraries'].items():
        p = local(args.root, lib)
        require(digest(p) == expected, 'library changed')
        libraries[lib] = p
    stats, results = Counter(), {}
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out.parent) as scratch:
        target = Path(scratch)/'out'
        target.mkdir(mode=0o700)
        for key,(row,parts) in recipe['entries'].items():
            require(NAME.fullmatch(key) and key.startswith(oldgen+'-'), 'key')
            spans = []
            for lib, off, size, _fn, sha in parts:
                path = libraries[lib]
                require(0 <= off < off+size <= path.stat().st_size <= 256 << 20, 'bad span')
                with path.open('rb') as f:
                    f.seek(off)
                    require(hashlib.sha256(f.read(size)).hexdigest() == sha, 'module changed')
                spans.append((path, off, size))
            protocol = encode(row, spans)
            with tempfile.TemporaryDirectory(dir=scratch) as one:
                try:
                    name = run(args.host, 'emit', one, stdin=protocol).strip()
                except subprocess.SubprocessError:
                    results[key] = 'compile_failed'
                    stats['compile_failed'] += 1
                    continue
                require(NAME.fullmatch(name) and name.startswith(generation+'-'), 'worker output name')
                require(oldgen != generation or name == key, 'key mismatch')
                new = Path(one)/name
                require(new.is_file(), 'worker output missing')
                category = 'unverified'
                if args.reference:
                    old = local(args.reference.resolve(), key)
                    category = compare(old.read_bytes(), new.read_bytes(), key)
                stats[category] += 1
                results[key] = category
                if category == 'identical' or (not args.reference and args.candidates):
                    dest = target/name
                    require(not dest.exists() or dest.read_bytes() == new.read_bytes(), 'conflicting results')
                    if not dest.exists():
                        new.rename(dest)
        if args.report:
            with args.report.open('x') as report:
                json.dump(results, report, sort_keys=True, indent=1)
        target.rename(args.out)
    print(json.dumps(stats, sort_keys=True))
    return stats['identical'] != len(results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operation', choices=['recover', 'replay'])
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--host', type=Path, required=True)
    parser.add_argument('--libraries', type=Path, help='one IPSW-relative path per line')
    parser.add_argument('--recipe', type=Path, required=True)
    parser.add_argument('--reference', type=Path, help='private cache with optional .req files')
    parser.add_argument('--out', type=Path, help='new directory for verified output')
    parser.add_argument('--report', type=Path, help='private per-key verdicts')
    parser.add_argument('--candidates', action='store_true', help='only without reference, never exits as verified')
    add_profile(parser)
    args = parser.parse_args()
    args.host = worker(args)
    os.umask(0o077)
    args.root = args.root.resolve(strict=True)
    if args.operation == 'recover':
        require(args.libraries and args.reference, 'need libraries and reference')
    else:
        require(bool(args.reference) != args.candidates, 'choose reference or candidates')
    generation = run(args.host, 'info').split()[0]
    require(re.fullmatch('[0-9a-f]{8}', generation), 'worker generation')
    return 3 if (recover if args.operation == 'recover' else replay)(args,generation) else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError, TypeError, IndexError, StopIteration, subprocess.SubprocessError) as e:
        sys.exit('seed replay refused: ' + type(e).__name__)
