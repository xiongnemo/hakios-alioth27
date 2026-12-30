#!/usr/bin/env python3
"""Recover private A650 requests, then replay from local metallibs, never from harvested binaries."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
import mmap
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


AIR = re.compile(r'a1-([0-9a-f]{8})-([0-9a-f]{16})\.air')
CLIENTS = {'backboardd','SpringBoard','PosterBoard','MercuryPosterExtension',
           'WidgetRenderer_Default','iconservicesagent','SystemCheck'}


def labels(row):
    _, main, links, _ = parse(row)
    return [main[0], *(x[2][0] for x in links)]


def air_name(hint):
    return 'a1-%08x-%016x.air' % hint


def air_ok(name, data):
    if not (4 <= len(data) <= 2 << 20 and data[:4] in (b'BC\xc0\xde', b'\xde\xc0\x17\x0b')):
        return False
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return name == air_name((len(data),h))


def private_dir(path):
    # Fail closed even if the final file would be 0600.
    path = path.resolve(strict=True)
    st = path.stat()
    return path.is_dir() and st.st_uid == os.geteuid() and st.st_mode & 0o077 == 0


def source(args, lib):
    # No private AIR path in the IPSW tree. No arbitrary reference files.
    if lib.startswith('@A1/'):
        require(args.private_air and AIR.fullmatch(lib[4:]), 'need private AIR reference')
        return local(args.reference,lib[4:])
    return local(args.root,lib)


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


def embedded_spans(path, missing):
    """A container may expose only the first MTLB. Look for bounded LLVM
    wrappers of requested length, including at most 15 bytes of padding.
    Never guess a key or manufacture padding. The normal key, digest and
    byte-for-byte reference checks still apply.
    """
    sizes = {size for size, _ in missing if 24 <= size <= 2 << 20}
    if not sizes or not 24 <= path.stat().st_size <= 256 << 20:
        return
    with path.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        pos = -1
        while True:
            pos = data.find(b'\xde\xc0\x17\x0b', pos+1)
            if pos < 0 or pos+20 > len(data):
                return
            offset = int.from_bytes(data[pos+8:pos+12], 'little')
            length = int.from_bytes(data[pos+12:pos+16], 'little')
            if not 20 <= offset <= 4096 or length < 4 or data[pos+offset:pos+offset+4] != b'BC\xc0\xde':
                continue
            for size in range(offset+length, offset+length+16):
                if size not in sizes or pos+size > len(data):
                    continue
                blob = data[pos:pos+size]
                for hint in missing:
                    if hint[0] == size and air_ok(air_name(hint), blob):
                        yield hint, pos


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
            entry = (str(path.relative_to(args.root)), int(off), int(size), name)
            candidates[hint].add(entry)
            for split, key in enumerate(keys):
                if key in wanted and key not in rows:
                    kind = 'K' if stage == '2' else 'S'
                    extras = f'{split} 0' if kind == 'K' else '0 1 0 0'
                    simple[key] = f'R1 {kind} {hint[0]} {hint[1]} 0 0 {extras}'
    direct = {}
    if args.private_air:
        for hint in hints:
            leaf = air_name(hint)
            candidate = directory/leaf
            if not candidate.exists():
                continue
            require(not candidate.is_symlink() and candidate.stat().st_size == hint[0] <= 2 << 20
                    and air_ok(leaf,candidate.read_bytes()), 'changed AIR')
            # Prefer a system library wherever available, to keep recipes portable.
            direct[hint] = ('@A1/'+leaf,0,hint[0],'')
        stats['local_modules'] = len(direct)
    if args.embedded_air:
        unresolved = hints - candidates.keys() - direct.keys()
        if unresolved:
            for lib in sorted(set(args.libraries.read_text().splitlines())):
                try:
                    path = local(args.root, lib)
                    for hint, pos in embedded_spans(path, unresolved):
                        candidates[hint].add((str(path.relative_to(args.root)), pos, hint[0], ''))
                except OSError:
                    continue
            stats['embedded_hints'] = len(unresolved & candidates.keys())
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
                if hint not in direct:
                    break
                candidates[hint].add(direct[hint])
                stats['private_hints'] += 1
            # Recognize duplicate libraries only if the actual bytes agree.
            choices = sorted(candidates[hint])
            hashes = set()
            for lib, offset, size, fn in choices:
                with source(args, lib).open('rb') as f:
                    f.seek(offset)
                    hashes.add(hashlib.sha256(f.read(size)).hexdigest())
            require(len(hashes) == 1, 'ambiguous module')
            lib, offset, size, fn = next((s for s in choices if s[3] == known.get(key)), choices[0])
            parts.append([lib, offset, size, bytes.fromhex(fn).decode(), hashes.pop()])
            spans.append((source(args,lib), offset, size))
        if len(parts) != len(links)+1:
            stats['missing_source'] += 1
            continue
        require(run(args.host, 'key', stdin=encode(row, spans)).strip() == key, 'request does not name original')
        for lib, *_ in parts:
            if lib not in manifest['libraries']:
                manifest['libraries'][lib] = digest(source(args,lib))
        if any(entry[0].startswith('@A1/') for entry in parts):
            stats['using_private_air'] += 1
        manifest['entries'][key] = [row, parts]
        stats['captured' if key in rows else 'inferred'] += 1
    with args.recipe.open('x') as out:
        json.dump(manifest, out, indent=1, sort_keys=True)
    stats['reference'] = len(files)
    print(json.dumps(stats, sort_keys=True))
    return len(manifest['entries']) != len(files)


def without(data, key, inserted):
    """DATA less the bytes a later engine's Stage has and the reference's had not (AT, SIZE): a graphics entry's alone."""
    if not inserted or '-fold-' in key or key.endswith('.kernel'):
        return data
    at, size = inserted
    return data[:at] + data[at+size:]


def span(text):
    at, size = (int(x) for x in text.split(':'))
    require(0 < at and 0 < size <= 64, 'inserted span')
    return at, size


def compare(old, new, key, inserted=None):
    if old == without(new, key, inserted):
        return 'identical'
    if '-fold-' in key:
        return 'fold_diff'
    if os.environ.get('SEED_DIFF'):   # (sizes and places alone: nothing of a shader is printed)
        p = next((i for i,(x,y) in enumerate(zip(old,new)) if x != y), min(len(old),len(new)))
        q = next((i for i,(x,y) in enumerate(zip(old[::-1],new[::-1])) if x != y), min(len(old),len(new)))
        spots = [i for i in range(min(len(old),len(new)) & ~3) if old[i] != new[i]][:12]
        print('differs: %s old=%d new=%d same_front=%d same_back=%d first_spots=%s' % (key.rsplit('.',1)[-1],len(old),len(new),p,q,spots), file=sys.stderr)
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
        p = source(args, lib)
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
                    category = compare(old.read_bytes(), new.read_bytes(), key, getattr(args, 'inserted', None))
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
    return len(results)-stats['identical'] > getattr(args, 'leave', 0)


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
    parser.add_argument('--private-air', action='store_true', help='also use A1 modules from the private reference')
    parser.add_argument('--embedded-air', action='store_true',
                        help='recover missing R1 inputs in local library wrappers')
    add_profile(parser)
    args = parser.parse_args()
    require(not args.embedded_air or args.operation == 'recover', 'embedded input is a recovery option')
    args.host = worker(args)
    os.umask(0o077)
    args.root = args.root.resolve(strict=True)
    if args.private_air:
        require(args.reference and private_dir(args.reference) and private_dir(args.recipe.parent)
                and not args.candidates, 'private reference and recipe directory required')
        args.reference = args.reference.resolve(strict=True)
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
