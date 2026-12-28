#!/usr/bin/env python3
"""A cold request, the removable private sidecars and a second build. Only the project's own AIR fixtures."""
from pathlib import Path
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


def main():
    host, fixtures = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        ref, libs, recipe = root/'ref', root/'list', root/'recipe'
        ref.mkdir()
        libs.write_text('chain_fs.metallib\nthread_grid.metallib\n')
        for name, stage in [('chain_fs',1), ('thread_grid',2)]:
            raw = (fixtures/(name+'.bc')).read_bytes()
            (root/(name+'.metallib')).write_bytes(library(name,stage,raw))
        rows = [
            ('S','chain_fs','0 1 0 0 0'),
            ('S','chain_fs','0 1 2 4 4 7 99 8 97 1 0 1 0'),
            ('K','thread_grid','1 0'),
            ('F','chain_fs','2 4'),
        ]
        for kind,name,tail in rows:
            p = fixtures/(name+'.bc')
            q = f'{kind} 0 {p.stat().st_size} {p}\n0 0 {tail}'
            leaf = call(host, 'capture-test', ref, data=q)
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
            leaf = call(host, 'capture-test', private, data=q)
            assert (private/leaf).is_file() and (private/leaf).stat().st_size
            assert not list(private.glob('*.req'))
        args = ['--host',host,'--root',root,'--recipe',recipe,'--reference',ref]
        def invoke(*extra, code=0):
            return call(sys.executable,'-IB',TOOL,*extra,*args,code=code)
        assert json.loads(invoke('recover','--libraries',libs))['captured'] == 4
        ok = root/'ok'
        assert json.loads(invoke('replay','--out',ok)) == {'identical':4}
        assert len(list(ok.iterdir())) == 4 and not list(ok.glob('*.req'))
        for item in ok.iterdir():
            assert item.read_bytes() == (ref/item.name).read_bytes()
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
