#!/bin/bash
# SPDX-License-Identifier: MIT
# Build both /hakios/bin/ArcCheck (EXTRA_BIN) and the UIKit bundle. Local artifacts only.
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
# shellcheck source=../../../../../darwin/userland/env.sh
source "$root/darwin/userland/env.sh"
out="$OBJ/arc-check"
mkdir -p "$out/ArcCheck.app"
probe=()
case "${ARC_UI_PROBE:-0}" in
	0) ;;
	1) probe=(-DARC_UI_PROBE) ;;
	*) echo 'ARC_UI_PROBE must be 0 or 1' >&2; exit 2 ;;
esac
flags=(-fobjc-arc -fblocks -Wall -Wextra -Wno-unused-parameter -framework Foundation -framework Metal -framework QuartzCore)
# shellcheck disable=SC2086
$DYN "${flags[@]}" -o "$out/ArcCheck" "$here/ArcCheck.m"
# shellcheck disable=SC2086
$DYN "${flags[@]}" -DARC_UI "${probe[@]}" -framework UIKit -framework CoreGraphics -o "$out/ArcCheck.app/ArcCheck" "$here/ArcCheck.m"
cp "$here/Info.plist" "$out/ArcCheck.app/"
for binary in "$out/ArcCheck" "$out/ArcCheck.app/ArcCheck"; do
	pac_strip "$binary"
	file "$binary"
done
"$LDID" -S "$out/ArcCheck"
"$LDID" -S -Icom.hakios.ArcCheck "$out/ArcCheck.app/ArcCheck"
printf 'EXTRA_BIN=%q RC_JOBS=%q\n' "$out/ArcCheck" "$here/rc.jobs"
