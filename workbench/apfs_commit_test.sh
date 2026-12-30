#!/bin/bash
# A logical 48 GiB Data volume, with only the allocated prefix on the host.
set -euo pipefail
cd "$(dirname "$0")/.."
cc=${CC:-cc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if ! printf '#include <zlib.h>\n#include <openssl/sha.h>\n' | "$cc" -E -x c - >/dev/null 2>&1; then
	echo 'apfs_commit_test skipped (needs zlib and OpenSSL headers)'
	exit 0
fi
src=fs/apfs
python3 -B tools/apfs/mkvarapfs.py --dsu "$tmp/empty" 49152
"$cc" -std=c11 -O1 -w -Itools/apfs/host-shim -c "$src/apfs_deflate.c" -o "$tmp/inflate.o"
"$cc" -std=gnu11 -O1 -Wall -Wextra -Wno-unused-parameter -I"$src" -Itools/apfs \
	workbench/apfs_commit_test.c "$src"/apfs_{node,w,bt,fsw,lib,zbitmap}.c \
	"$tmp/inflate.o" -lz -lcrypto -pthread -o "$tmp/write"
"$tmp/write" "$tmp/empty"
