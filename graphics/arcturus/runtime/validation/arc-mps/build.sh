#!/bin/bash
# SPDX-License-Identifier: MIT
# Run locally with the same toolchain as darwin/userland/arcturus.sh.
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
# shellcheck source=../../../../../darwin/userland/env.sh
source "$root/darwin/userland/env.sh"
out=$OBJ/arc-mps
flags=()
if [[ $# == 1 && $1 == --fp32 ]]; then
    out=$OBJ/arc-mps-fp32
    flags+=(-DARC_MPS_FP32=1)
elif [[ $# != 0 ]]; then
    echo "usage: build.sh [--fp32]" >&2
    exit 2
fi
mkdir -p "$out"
# The local xnu-clang wrapper filters -Werror. Run a strict frontend check before linking.
"${XNU_CLANG_DIR:+$XNU_CLANG_DIR/}clang" -target arm64e-apple-ios16.0 -isysroot "$SDK" \
    "${flags[@]}" -fobjc-arc -fblocks -Wall -Wextra -Werror -fsyntax-only "$here/ArcMPS.m"
# shellcheck disable=SC2086
XNU_WARNINGS=1 $DYN "${flags[@]}" -fobjc-arc -fblocks -Wall -Wextra -Werror -framework Foundation -framework CoreFoundation \
    -framework Metal -framework MetalPerformanceShaders -o "$out/ArcMPS" "$here/ArcMPS.m"
pac_strip "$out/ArcMPS"
"$LDID" -S "$out/ArcMPS"
printf 'EXTRA_BIN=%q RC_JOBS=%q\n' "$out/ArcMPS" "$here/rc.jobs"
