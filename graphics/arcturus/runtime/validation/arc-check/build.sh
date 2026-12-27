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
case "${ARC_UI_FPS:-0}" in
	0) ;;
	1) [ "${#probe[@]}" -eq 0 ] || { echo 'Select one UI probe' >&2; exit 2; }
	   probe=(-DARC_UI_FPS) ;;
	*) echo 'ARC_UI_FPS must be 0 or 1' >&2; exit 2 ;;
esac
case "${ARC_UI_COMPARE:-0}" in
	0) ;;
	1) [ "${#probe[@]}" -eq 0 ] || { echo 'Select one UI probe' >&2; exit 2; }
	   probe=(-DARC_UI_FPS -DARC_UI_COMPARE -lz) ;;
	*) echo 'ARC_UI_COMPARE must be 0 or 1' >&2; exit 2 ;;
esac
flags=(-fobjc-arc -fblocks -Wall -Wextra -Wno-unused-parameter -framework Foundation -framework Metal -framework QuartzCore)
# shellcheck disable=SC2086
$DYN "${flags[@]}" -o "$out/ArcCheck" "$here/ArcCheck.m"
# shellcheck disable=SC2086
$DYN "${flags[@]}" -DARC_UI "${probe[@]}" -framework UIKit -framework CoreGraphics -o "$out/ArcCheck.app/ArcCheck" "$here/ArcCheck.m"
cp "$here/Info.plist" "$out/ArcCheck.app/"
if [ "${ARC_UI_FPS:-0}" = 1 ] || [ "${ARC_UI_COMPARE:-0}" = 1 ]; then
	python3 -I -B - "$out/ArcCheck.app/Info.plist" <<'PYTHON'
from pathlib import Path
import plistlib
import sys

path = Path(sys.argv[1])
info = plistlib.loads(path.read_bytes())
info['CADisableMinimumFrameDurationOnPhone'] = True
path.write_bytes(plistlib.dumps(info, sort_keys=False))
PYTHON
fi
for binary in "$out/ArcCheck" "$out/ArcCheck.app/ArcCheck"; do
	pac_strip "$binary"
	file "$binary"
done
"$LDID" -S "$out/ArcCheck"
"$LDID" -S -Icom.hakios.ArcCheck "$out/ArcCheck.app/ArcCheck"
printf 'EXTRA_BIN=%q RC_JOBS=%q\n' "$out/ArcCheck" "$here/rc.jobs"
