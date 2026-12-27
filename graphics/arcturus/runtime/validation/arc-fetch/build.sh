#!/bin/bash
# SPDX-License-Identifier: MIT
# Run locally with the same toolchain as darwin/userland/arcturus.sh.
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
# shellcheck source=../../../../../darwin/userland/env.sh
source "$root/darwin/userland/env.sh"
out=$OBJ/arc-fetch
mkdir -p "$out"
# The local xnu-clang wrapper filters -Werror. Run a strict frontend check before linking.
"${XNU_CLANG_DIR:+$XNU_CLANG_DIR/}clang" -target arm64e-apple-ios16.0 -isysroot "$SDK" \
    -fobjc-arc -fblocks -Wall -Wextra -Werror -fsyntax-only "$here/ArcFetch.m"
# shellcheck disable=SC2086
XNU_WARNINGS=1 $DYN -fobjc-arc -fblocks -Wall -Wextra -Werror -framework Foundation -framework CoreFoundation \
    -framework Metal -o "$out/ArcFetch" "$here/ArcFetch.m"
pac_strip "$out/ArcFetch"
"$LDID" -S "$out/ArcFetch"
printf 'EXTRA_BIN=%q RC_JOBS=%q\n' "$out/ArcFetch" "$here/rc.jobs"
