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


class ReplayRefusal(ValueError):
    """A fixed check name only, never a path or input data."""


def require(ok, why):
    if not ok:
        raise ReplayRefusal(why)


def add_profile(parser):
    parser.add_argument('--apple3', choices=('0', '1'), help='override the worker Apple3 setting')
    parser.add_argument('--icb-gpu', choices=('0', '1'), help='override the worker GPU ICB setting')
    parser.add_argument('--isam-ssbo', choices=('0', '1'), help='override the worker read-only buffer setting')


def worker(args):
    cmd = [args.host]
    for key, value in (('--apple3', args.apple3), ('--icb-gpu', args.icb_gpu), ('--isam-ssbo', args.isam_ssbo)):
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


def worker_layout(info):
    require(len(info) == 6 and info[2].isdigit() and info[3].isdigit(), 'worker layout')
    stage, kernel = int(info[2]), int(info[3])
    require(0 < kernel <= stage <= 65536, 'worker layout bounds')
    return stage, kernel


def descriptor(data, key, sizes):
    kind = data[:4]
    if key.endswith('.kernel'):
        require(kind == b'HMCK', 'kernel magic')
        return 8 + sizes[1], 8
    require(kind in (b'HMCS', b'HFB1'), 'stage magic')
    prefix = 16 if kind == b'HFB1' else 8
    return prefix + sizes[0], prefix


def pieces(data, key, sizes):
    header, prefix = descriptor(data, key, sizes)
    require(len(data) >= header+4, 'short serialization')
    end = header + 4 + 4*int.from_bytes(data[header:header+4], 'little')
    require(end <= len(data), 'word extent')
    return data[:header], data[header+4:end], data[end:], prefix


def normalized(header, prefix, key, inserted, layouts):
    # 4ce7a291 appended 32 bytes to Kernel, the narrow buffers' two words
    # 8 more. Stage starts with Kernel.
    # A nonempty mapping changes semantics: it cannot be stripped even
    # when the instructions happen to be identical. Keep the full new
    # record on disk. This normalization is for comparison only.
    (old_stage, old_kernel), (new_stage, new_kernel) = layouts
    if old_kernel != new_kernel:
        require(old_kernel == 1056 and new_kernel in (1088, 1096), 'unknown Kernel layout transition')
        at, added = prefix + old_kernel, new_kernel - old_kernel
        if any(header[at:at+added]):
            return header
        header = header[:at] + header[at+added:]
    if not key.endswith('.kernel') and inserted:
        at, size = inserted
        require(new_stage - old_stage == new_kernel - old_kernel + size and
                old_kernel + 8 <= at <= old_stage + 8, 'inserted Stage layout')
        at += prefix - 8
        header = header[:at] + header[at+size:]
    return header


def span(text):
    at, size = (int(x) for x in text.split(':'))
    require(0 < at and 0 < size <= 64, 'inserted span')
    return at, size


def compare(old, new, key, inserted=None, layouts=None):
    if '-fold-' in key:
        return 'identical' if old == new else 'fold_diff'
    if layouts is None:
        # Standalone replay uses the same worker as the reference.
        require(old == new, 'different records require worker layouts')
        return 'identical'
    a, code, trailer, _ = pieces(old, key, layouts[0])
    b, new_code, new_trailer, prefix = pieces(new, key, layouts[1])
    b = normalized(b, prefix, key, inserted, layouts)
    changes = [name for name,x,y in zip(('descriptor','words','trailer'),
               (a,code,trailer),(b,new_code,new_trailer)) if x != y]
    if changes and os.environ.get('SEED_DIFF'):
        print('differs: %s descriptor=%d/%d words=%d/%d trailer=%d/%d' %
              (key.rsplit('.',1)[-1],len(a),len(b),len(code)//4,len(new_code)//4,
               len(trailer),len(new_trailer)), file=sys.stderr)
    return '+'.join(changes) or 'identical'


def compiled(host, protocol, scratch):
    """One request through one worker: (file name, record), or the word for why there is none."""
    with tempfile.TemporaryDirectory(dir=scratch) as one:
        try:
            name = run(host, 'emit', one, stdin=protocol).strip()
        except subprocess.CalledProcessError as e:
            return 'unreadable' if e.returncode == 5 else 'compile_failed'
        except subprocess.SubprocessError:
            return 'compile_failed'
        require(NAME.fullmatch(name), 'worker output name')
        path = Path(one)/name
        require(path.is_file(), 'worker output missing')
        return name, path.read_bytes()


def admitted(verdict):
    return verdict == 'identical' or verdict.startswith('changed:')


