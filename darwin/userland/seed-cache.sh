#!/usr/bin/env bash
# root26-darwin.sh calls this on a fresh image tree. mkapfs preserves modes. The host's captures
# may be private, but the copy in /hakios/share has to be readable by non-root system processes.
set -eo pipefail
src=$1
dst=$2
[ -d "$src" ] || exit 0
files=()
for file in "$src"/*.stage "$src"/*.kernel; do
	if [ -L "$file" ]; then
		echo "seed-cache.sh: unexpected symlink in cache: $file" >&2
		exit 1
	fi
	[ -f "$file" ] || continue
	files+=("$file")
done
[ "${#files[@]}" -gt 0 ] || exit 0
mkdir -m 755 "$dst"
install -m 644 "${files[@]}" "$dst/"
echo "  Arcturus: ${#files[@]} compiled cache entries from an earlier boot ($(du -sh "$dst" | cut -f1))"
