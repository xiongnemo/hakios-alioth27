#!/bin/bash
# SPDX-License-Identifier: MIT
# Run locally with the same toolchain as darwin/userland/arcturus.sh.
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
# shellcheck source=../../../../../darwin/userland/env.sh
source "$root/darwin/userland/env.sh"
out=$OBJ/arc-scale
names=(ArcScale ArcMPS)
query=0
mips=0
if [[ $# == 1 && $1 == --query ]]; then
    out=$OBJ/arc-scale-query
    names=(ArcScale)
    query=1
elif [[ $# == 1 && $1 == --mips ]]; then
    out=$OBJ/arc-scale-mips
    names=(ArcScale)
    query=1
    mips=1
elif [[ $# != 0 ]]; then
    echo "usage: build.sh [--query|--mips]" >&2
    exit 2
fi
mkdir -p "$out"
for name in "${names[@]}"; do
    mode=0
    if [[ $name == ArcMPS || $query == 1 ]]; then mode=1; fi
    flags=(-DSCALE_PROBE="$mode" -DSCALE_QUERY="$query" -DSCALE_MIPS="$mips")
    # The local xnu-clang wrapper filters -Werror. Run a strict frontend check before linking.
    "${XNU_CLANG_DIR:+$XNU_CLANG_DIR/}clang" -target arm64e-apple-ios16.0 -isysroot "$SDK" \
        "${flags[@]}" -fobjc-arc -fblocks -Wall -Wextra -Werror -fsyntax-only "$here/ArcScale.m"
    # shellcheck disable=SC2086
    XNU_WARNINGS=1 $DYN "${flags[@]}" -fobjc-arc -fblocks -Wall -Wextra -Werror -framework Foundation -framework CoreFoundation \
        -framework Metal -framework MetalPerformanceShaders -o "$out/$name" "$here/ArcScale.m"
    pac_strip "$out/$name"
    "$LDID" -S "$out/$name"
done
if [[ $query == 1 ]]; then
    printf 'EXTRA_BIN="%s" RC_JOBS=%q\n' "$out/ArcScale" "$here/rc.query"
    exit 0
fi
printf 'EXTRA_BIN="%s %s" RC_JOBS=%q\n' "$out/ArcScale" "$out/ArcMPS" "$here/rc.jobs"
