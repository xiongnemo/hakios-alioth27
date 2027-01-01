#!/usr/bin/env python3
"""Build the single-job A650 replay worker. Use the source AND Mesa revision of the given device build."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

TOOLS = Path(__file__).resolve().parent


def target_layout(root):
    cmd = shlex.split(os.environ["SEED_IOS_CXX"])
    text = subprocess.check_output(cmd + ['-Iinclude', '-Wno-invalid-constexpr', '-DARCTURUS_ENGINE_CHIP=650',
        '-std=c++17', '-S', '-o', '-', '-xc++', '-'], cwd=root, input=b'''
#include "arcturus-engine/compiler.hpp"
using namespace arcturus::engine;
unsigned sizes[] = {sizeof(Stage),sizeof(Kernel),sizeof(CompiledKernel),sizeof(Sampler)};
''').decode()
    result = [int(x) for x in re.findall(r'\.long\s+([0-9]+)', text.split('_sizes:', 1)[1])[:4]]
    if len(result) != 4:
        raise ValueError('no target sizes')
    return result


# These lowerings construct sibling IR builders inside one argument list.
# Their evaluation order affects instruction order, allocation and descriptors.
# Overlay exactly these objects before the archives. Use the HOST configuration
# and debug layout for the entire worker, never individual target ABI defines.
ORDER_UNITS = (
    'compiler/nir/libnir.a.p/nir_lower_packing.c',
    'compiler/nir/libnir.a.p/nir_lower_ubo_vec4.c',
    'freedreno/ir3/libfreedreno_ir3.a.p/ir3_a6xx.c',
)


def same_patches(root, mesa):
    """Whether the host's Mesa carries the patches of ROOT's own revision (the mark mk-mesa-host.sh leaves). A program the
    new compiler makes otherwise is never held against the phone again, so a stale Mesa would go unseen."""
    listed = re.search(r'^PATCHES=\$\(cd "\$HERE/mesa" && cat ([^|]+)\| sha256sum', (root/'tools/mk-mesa-host.sh').read_text(), re.M)
    marks = list(mesa.glob('mesa-*/.hakios-patches'))
    if not listed or len(marks) != 1:
        return False
    h = hashlib.sha256()
    for name in listed[1].split():
        for path in sorted((root/'tools/mesa').glob(name)):
            h.update(path.read_bytes())
    return marks[0].read_text().strip() == h.hexdigest()


def device_objects(ninja, build, temp):
    objects = []
    for unit in ORDER_UNITS:
        match = re.search(r'^build src/' + re.escape(unit) +
                          r'\.o: c_COMPILER (\S+) .*\n(?: .*\n){0,3}? ARGS = (.*)$', ninja, re.M)
        if not match or Path(match[1]).name != Path(unit).name:
            raise ValueError('missing host rule for ' + unit)
        obj = temp/(Path(unit).name + '.o')
        flags = [a for a in shlex.split(match[2]) if not a.startswith(('-W', '-mtls-dialect='))]
        subprocess.run(['clang-19', *flags, '-O1', '-g0', '-c', match[1], '-o', obj],
                       cwd=build, check=True)
        objects.append(str(obj))
    return objects


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path, help='graphics/arcturus of the exact target checkout')
    parser.add_argument('engine', type=Path, help='unstripped or stripped target ArcturusEngine')
    parser.add_argument('out', type=Path, help='new private directory')
    parser.add_argument('--apple3', type=int, choices=(0, 1), default=0)
    parser.add_argument('--icb-gpu', type=int, choices=(0, 1), default=0)
    parser.add_argument('--device-order', action='store_true',
                        help='use Clang 19 for AIR, engine and order-sensitive Mesa passes')
    args = parser.parse_args()
    root = args.root.resolve()
    # A test worker has no device provenance. Never label it with a real build's generation.
    stamps = ({b'host-tests-only'} if str(args.engine) == 'test-only' else
              set(re.findall(rb'\0([0-9a-f]{24})(?=\0)', args.engine.read_bytes())))
    if len(stamps) != 1:
        parser.error('expected one device compiler stamp')
    stamp = stamps.pop().decode()
    layout = target_layout(root)
    src = (root/'src/compiler.cpp').read_text()
    # The same tool also rebuilds the capture's pre-ISAM compiler.
    has_isam = int('bool compilerSetIsamSsbo(' in src)
    has_bytes = int(bool(re.search(r'^\s*uint32_t byteSlots\b', (root/'include/arcturus-engine/kernel.hpp').read_text(), re.M)))
    token = 'uint32_t(sizeof(CompiledKernel))'
    if src.count(token) != 1:
        parser.error('unexpected kernel name layout')
    mesa = Path(os.environ['MESA_HOST']).resolve()
    if not same_patches(root, mesa):
        parser.error('the host Mesa does not carry the patches of this engine')
    build = mesa/'build'
    # Use the target AIR front end. Do not pick up libair from a different branch.
    ninja = (build/'build.ninja').read_text()
    flags = re.search(r'^build src/compiler/air/libair.a.p/air_to_nir.c.o:.*\n(?: .*\n){0,3}? ARGS = (.*)$',
                      ninja, re.M)
    if not flags:
        parser.error('AIR compiler flags missing')
    out = args.out.resolve()
    if out.exists() or any(c.isspace() for c in str(out)+str(root)+str(TOOLS)):
        parser.error('fresh output required, no spaces in build paths')
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        temp = Path(tmp)
        (temp/'seed-compiler.inc').write_text(src.replace(token, 'uint32_t(%d)' % layout[2]))
        objects = device_objects(ninja, build, temp) if args.device_order else []
        cc = ['cc', *shlex.split(flags[1])]
        extra = []
        if args.device_order:
            cc = ['clang-19', *(a for a in cc[1:] if not a.startswith(('-W', '-mtls-dialect=')))]
            extra = ['CXX=clang++-19 -Wno-invalid-constexpr', 'SEED_LOWERINGS=' + ' '.join(objects)]
        for unit in ('bitcode', 'intrinsics', 'layout', 'metallib', 'module', 'print', 'stitch', 'to_nir'):
            name = 'air_' + unit
            subprocess.run([*cc, '-O1', '-g0', '-c', root/f'tools/mesa/air/{name}.c',
                            '-o', temp/(name+'.o')], check=True, cwd=build)
        subprocess.run(['make', '-s', '-j1', '-f', 'Makefile', '-f', TOOLS/'seed-host.mk',
                        'ARCTURUS_CHIP=650', 'MESA=1', f'CXXFLAGS=-O1 -Itools/mesa/air -DSEED_APPLE3={args.apple3} -DSEED_GPU_ICB={args.icb_gpu} -DSEED_HAS_ISAM={has_isam} -DSEED_HAS_BYTES={has_bytes}',
                        'SEED_STAMP=' + stamp, 'SEED_TMP=' + tmp, 'SEED_TOOL=' + str(TOOLS/'seed-host.cpp'),
                        *extra, 'seedbench'], cwd=root, check=True)
        info = subprocess.check_output([temp/'seed-host','info']).decode().split()
        host = list(map(int, info[2:]))
        if host[:2]+host[3:] != layout[:2]+layout[3:] or info[1] != stamp:
            parser.error('target serialization layout differs')
        out.mkdir(mode=0o700)
        (temp/'seed-host').rename(out/'seed-host')
        print('worker generation', info[0], 'target layout', *layout, 'host CompiledKernel', host[2])


if __name__ == '__main__':
    main()
