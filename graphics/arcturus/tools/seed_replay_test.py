#!/usr/bin/env python3
"""A cold request, the removable private sidecars and a second build. Only the project's own AIR fixtures."""
from pathlib import Path
import argparse
import os
import runpy
import json
import struct
import subprocess
import sys
import tempfile

TOOL = Path(__file__).resolve().with_name('seed-replay.py')


def call(*args, data='', code=0):
    result = subprocess.run(args, input=data, text=True, capture_output=True)
    if result.returncode != code:
        raise AssertionError((result.returncode, result.stdout, result.stderr[:240]))
    return result.stdout.strip()


def library(name, stage, raw):
    def tag(key, value):
        return key + struct.pack('<H',len(value)) + value
    tags = (tag(b'NAME',name.encode()+b'\0') + tag(b'TYPE',bytes([stage])) +
            tag(b'OFFT',bytes(24)) + tag(b'MDSZ',struct.pack('<Q',len(raw))) + b'ENDT')
    header = bytearray(88)
    header[:4] = b'MTLB'
    struct.pack_into('<QQ', header,24,88,len(tags)+4)
    struct.pack_into('<QQ', header,72,96+len(tags),len(raw))
    return header + struct.pack('<II',1,len(tags)+4) + tags + raw


def test_layouts():
    for added in (32, 40):
        layouts_with(added)


def layouts_with(added):
    replay = runpy.run_path(str(TOOL))
    compare = replay['compare']
    for magic in (b'HMCK', b'HMCS', b'HFB1'):
        fetch = 8 if magic == b'HFB1' else 0
        compute = magic == b'HMCK'
        at = 1064 + fetch
        size = (1064 if compute else 1664) + fetch
        key = 'test.kernel' if compute else 'test.stage'
        old = magic + bytes(size - 4) + struct.pack('<4I', 3, 4, 5, 6)
        old = old[:at-1] + b'X' + old[at:]
        new = old[:at] + bytes(added) + old[at:]
        if not compute:
            insert = 1656 + fetch + added
            new = new[:insert] + bytes(8) + new[insert:]
        layout = ((1656, 1056), (1664 + added, 1056 + added))
        def verdict(blob):
            return compare(old, blob, key, (1656, 8), layout)
        assert verdict(new) == 'identical'
        for bad in (at-1, at, at+added-1, len(new)-1):
            assert verdict(new[:bad]+b'Z'+new[bad+1:]) != 'identical'
        try:
            verdict(new[:-1])
        except ValueError as e:
            assert 'word extent' in str(e)
        else:
            raise AssertionError('truncated words passed')
    assert compare(b'x', b'y', 'x-fold-1.stage', (1656, 8), layout) == 'fold_diff'


def transcript(gen, files, size):
    return (f'ArcturusEngine[backboardd 1]: cache: chip=0x06050002 generation={gen}\n'
            'ArcturusEngine[backboardd 1]: metal-recipe: private R1 sidecars for backboardd (cold writes only)\n'
            f'to_bench: /private/var/db/arcturus-engine-cache: so far {files} files, {size} bytes\n')


def system_of(tmp, fixtures, names, stages):
    """A system tree with one library a program, and the list of them."""
    root, libs = tmp/'system', tmp/'list'
    root.mkdir(mode=0o700)
    libs.write_text(''.join(n+'.metallib\n' for n in names))
    for name, stage in zip(names, stages):
        (root/(name+'.metallib')).write_bytes(library(name, stage, (fixtures/(name+'.bc')).read_bytes()))
    return root, libs


