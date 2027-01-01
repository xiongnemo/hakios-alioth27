#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Produce a private image seed from a local A650 cold capture. Never distribute its output.

A program goes in when the capture's own compiler, built here, makes the phone's record of it again to the byte, and the
target's compiler comes to the same bytes twice (seed-replay.py: prove). --strict: when the target's record is the
phone's old one, which leaves out every program a later change of the compiler touched."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
R = runpy.run_path(str(HERE/'seed-replay.py'))
digest = R['digest']


class Refusal(Exception):
    pass


def require(ok, message):
    if not ok:
        raise Refusal(message)
CACHE = Path('share/arcturus-engine-cache')


def git(*cmd):
    return subprocess.check_output(['git', '-C', REPO, *cmd], stderr=subprocess.DEVNULL)


def resolve(short, builds):
    require(re.fullmatch('[0-9a-f]{8,40}', short), 'invalid revision')
    rev = git('rev-parse', '--verify', short+'^{commit}').decode().strip()
    require(rev.startswith(short), 'ambiguous revision')
    engine = builds/short/'ArcturusEngine'
    require(engine.is_file() and not engine.is_symlink(), 'target engine required')
    return rev, engine


def build(tmp, rev, engine, mesa=None):
    work = tmp/rev
    if not work.exists():
        work.mkdir()
        with tempfile.TemporaryFile(dir=work) as archive:
            subprocess.run(['git','-C', REPO,'archive',rev,'graphics/arcturus'], stdout=archive, check=True)
            archive.seek(0)
            subprocess.run(['tar','-xf','-','-C',work], stdin=archive, check=True)
    out = work/('worker-2' if mesa else 'worker')
    env = dict(os.environ, **({'MESA_HOST': str(mesa)} if mesa else {}))
    built = subprocess.run([sys.executable,'-IB',HERE/'build-seed-host.py',work/'graphics/arcturus',
                            engine,out,'--apple3','1','--icb-gpu','1','--device-order'],
                           env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if built.returncode == 2:   # (its own refusals: fixed words, no path. What the compilers say stays unsaid)
        raise Refusal('worker: '+built.stderr.rsplit('error: ',1)[-1].strip())
    built.check_returncode()
    return out/'seed-host'


def as_captured(host, generation):
    """The capture's compiler as that phone had it set. Read-only buffers through the texture cache are a setting with a
    generation of its own, and the default since 2c09552c: a capture is of one or of the other."""
    for switches in ([], ['--isam-ssbo','1']):
        try:
            found = R['run']([host,*switches],'info').split()[0]
        except subprocess.CalledProcessError:
            continue   # (an engine from before the setting has no such switch)
        if found == generation:
            return [host,*switches]
    raise Refusal('the capture is not of this engine: generation '+generation)


def entries(path, generation):
    records = {}
    for item in sorted(path.iterdir()):
        require(R['NAME'].fullmatch(item.name) and item.name.startswith(generation+'-')
                and item.is_file() and not item.is_symlink() and item.stat().st_nlink == 1
                and item.stat().st_mode & 0o077 == 0 and item.stat().st_size, 'unexpected seed content')
        records[item.name] = dict(bytes=item.stat().st_size, sha256=digest(item))
    require(records, 'empty seed')
    return dict(count=len(records), bytes=sum(e['bytes'] for e in records.values()), files=records)


def verify(target, rev, engine, generation):
    cache = target/CACHE
    path = target/'manifest.json'
    for folder in [target,cache.parent,cache]:
        require(not folder.is_symlink() and R['private_dir'](folder), 'nonprivate seed')
    require(not path.is_symlink() and path.is_file(), 'missing manifest')
    data = json.loads(path.read_text())
    require(data['format'] == 1 and data['generation'] == generation and data['revision'] == rev
            and data['engine_sha256'] == digest(engine), 'wrong target')
    facts = entries(cache,generation)
    require(all(data[k] == v for k,v in facts.items()), 'manifest mismatch')
    require(data.get('gate') != 'proved' or sum(data['admitted'].values()) == data['count'], 'manifest mismatch')
    return data


def publish(staging, target, args, rev, engine, generation, **notes):
    # Keys include the build stamp. Never relabel a reference. Re-derive the destination key from each recovered request.
    # Strict: compare the WHOLE new file with its original device bytes. Proved: it must be the file the proof was about.
    recipe = json.loads(args.recipe.read_text())
    old = recipe['generation']
    layouts = getattr(args, 'layouts', None)
    if layouts is None:
        size = R['worker_layout'](R['run'](args.host, 'info').split())
        layouts = (size,size)
    out = staging/CACHE
    facts = entries(out,generation)
    checked, left, proofs = set(), 0, getattr(args, 'proofs', None)
    for key,(row,parts) in recipe['entries'].items():
        require(R['NAME'].fullmatch(key) and key.startswith(old+'-'), 'source generation')
        spans = [(R['source'](args,lib), off, size) for lib,off,size,*_ in parts]
        name = R['run'](args.host,'key',stdin=R['encode'](row,spans)).strip()
        if proofs is not None:
            verdict, made, sha = proofs[key]
            if not R['admitted'](verdict):
                require(name not in facts['files'], 'unproved entry')
                continue
            require(name == made and name not in checked and facts['files'].get(name,{}).get('sha256') == sha, 'unproved entry')
            checked.add(name)
            continue
        if name not in facts['files'] and left < args.leave:
            left += 1   # (compiled otherwise than the capture has it: not in the seed, the phone compiles it)
            continue
        require(name in facts['files'] and name not in checked, 'missing or duplicate destination')
        require(R['compare']((args.reference/key).read_bytes(), (out/name).read_bytes(), key,
                             getattr(args, 'inserted', None), layouts) == 'identical', 'unverified entry')
        checked.add(name)
    require(checked == facts['files'].keys(), 'unexpected entry')
    manifest = dict(format=1, revision=rev, engine_sha256=digest(engine),
                    generation=generation, reference_generation=old, **notes, **facts)
    with (staging/'manifest.json').open('x') as f:
        json.dump(manifest,f,indent=1,sort_keys=True)
        f.write('\n')
    verify(staging,rev,engine,generation)
    require(not os.path.lexists(target), 'need fresh destination')
    staging.rename(target)
    return manifest


def make(a, tmp, target, rev, engine):
    os.environ['TMPDIR'] = str(tmp)
    host = build(tmp,rev,engine)
    profile = [host] + (['--isam-ssbo','1'] if a.isam_ssbo else [])
    info = R['run'](profile,'info').split()
    own = info[0]
    require(own == a.generation, 'wrong target generation: this engine has '+own)
    original, source = host, rev
    if a.from_engine:
        source, binary = resolve(a.from_engine,a.builds)
        if source != rev:
            original = build(tmp,source,binary)
    captured, _ = runpy.run_path(str(HERE/'seed-capture.py'))['log_facts'](a.private/a.log)
    original = as_captured(original,captured)
    layouts = (R['worker_layout'](R['run'](original,'info').split()), R['worker_layout'](info))
    print('layout Stage/Kernel %d/%d -> %d/%d' % (*layouts[0],*layouts[1]), flush=True)
    ref = tmp/'reference'
    capture = [sys.executable,'-IB',HERE/'seed-capture.py',a.private/'raw.bin',
               a.private/a.log,ref,'--private-air','--host',*original]
    subprocess.run(capture, check=True, stdout=subprocess.DEVNULL)
    request = tmp/'requests.json'
    cmd = [sys.executable,'-IB',HERE/'seed-replay.py','recover','--host',*original,
           '--private-air','--embedded-air','--root',a.root,'--libraries',a.libraries,
           '--reference',ref,'--recipe',request]
    result = subprocess.run(cmd,stdout=subprocess.PIPE,check=False)
    require(result.returncode in (0,3), 'recovery failed')
    stats = json.loads(result.stdout)
    require(stats['captured'] + stats.get('missing_source',0) == stats['reference'],
            'incomplete capture')
    print('references=%d recovered=%d missing_source=%d' %
          (stats['reference'],stats['captured'],stats.get('missing_source',0)),flush=True)
    staging = tmp/'seed'
    args = argparse.Namespace(host=profile,layouts=layouts,root=a.root,recipe=request,reference=ref,
                              private_air=True,out=staging/CACHE,report=None,candidates=False,inserted=a.inserted,leave=a.leave)
    args.source = None if a.strict else original
    if a.second_mesa and not a.strict:
        second = [build(tmp,rev,engine,a.second_mesa.resolve(strict=True)),*profile[1:]]
        require(R['run'](second,'info').split() == info, 'the second worker is not the first one\'s twin')
        args.second = second
    results, counts = R['replay_all'](args,a.generation)
    print(json.dumps(counts,sort_keys=True),flush=True)
    out = Counter({why: n for why,n in counts.items() if not R['admitted'](why)})
    require(sum(out.values()) <= a.leave, 'unmatched entries exceed --leave=%d (see replay counts)' % a.leave)
    out['missing_source'] = stats.get('missing_source',0)
    notes = dict(gate='strict' if a.strict else 'proved', second_mesa=hasattr(args,'second'), reference_revision=source, references=stats['reference'],
                 admitted={why: n for why,n in counts.items() if R['admitted'](why)}, left_out=dict(out))
    if not a.strict:
        args.proofs = results
        # (which programs rest on this PC's compiler alone: the first to doubt when a picture is wrong)
        notes['changed'] = {name: why[len('changed:'):] for why,name,_ in results.values() if why.startswith('changed:')}
    return publish(staging,target,args,rev,engine,a.generation,**notes)


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__,allow_abbrev=False)
    parser.add_argument('revision',help='engine Git SHA, same spelling as its build directory')
    parser.add_argument('private',type=Path,help='0700, outside Git, with raw.bin and run.clean.log')
    parser.add_argument('--generation',required=True,help='expected TARGET generation')
    parser.add_argument('--builds',required=True,type=Path,help='contains SHA/ArcturusEngine')
    parser.add_argument('--root',type=Path,help='extracted system root')
    parser.add_argument('--libraries',type=Path,help='local library catalogue')
    parser.add_argument('--from-engine',help='explicit source SHA for full recompilation across builds')
    parser.add_argument('--isam-ssbo', action='store_true',help='target metal_isam_ssbo=1, separate -isam directory')
    parser.add_argument('--inserted',type=R['span'],metavar='AT:SIZE',
                        help='bytes a graphics entry has now and the capture had not; with --strict every other byte must still agree')
    parser.add_argument('--leave',type=int,default=0,metavar='N',
                        help='at most N entries may be left out for a reason other than a missing source')
    parser.add_argument('--second-mesa',type=Path,metavar='DIR',
                        help="a MESA_HOST tree built with the phone's compiler (CC=clang-19 CXX=clang++-19 mk-mesa-host.sh): "
                             'the second compile of each program is done with it')
    parser.add_argument('--strict',action='store_true',
                        help="admit only what compiles to the capture's own record, fields of --inserted aside")
    parser.add_argument('--log',choices=['run.log','run.clean.log'],default='run.clean.log')
    parser.add_argument('--check',action='store_true',help='only verify the existing seed and target')
    a = parser.parse_args()
    require(re.fullmatch('[0-9a-f]{8}',a.generation), 'invalid generation')
    require(not a.private.is_symlink() and R['private_dir'](a.private), 'private directory required')
    a.private = a.private.resolve()
    require(not any((p/'.git').exists() for p in (a.private,*a.private.parents)), 'outside Git only')
    rev,engine = resolve(a.revision,a.builds.resolve())
    target = a.private/('image-'+a.revision+('-isam' if a.isam_ssbo else ''))
    if a.check:
        data = verify(target,rev,engine,a.generation)
    else:
        require(a.root and a.libraries and not os.path.lexists(target), 'fresh output and catalogue required')
        a.root = a.root.resolve(strict=True)
        for path in [a.private/'raw.bin',a.private/a.log]:
            require(not path.is_symlink() and path.is_file() and path.stat().st_mode & 0o077 == 0,
                    'need private input files')
        with tempfile.TemporaryDirectory(dir=a.private) as tmp:
            data = make(a,Path(tmp),target,rev,engine)
    for field in ('admitted','left_out'):
        if field in data:
            print(field.replace('_',' ')+':',' '.join('%s=%d' % pair for pair in sorted(data[field].items())))
    print('verified generation={generation} files={count} bytes={bytes}'.format(**data))


if __name__ == '__main__':
    try:
        main()
    except (Refusal, R['ReplayRefusal']) as e:
        sys.exit('seed image refused: '+str(e))
    except (ValueError, OSError, KeyError, TypeError, IndexError, StopIteration, subprocess.SubprocessError) as e:
        # Avoid logging private paths, compiler input, or subprocess commands.
        import traceback
        at = traceback.extract_tb(e.__traceback__)
        where = next(f for f in reversed(at) if Path(f.filename).parent == HERE)
        sys.exit('seed image refused: %s at %s:%d (%s)' %
                 (type(e).__name__, Path(where.filename).name, where.lineno, where.name))
