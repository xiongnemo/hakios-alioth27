#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check an A650 cold capture and extract the private reference for seed-replay.py.
Usage: seed-capture.py OUT.bin RUN.log NEW_PRIVATE_DIR [--generation 8HEX]
Exit 3 flags missing requests or unrelated files. No output is produced for a malformed
capture. Never use this output directory as the seed of a system image.
"""
import argparse
import os
from pathlib import Path
import re
import runpy
import struct
import sys
import tempfile

HERE = Path(__file__).resolve().parent
BENCH = runpy.run_path(str(HERE.parents[2]/'darwin/tools/bench-out.py'))
REPLAY = runpy.run_path(str(HERE/'seed-replay.py'))
PARSE = REPLAY['parse']
CHIP = 0x06050002
LIMIT = 64 << 20


def check(condition, reason):
    if not condition:
        sys.exit('seed capture refused: ' + reason)


def log_facts(path):
    generations, totals = set(), set()
    enabled = False
    with path.open('rb') as f:
        for line in f:
            g = re.search(rb'ArcturusEngine\[backboardd [0-9]+\]: cache: chip=0x0*6050002 generation=([0-9a-f]{8})\b', line)
            if g:
                generations.add(g[1].decode())
            if b'metal-recipe: private R1 sidecars for backboardd (cold writes only)' in line:
                enabled = True
            t = re.search(rb'to_bench: /[^:\r\n]+: so far ([0-9]+) files, ([0-9]+) bytes', line)
            if t:
                totals.add((int(t[1]), int(t[2])))
            check(b'to_bench: /dev/hakios-out is full' not in line, 'device full')
    check(len(generations) == 1 and enabled, 'need one backboardd generation and its R1 marker')
    check(totals, 'no to_bench totals')
    return generations.pop(), max(totals)


def request(body, kind):
    check(0 < len(body) <= 65536 and re.fullmatch(rb'[ -~]+\n', body), 'invalid R1 framing')
    try:
        tag, _, _, suffix = PARSE(body.decode('ascii'))
    except (ValueError, StopIteration):
        sys.exit('seed capture refused: malformed R1')
    check(tag == {'stage': 'S', 'kernel': 'K', 'fold': 'F'}[kind], 'R1 type mismatch')
    if tag == 'S':
        n = suffix[3]
        check(not n or not all(suffix[-n:]), 'unmasked uniform')
    return suffix[-1] if tag == 'F' else None


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('raw', type=Path)
    parser.add_argument('log', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('--generation', help='also match this exact compiler generation')
    parser.add_argument('--host', type=Path, help='compare the selected worker generation before extraction')
    parser.add_argument('--private-air', action='store_true', help='accept private A1 inputs and owner tags')
    REPLAY['add_profile'](parser)
    args = parser.parse_args()
    if not args.host and any(x is not None for x in (args.apple3, args.icb_gpu, args.isam_ssbo)):
        parser.error('profile check needs --host')
    os.umask(0o077)
    check(not os.path.lexists(args.out), 'output must be new')
    check(8 <= args.raw.stat().st_size <= LIMIT, 'raw size outside 8 B to 64 MiB')
    gen, totals = log_facts(args.log)
    check(args.generation is None or args.generation.lower() == gen, 'unexpected generation')
    if args.host:
        info = REPLAY['run'](REPLAY['worker'](args), 'info').split()
        check(info and info[0] == gen, 'worker profile does not match the phone')
    if args.private_air:
        check(args.out.parent.exists() and REPLAY['private_dir'](args.out.parent), 'need private parent directory')
    air, origins = set(), {}
    raw = BENCH['read_capture'](args.raw)
    seen, references, requests = {}, set(), {}
    count = duplicate = other = req_bytes = req_wire = 0
    for name, body in BENCH['records'](raw, strict=True):
        count += 1
        if name.endswith(('.air', '.origin')):
            check(args.private_air, 'raw AIR requires --private-air')
            if name in seen:
                check(seen[name] == body, 'conflicting private files')
                duplicate += 1
                continue
            check(len(seen) < 65536, 'too many entries')
            if name.endswith('.air'):
                check(REPLAY['air_ok'](name,body), 'invalid AIR')
                air.add(name)
            else:
                tag = name.rsplit('.',2)
                check(len(tag)==3 and tag[1] in REPLAY['CLIENTS'] and body in (b'A1\n',b'A0\n'),
                      'bad AIR origin')
                origins[name] = (tag[0],tag[1],body==b'A1\n')
            seen[name] = body
            continue
        req = name.endswith('.req')
        key = name[:-4] if req else name
        match = BENCH['CACHE_NAME'].fullmatch(key)
        if not match:
            check(not req and not name.endswith(('.stage', '.kernel')), 'noncanonical cache name')
            other += 1
            continue
        check(match[1] == gen, 'multiple generations, use a cold default run')
        kind = match[2] or 'fold'
        if req:
            req_wire += 16 + len(name) + len(body)
        if name in seen:
            check(seen[name] == body, 'conflicting records for one key')
            duplicate += 1
            continue
        check(len(seen) < 65536, 'too many entries')
        seen[name] = body
        if req:
            requests[key] = request(body, kind)
            req_bytes += len(body)
        else:
            if kind == 'fold':
                check(1 <= len(body) <= 256 and max(body) <= 1, 'invalid fold')
            else:
                check(len(body) > 8 and struct.unpack_from('<II', body) == (BENCH['MAGIC'][kind], CHIP),
                      'wrong chip or cache header')
            references.add(key)
    check((count, len(raw)-8) == totals, 'log file/byte count mismatch, verify the transfer')
    check(requests and any('-fold-' not in k for k in requests), 'no stage or kernel requests')
    check(requests.keys() <= references, 'an R1 row has no reference')
    for key, length in requests.items():
        check(length is None or length == len(seen[key]), 'fold length mismatch')
    incomplete = 0
    if args.private_air:
        check(origins, 'no A1 owner tags')
        expected, owners = set(), {}
        for key, owner, complete in origins.values():
            check(key in requests, 'orphan origin')
            owners[owner] = owners.get(owner,0)+1
            names = {REPLAY['air_name'](h) for h in REPLAY['labels'](seen[key+'.req'].decode('ascii'))}
            expected |= names
            check(not complete or names <= air, 'incomplete A1 inputs')
            incomplete += not complete
        check(air <= expected, 'orphan AIR')
        # An unselected client can still submit R1. No failed A1 writes
        # does not imply that every request has an owner or a module.
        untagged = requests.keys() - {record[0] for record in origins.values()}
        missing_raw = sum(any(REPLAY['air_name'](hint) not in air
                              for hint in REPLAY['labels'](seen[key+'.req'].decode('ascii')))
                          for key in requests)
        print(f'private_modules={len(air)} private_bytes={sum(len(seen[n]) for n in air)} '
              f'owners={owners} incomplete={incomplete} untagged={len(untagged)} missing_raw={missing_raw}')
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
        out = Path(tmp)/'private'
        out.mkdir(mode=0o700)
        for name, body in seen.items():
            with (out/name).open('xb') as f:
                f.write(body)
        out.rename(args.out)
    missing = len(references)-len(requests)
    print(f'generation={gen} raw_files={count} raw_bytes={len(raw)} references={len(references)} '
          f'requests={len(requests)} missing={missing} duplicates={duplicate} other={other} '
          f'request_bytes={req_bytes} request_wire_bytes={req_wire}')
    return 3 if missing or other or incomplete else 0


if __name__ == '__main__':
    sys.exit(main())