def test_capture_setting(host, fixtures, tmp):
    """A capture taken with read-only buffers through the texture cache belongs to a worker with that setting on."""
    image = runpy.run_path(str(TOOL.with_name('seed-image.py')))
    root, libs = system_of(tmp, fixtures, ['isam_read'], [2])
    plain, fast = (call(host, '--isam-ssbo', i, 'info').split() for i in '01')
    assert image['as_captured'](host, plain[0]) == [host]
    assert image['as_captured'](host, fast[0]) == [host, '--isam-ssbo', '1']
    try:
        image['as_captured'](host, '01234567')
    except image['Refusal']:
        pass
    else:
        raise AssertionError('another engine\'s capture passed')
    late = tmp/'late'
    late.mkdir()
    p = fixtures/'isam_read.bc'
    call(host, '--isam-ssbo', '1', 'capture-test', late, data=f'K 0 {p.stat().st_size} {p}\n0 0 1 0')
    body = b''.join(b'RWF1'+struct.pack('<IQ',len(f.name),f.stat().st_size)+f.name.encode()+f.read_bytes() for f in late.iterdir())
    raw, log = tmp/'late.bin', tmp/'late.log'
    raw.write_bytes(b'RWOUT001'+body)
    log.write_text(transcript(fast[0], 2, len(body)))
    capture = [sys.executable, '-IB', TOOL.with_name('seed-capture.py'), raw, log, tmp/'late-ref', '--host', host]
    call(*capture, code=1)
    call(*capture, '--isam-ssbo', '0', code=1)
    call(*capture, '--isam-ssbo', '1')
    call(sys.executable, '-IB', TOOL, 'recover', '--host', host, '--isam-ssbo', '1', '--root', root, '--libraries', libs,
         '--reference', tmp/'late-ref', '--recipe', tmp/'late-recipe')
    assert json.loads(call(sys.executable, '-IB', TOOL, 'replay', '--host', host, '--isam-ssbo', '1', '--root', root,
                           '--reference', tmp/'late-ref', '--recipe', tmp/'late-recipe', '--out', tmp/'late-out')) == {'identical': 1}


