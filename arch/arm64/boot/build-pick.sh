#!/bin/bash
# Two independent PE executables for the K40 RAM menu. The IDNT entry
# supplies the real phone identity at run time, as in a normal bench run.
set -eu
umask 077
here=$(cd "$(dirname "$0")" && pwd)
export HAKIOS=$(cd "$here/../../.." && pwd)
. "$HAKIOS/build.config.loader"
mkdir -p "$1"
out=$(cd "$1" && pwd)
cd "$here"
KCONFIG_FRAGMENTS="${KCONFIG_FRAGMENTS:-hakios}" python3 -B "$HAKIOS/tools/gen_headers.py" --out "$out/boards"
python3 -B mkidentity.py --placeholder > "$out/identity.h"
for part in pick loader; do
    addr=0xA3000000
    opt=()
    if [ "$part" = loader ]; then
        addr=$LOADER_BASE
        opt=(-DK40_PICK_CHILD=1 -DLOADER_IDENTITY="\"$out/identity.h\"")
    fi
    "$LOADER_CC" --target="$LOADER_TARGET" -ffreestanding -fno-builtin -fno-stack-protector -fshort-wchar \
        -mgeneral-regs-only -mstrict-align -O1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
        -Wno-unused-variable -I"$out/boards" -iquote "$HAKIOS/drivers" "${opt[@]}" \
        -c "$part.c" -o "$out/$part.obj"
    "$LOADER_LINK" /subsystem:efi_application /entry:efi_main /nodefaultlib /base:"$addr" /Brepro \
        "/out:$out/$part.efi" "$out/$part.obj"
done
