#!/bin/bash
# assemble.sh -- the kit of iOS 27 for the Redmi K40 / POCO F3 / Mi 11X: makes the folder that starts it, on your computer,
# with what cannot be published: Apple's files from Apple's servers, the firmware from your own phone.
#
#   ./assemble.sh [STEP...]        every step (scripts/alioth.sh all), or those named; README.md says what they are
#
# On a Windows drive (WSL's /mnt/c ...) the work is done in the Linux file system instead, where file names may differ in
# case only and everything is many times faster; only the finished folder is written beside the kit. ALIOTH_WORK=DIR:
# another place for the work.
set -euo pipefail
umask 077
KIT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
[ -f "$KIT/source/scripts/alioth.sh" ] && [ -f "$KIT/prebuilt/SHA256SUMS" ] || { echo "assemble: this is not an unpacked kit ($KIT)" >&2; exit 1; }
WORK=$KIT
case "$KIT" in
/mnt/[a-z]/*)
	WORK=${ALIOTH_WORK:-$HOME/$(basename "$KIT" | tr -c 'A-Za-z0-9._\n-' _)}
	echo "assemble: working in $WORK (the Linux file system); the finished folder comes beside the kit"
	mkdir -p "$WORK"
	cp -r "$KIT/source" "$KIT/prebuilt" "$WORK/"
	# (a Windows drive has every file executable, and an unzipped script none)
	export OUT=${OUT:-$(dirname "$KIT")/ios27-alioth}
	;;
esac
export PREBUILT=${PREBUILT:-$WORK/prebuilt} IOS=${IOS:-$WORK/ios27} OUT=${OUT:-$(dirname "$KIT")/ios27-alioth}
find "$WORK/source" \( -name '*.sh' -o -name '*.py' \) -type f -exec chmod u+x {} +
chmod u+x "$WORK/source/bench"
# Programs copied into the small image need their original modes, even on a Windows extraction.
find "$WORK/prebuilt/programs" -type f -exec chmod 755 {} +
if [ $# = 0 ]; then set -- all; fi
exec bash "$WORK/source/scripts/alioth.sh" "$@"