def main():
    test_layouts()
    host, fixtures = map(Path, sys.argv[1:])
    profiles = {}
    for a in ('0', '1'):
        for i in ('0', '1'):
            profiles[a,i] = call(host, '--apple3', a, '--icb-gpu', i, 'info').split()[0]
    assert len(set(profiles.values())) == 4
    assert int(profiles['0','0'], 16) ^ int(profiles['1','1'], 16) == 0x41503430 ^ 0x49434236
    call(host, '--apple3', '2', 'info', code=2)
    call(host, '--icb-gpu', '0', '--icb-gpu', '1', 'info', code=2)
    call(host, '--apple3', '1', '--apple3', '0', 'info', code=2)
    default = call(host, 'info').split()[0]
    if (TOOL.parents[1]/'src/compiler.cpp').read_text().find('compilerSetIsamSsbo') != -1:
        assert call(host, '--isam-ssbo', '0', 'info').split()[0] == default
        fast = call(host, '--isam-ssbo', '1', 'info').split()[0]
        assert int(default, 16) ^ int(fast, 16) == 0x80000000
        call(host, '--isam-ssbo', '2', 'info', code=2)
        call(host, '--isam-ssbo', '0', '--isam-ssbo', '1', 'info', code=2)
    with tempfile.TemporaryDirectory() as tmp:
        mask = os.umask(0o077)
        test_capture_setting(host, fixtures, Path(tmp))
        os.umask(mask)
    profile = next((a,i) for (a,i), g in profiles.items() if g != default)
    switches = ['--apple3', profile[0], '--icb-gpu', profile[1]]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        ref, libs, recipe = root/'ref', root/'list', root/'recipe'
        ref.mkdir()
        libs.write_text('chain_fs.metallib\nthread_grid.metallib\n')
        for name, stage in [('chain_fs',1), ('thread_grid',2)]:
            raw = (fixtures/(name+'.bc')).read_bytes()
            (root/(name+'.metallib')).write_bytes(library(name,stage,raw))
        # A non-AIR outer container with two complete libraries inside it.
        nested = root/'functions'
        data = bytearray(b'outer')
        for lib in ('chain_fs.metallib', 'thread_grid.metallib'):
            image = bytearray((root/lib).read_bytes())
            struct.pack_into('<Q',image,16,len(image))
            data.extend(image)
        nested.write_bytes(data)
        names = {r.split()[1] for r in call(host, *switches, 'index', nested).splitlines()}
        assert names == {s.encode().hex() for s in ('chain_fs','thread_grid')}
        nested.write_bytes(data[:32])
        call(host, 'index', nested, code=2)
        rows = [
            ('S','chain_fs','0 1 0 0 0'),
            ('S','chain_fs','0 1 2 4 4 7 99 8 97 1 0 1 0'),
            ('K','thread_grid','1 0'),
            ('F','chain_fs','2 4'),
        ]
        for kind,name,tail in rows:
            p = fixtures/(name+'.bc')
            q = f'{kind} 0 {p.stat().st_size} {p}\n0 0 {tail}'
            leaf = call(host, *switches, 'capture-test', ref, data=q)
            record = ref/(leaf+'.req')
            assert record.stat().st_mode & 0o777 == 0o600
            if tail.endswith('1 0 1 0'):
                assert record.read_text().endswith(' 1 0 1 0 7 8\n')
        # A whole constant buffer must never reach the capture, even when
        # the caller supplies an explicit all-selected mask. Check that
        # compilation succeeded, so a failed compile cannot pass the test.
        private = root/'private'
        private.mkdir()
        p = fixtures/'chain_fs.bc'
        for spec in ['4 0 7 99 8 97', '4 4 7 99 8 97 1 1 1 1']:
            q = f'S 0 {p.stat().st_size} {p}\n0 0 0 1 2 {spec}'
            leaf = call(host, *switches, 'capture-test', private, data=q)
            assert (private/leaf).is_file() and (private/leaf).stat().st_size
            assert not list(private.glob('*.req'))
        capture = TOOL.with_name('seed-capture.py')
        records = bytearray()
        for path in ref.iterdir():
            raw = path.read_bytes()
            records += b'RWF1'+struct.pack('<IQ',len(path.name),len(raw))+path.name.encode()+raw
        raw = root/'out.bin'
        log = root/'run.log'
        raw.write_bytes(b'RWOUT001'+records)
        log.write_text(f'ArcturusEngine[backboardd 1]: cache: chip=0x06050002 generation={profiles[profile]}\n'
                       'ArcturusEngine[backboardd 1]: metal-recipe: private R1 sidecars for backboardd (cold writes only)\n'
                       f'to_bench: /private/var/db/arcturus-engine-cache: so far 8 files, {len(records)} bytes\n')
        call(sys.executable,'-IB',capture,raw,log,root/'mismatch','--host',host,code=1)
        assert not (root/'mismatch').exists()
        call(sys.executable,'-IB',capture,raw,log,root/'capture','--host',host,*switches)
        assert len(list((root/'capture').iterdir())) == 8
        args = [*switches,'--host',host,'--root',root,'--recipe',recipe,'--reference',ref]
        def invoke(*extra, code=0):
            return call(sys.executable,'-IB',TOOL,*extra,*args,code=code)
        assert json.loads(invoke('recover','--libraries',libs))['captured'] == 4
        # A valid, padded LLVM wrapper outside the named library index.
        wrapped = root/'wrapped'
        wrapped.mkdir(mode=0o700)
        bc = (fixtures/'chain_fs.bc').read_bytes()
        if bc.startswith(b'\xde\xc0\x17\x0b'):
            offset, size = struct.unpack_from('<2I', bc, 8)
            bc = bc[offset:offset+size]
        wire = struct.pack('<5I',0x0b17c0de,0,20,len(bc),0xffffffff) + bc + bytes(4)
        prefix = b'outer'
        nested.write_bytes(prefix+wire+wire[:-1])
        q = f'S {len(prefix)} {len(wire)} {nested}\n0 0 0 1 0 0 0'
        call(host,*switches,'capture-test',wrapped,data=q)
        paths = root/'paths'
        paths.write_text(nested.name+'\n')
        def wrapped_run(*extra,code=0):
            return json.loads(call(sys.executable,'-IB',TOOL,*extra,*switches,'--host',host,
                                   '--root',root,'--recipe',root/'more','--reference',wrapped,code=code))
        assert wrapped_run('recover','--libraries',paths,code=3)['missing_source'] == 1
        (root/'more').unlink()
        assert wrapped_run('recover','--embedded-air','--libraries',paths)['embedded_hints'] == 1
        assert wrapped_run('replay','--out',root/'again') == {'identical':1}
        changed = bytearray(nested.read_bytes())
        changed[len(prefix)+len(wire)-1] = 1
        nested.write_bytes(changed)
        (root/'more').unlink()
        assert wrapped_run('recover','--embedded-air','--libraries',paths,code=3)['missing_source'] == 1
        ok = root/'ok'
        assert json.loads(invoke('replay','--out',ok)) == {'identical':4}
        assert len(list(ok.iterdir())) == 4 and not list(ok.glob('*.req'))
        for item in ok.iterdir():
            assert item.read_bytes() == (ref/item.name).read_bytes()
        # Explicit raw-input experiment. Two different requests use one module.
        assert not list(ref.glob('*.air')) and not list(ref.glob('*.origin'))
        a1 = root/'a1'
        a1.mkdir(mode=0o700)
        for kind,name,tail in rows:
            p = fixtures/(name+'.bc')
            q = f'{kind} 0 {p.stat().st_size} {p}\n0 0 {tail}'
            call(host,*switches,'capture-air-test',a1,data=q)
        assert len(list(a1.glob('*.air'))) == 2
        assert len(list(a1.glob('*.origin'))) == 4
        assert all(p.stat().st_mode & 0o777 == 0o600 for p in a1.glob('*.air'))
        assert all(p.read_bytes()==b'A1\n' for p in a1.glob('*.origin'))

        def transfer(tweak, filename='private.bin'):
            body = bytearray()
            for path in a1.iterdir():
                name, data = tweak(path.name,path.read_bytes())
                body += b'RWF1'+struct.pack('<IQ',len(name),len(data))+name.encode()+data
            private = root/filename
            private.write_bytes(b'RWOUT001'+body)
            log.write_text(f'ArcturusEngine[backboardd 1]: cache: chip=0x06050002 generation={profiles[profile]}\n'
               'ArcturusEngine[backboardd 1]: metal-recipe: private R1 sidecars for backboardd (cold writes only)\n'
               f'to_bench: /private/var/db/arcturus-engine-cache: so far {len(list(a1.iterdir()))} files, {len(body)} bytes\n')
            return private
        for tweak in (
            lambda n,b: (n,b[:-1]+bytes([b[-1]^1]) if n.endswith('.air') else b),
            lambda n,b: (n.replace('.SystemCheck.origin','.Other.origin'),b),
            lambda n,b: ('../'+n if n.endswith('.air') else n,b),
            lambda n,b: (n,b'A2\n' if n.endswith('.origin') else b)):
            call(sys.executable,'-IB',capture,transfer(tweak),log,root/'bad','--private-air',code=1)
            assert not (root/'bad').exists()
        raw = transfer(lambda n,b:(n,b))
        target = root/'reference'
        call(sys.executable,'-IB',capture,raw,log,target,code=1)
        assert not target.exists()
        bench = TOOL.parents[3]/'darwin/tools/bench-out.py'
        call(sys.executable,'-IB',bench,raw,target,code=1)
        assert not target.exists()
        call(sys.executable,'-IB',bench,raw,root/'seed','--seed-generation',profiles[profile],
             '--chip','0x06050002')
        assert len(list((root/'seed').iterdir()))==4
        captured = call(sys.executable,'-IB',capture,raw,log,target,'--private-air')
        assert 'incomplete=0 untagged=0 missing_raw=0' in captured
        # No owner marker for the compute request. It can still be recovered
        # from a system library, so do not make this a failed A1 write.
        compute = next(a1.glob('*.kernel.SystemCheck.origin'))
        compute.unlink()
        for path in a1.glob('*.air'):
            if path.read_bytes() == (fixtures/'thread_grid.bc').read_bytes():
                path.unlink()
        partial = transfer(lambda n,b:(n,b), 'partial.bin')
        result = call(sys.executable,'-IB',capture,partial,log,root/'partial','--private-air')
        assert 'incomplete=0 untagged=1 missing_raw=1' in result
        no_lib = root/'empty'
        no_lib.write_text('')
        opts = [*switches,'--host',host,'--root',root,'--recipe',root/'localrecipe','--reference',target]
        def use(*extra,code=0):
            return call(sys.executable,'-IB',TOOL,*extra,*opts,code=code)
        assert json.loads(use('recover','--private-air','--libraries',no_lib))['using_private_air'] == 4
        use('replay','--out',root/'rejected',code=1)
        assert json.loads(use('replay','--private-air','--out',root/'verified')) == {'identical':4}
        assert len(list((root/'verified').iterdir())) == 4
        # The image contains no private sidecars, only the exact target keys.
        image = runpy.run_path(str(TOOL.with_name('seed-image.py')))
        check = image['verify']
        def refused(fn, *args):
            try:
                fn(*args)
            except image['Refusal']:
                return
            raise AssertionError('accepted invalid image')
        gen = profiles[profile]
        staging, output = root/'staging',root/'image'
        cache = staging/image['CACHE']
        cache.parent.mkdir(parents=True)
        (root/'verified').rename(cache)
        for path in [staging,cache.parent,cache]:
            path.chmod(0o700)
        for path in cache.iterdir():
            path.chmod(0o600)
        image_args = argparse.Namespace(host=[host,*switches],root=root,private_air=True,reference=target,
                                  recipe=root/'localrecipe')
        pub = (staging,output,image_args,'recipe-build',raw,gen)
        refused(image['publish'],*pub[:-1],default)
        bad = next(cache.glob('*.kernel'))
        good = bad.read_bytes()
        bad.write_bytes(good+b'x')
        refused(image['publish'],*pub)
        assert not output.exists()
        bad.write_bytes(good)
        (cache/'extra.req').write_bytes(b'not a stage')
        refused(image['publish'],*pub)
        (cache/'extra.req').unlink()
        manifest = image['publish'](*pub)
        assert manifest['count']==4 and manifest['bytes']==sum(p.stat().st_size for p in (output/image['CACHE']).iterdir())
        assert check(output,'recipe-build',raw,gen)==manifest
        refused(check,output,'recipe-build',raw,default)
        refused(check,output,'recipe-build',log,gen)
        refused(check,output,'different',raw,gen)
        bad = output/image['CACHE']/bad.name
        bad.write_bytes(good[:-1])
        refused(check,output,'recipe-build',raw,gen)
        altered = next(target.glob('*.air'))
        altered.write_bytes(altered.read_bytes()+b'x')
        use('replay','--private-air','--out',root/'rejected',code=1)
        assert not (root/'rejected').exists()
        # A metadata difference with unchanged instructions must exclude that file.
        corrupt = next(p for p in ref.glob('*.stage') if '-fold-' not in p.name)
        data = bytearray(corrupt.read_bytes())
        data[12] ^= 1
        corrupt.write_bytes(data)
        out = root/'second'
        assert json.loads(invoke('replay','--out',out,code=3)) == {'descriptor':1,'identical':3}
        assert not (out/corrupt.name).exists()
        p = root/'chain_fs.metallib'
        p.write_bytes(p.read_bytes()+b'x')
        invoke('replay','--out',root/'bad',code=1)
        assert not (root/'bad').exists()
        print('seed replay: 4 cold sidecars, masked bytes, whole uniform blocks omitted, 4 byte matches, descriptor and input changes refused')


if __name__ == '__main__':
    main()
