#!/usr/bin/env python3
"""The Metal sources inside our Objective-C files, put through Apple's own Metal compiler.

    msl-check.py [--list] OUT FILE.m...

The engine makes a few libraries out of source text on the phone (runtime/icb.h). A mistake in such a text is seen there
alone, as a refused library: <stdbool.h> turns `bool` into `_Bool`, which Metal does not know (2026-12-29, four checks of
indirect commands). Each FILE is run through the preprocessor first, so that a text put together out of macros is read as the
phone gets it; every string that begins with #include <metal_stdlib> is written to OUT/FILE.N.metal and compiled for iOS 16
(-std=metal3.0). One with a place to fill in (%@, %u), or that is made with options of its own, is named and left out. --list writes them and compiles nothing (for a
machine without Xcode; CLANG and SDK, a compiler and an iPhoneOS SDK, are taken from the environment then). Exit 1 if one
does not compile, or if none is found.
"""
import ast
import os
from pathlib import Path
import re
import subprocess
import sys

STRINGS = re.compile(r'"(?:[^"\\\n]|\\.)*"(?:\s*@?"(?:[^"\\\n]|\\.)*")*')
PIECE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


def sources(text):
    """The whole Metal sources among the string literals of preprocessed text, in order, each once."""
    found = []
    for m in STRINGS.finditer(text):
        body = ''.join(ast.literal_eval('"' + p.replace("\\'", "'") + '"') for p in PIECE.findall(m.group(0)))
        if body.lstrip().startswith('#include <metal_stdlib>') and body not in found:
            found.append(body)
    return found


def main(argv):
    only_list = argv[:1] == ['--list']
    if only_list:
        argv = argv[1:]
    if len(argv) < 2:
        sys.exit(__doc__)
    out, files = Path(argv[0]), argv[1:]
    out.mkdir(parents=True, exist_ok=True)
    engine = Path(__file__).resolve().parent.parent
    if 'CLANG' in os.environ:
        clang = [os.environ['CLANG'], '-isysroot', os.environ['SDK']]
    else:
        clang = ['xcrun', '-sdk', 'iphoneos', 'clang']
    count = failed = 0
    for name in files:
        text = subprocess.run(clang + ['-E', '-P', '-target', 'arm64-apple-ios16.0', '-fobjc-arc', '-fblocks',
                                       '-I%s' % (engine / 'include'), '-I%s' % (engine / 'runtime'), name],
                              check=True, capture_output=True, text=True).stdout
        for n, body in enumerate(sources(text), 1):
            path = out / ('%s.%d.metal' % (Path(name).stem, n))
            if re.search(r'%[@a-z0-9.]', body.replace('%%', '')) and not re.search(r'\w\s*%\s*\w', body):
                print('msl-check: %s: has a place to fill in, left out' % path.name)
                continue
            if '#error' in body:
                print('msl-check: %s: made with options of its own (it has an #error without them), left out' % path.name)
                continue
            path.write_text(body)
            count += 1
            kernels = re.findall(r'\b(?:kernel|vertex|fragment)\s+[\w<>]+\s+(\w+)\s*\(', body)
            if only_list:
                print('msl-check: %s: %d lines, %s' % (path.name, body.count('\n') + 1, ' '.join(kernels)))
                continue
            done = subprocess.run(['xcrun', '-sdk', 'iphoneos', 'metal', '-std=metal3.0', '-mios-version-min=16.0', '-c',
                                   str(path), '-o', str(path.with_suffix('.air'))])
            print('msl-check: %s (%s): %s' % (path.name, ' '.join(kernels), 'ok' if done.returncode == 0 else 'FAILED'), flush=True)
            failed += done.returncode != 0
    print('msl-check: %d sources, %d failed' % (count, failed))
    return 1 if failed or count == 0 else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