def changes(old, new, key, inserted, layouts, known):
    """What a newer compiler made otherwise, in words, for the count. It admits nothing and refuses only a record that
    is not one: after another change of the record's layout (KNOWN false) the descriptors are not compared."""
    if old == new:
        return 'identical'
    if '-fold-' in key:
        return 'changed:mask'
    _, code, trailer, _ = pieces(old, key, layouts[0])
    _, new_code, new_trailer, _ = pieces(new, key, layouts[1])
    if known:
        try:
            verdict = compare(old, new, key, inserted, layouts)
            return verdict if verdict == 'identical' else 'changed:'+verdict
        except ReplayRefusal:
            pass
    return 'changed:'+'+'.join(['layout'] + [n for n, x, y in (('words', code, new_code), ('trailer', trailer, new_trailer)) if x != y])


def prove(args, key, protocol, reference, made, layouts, known, scratch):
    """The gate for a compiler newer than the capture's.

    The comparison with the phone is there to show that this PC compiles as the phone does. The capture's own compiler
    shows it, program by program: built here (args.source), it has to make the phone's record again, every byte of it.
    Then bitcode, constants, links and options of the request are the phone's, and what the newer compiler makes of the
    same request here is what it would make there, as long as nothing in it depends on the machine. So it compiles the
    request a second time under other conditions (seed-host.cpp: disturb) and has to come to the same bytes. args.second,
    when given, is a worker on another build of Mesa: the order in which a C compiler evaluates arguments decides the
    order of the instructions, the phone's is clang's, and with a GCC's nearly half of all records are others. A
    difference between the old record and the new one is what the newer compiler was written for, and no reason to leave
    the program out.
    """
    if compiled(args.source, protocol, scratch) != (key, reference):
        return 'unproved'
    if compiled([*getattr(args, 'second', args.host), '--disturb', '1'], protocol, scratch) != made:
        return 'unsteady'
    return changes(reference, made[1], key, getattr(args, 'inserted', None), layouts, known)


def replay(args, generation):
    results, stats = replay_all(args, generation)
    if args.report:
        with args.report.open('x') as report:
            json.dump({key: verdict for key, (verdict, *_) in results.items()}, report, sort_keys=True, indent=1)
    print(json.dumps(stats, sort_keys=True))
    return sum(n for verdict, n in stats.items() if not admitted(verdict)) > getattr(args, 'leave', 0)


def replay_all(args, generation):
    """Every request of the recipe through the worker, the admitted records into args.out. {key: (verdict, name, sha256)}"""
    recipe = json.loads(args.recipe.read_text())
    require(recipe['format'] == 1 and recipe['entries'], 'empty or unknown format')
    oldgen = recipe['generation']
    require(re.fullmatch('[0-9a-f]{8}', oldgen), 'generation')
    require(args.out and not args.out.exists(), 'fresh output required')
    layouts = getattr(args, 'layouts', None)
    if args.reference and layouts is None:
        sizes = worker_layout(run(args.host, 'info').split())
        layouts = (sizes, sizes)
    libraries = {}
    for lib, expected in recipe['libraries'].items():
        p = source(args, lib)
        require(digest(p) == expected, 'library changed')
        libraries[lib] = p
    origin, known = getattr(args, 'source', None), True
    if layouts and layouts[0] != layouts[1]:
        try:
            run(args.host, 'span')
        except subprocess.CalledProcessError:
            require(origin, 'unknown layout of the new fields')
            known = False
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
            made = compiled(args.host, protocol, scratch)
            if isinstance(made, str):
                results[key] = (made, None, None)
                stats[made] += 1
                continue
            name, record = made
            require(name.startswith(generation+'-'), 'worker output name')
            require(oldgen != generation or name == key, 'key mismatch')
            verdict = 'unverified'
            if args.reference:
                old = local(args.reference.resolve(), key).read_bytes()
                verdict = (prove(args, key, protocol, old, made, layouts, known, scratch) if origin else
                           compare(old, record, key, getattr(args, 'inserted', None), layouts))
            stats[verdict] += 1
            results[key] = (verdict, name, hashlib.sha256(record).hexdigest())
            if admitted(verdict) or (not args.reference and args.candidates):
                dest = target/name
                require(not dest.exists() or dest.read_bytes() == record, 'conflicting results')
                dest.write_bytes(record)
        target.rename(args.out)
    return results, stats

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
    except ReplayRefusal as e:
        sys.exit('seed replay refused: '+str(e))
    except (ValueError, OSError, KeyError, TypeError, IndexError, StopIteration, subprocess.SubprocessError) as e:
        sys.exit('seed replay refused: ' + type(e).__name__)
