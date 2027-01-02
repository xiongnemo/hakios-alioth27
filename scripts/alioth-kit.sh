#!/bin/bash
# alioth-kit.sh -- packs the kit of iOS 27 for the Redmi K40 / POCO F3 / Mi 11X: this repository's sources at HEAD and our
# programs, ready made, so that nobody needs the kernel's toolchain, theos and Mesa to try it.
#
#   scripts/alioth-kit.sh VERSION --kernel FILE --loader FILE --programs DIR --built-from COMMIT [--out DIR]
#
#   --kernel      mach.development.bcm2837 of the workflow `alioth` (or of kernel/build.sh)
#   --loader      its loader.efi, built with the placeholder identity: the payload carries the real one
#   --programs    the directory OBJ of inj26.sh, arcturus.sh and root26-darwin.sh
#   --built-from  the commit all of them were built from
#
# Writes OUT/alioth27-prebuilt-VERSION.tar.gz (the programs alone, for scripts/alioth.sh in a clone) and
# OUT/alioth27-kit-VERSION.zip (sources, programs, assemble.bat, assemble.sh). Stops at anything that must not be published:
# nothing of Apple's, of the phone's maker or of the packer's computer may be in it. Uploads nothing.
set -euo pipefail
umask 022
TOP=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$TOP"
die() { echo "alioth-kit.sh: $*" >&2; exit 1; }
VERSION=${1:-}
[[ "$VERSION" =~ ^[0-9][0-9A-Za-z.-]*$ ]] || die "usage: scripts/alioth-kit.sh VERSION --kernel FILE --loader FILE --programs DIR --built-from COMMIT [--out DIR]"
shift
KERNEL='' LOADER='' PROGRAMS='' FROM='' OUT=$TOP/build/kit
while [ $# -gt 0 ]; do
	[ $# -ge 2 ] || die "$1 wants a value"
	case "$1" in
	--kernel) KERNEL=$2 ;;
	--loader) LOADER=$2 ;;
	--programs) PROGRAMS=$2 ;;
	--built-from) FROM=$2 ;;
	--out) OUT=$2 ;;
	*) die "unknown option $1" ;;
	esac
	shift 2
done
[ -s "$KERNEL" ] && [ -s "$LOADER" ] && [ -d "$PROGRAMS" ] || die "--kernel, --loader and --programs are wanted"
FROM=$(git rev-parse --verify "$FROM^{commit}") || die "--built-from is no commit"
[ -z "$(git status --porcelain --untracked-files=no)" ] || die "the checkout has changes that are not committed"
# what the programs were built from must be what the kit's sources say: only documents and these scripts may differ
CHANGED=$(git diff --name-only "$FROM" HEAD -- arch drivers kernel init lib graphics/arcturus/src graphics/arcturus/include graphics/arcturus/runtime \
	components userland darwin/userland include iokit boot fs security crypto Kconfig 'build.config.*' |
	sed -E '/\.md$|^darwin\/userland\/(env|root26-darwin)\.sh$|\/validation\//d')
[ -z "$CHANGED" ] || die "sources changed since $FROM: $CHANGED"

# our programs by name: a library that only an option nobody has here asks for stays out, and nothing else gets in by accident
OURS="init stage0 child var_store to_bench net_test rwtouch apfsrw_test xtra_fetch location_on pm_test cpu_test torch_test record_test
	devname_test blue_test oslog HakiosAudio ArcturusEngine hakios-tweaktest.dylib libhakios.dylib libhakios-app.dylib
	libhakios-backlight.dylib libhakios-bluetool.dylib libhakios-brightness.dylib libhakios-camapp.dylib libhakios-capture.dylib
	libhakios-chrono.dylib libhakios-console.dylib libhakios-gnss.dylib libhakios-heic.dylib libhakios-island.dylib
	libhakios-layers.dylib libhakios-locationd.dylib libhakios-mad.dylib libhakios-poster.dylib libhakios-rate.dylib
	libhakios-sb.dylib libhakios-setup.dylib libhakios-statusbar.dylib libhakios-tweaks.dylib libhakios-video.dylib libhakios-wallpaper.dylib
	libhakios-weather.dylib liblocationd-silo.dylib"
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
WORK=$(mktemp -d "$OUT/.alioth-kit.XXXXXXXX")
trap 'rm -rf -- "$WORK"' EXIT
P=$WORK/prebuilt
mkdir -p "$P/programs" "$P/licenses"
for name in $OURS; do
	[ -s "$PROGRAMS/$name" ] || die "no $PROGRAMS/$name"
	install -m755 "$PROGRAMS/$name" "$P/programs/$name"
done
install -m644 "$KERNEL" "$P/mach.development.bcm2837"
install -m644 "$LOADER" "$P/loader.efi"
mkdir -p "$P/licenses/graphics/arcturus"
cp -r LICENSES NOTICE.md "$P/licenses/"
cp graphics/arcturus/LICENSE graphics/arcturus/NOTICE "$P/licenses/graphics/arcturus/"
for notice in preferred/MIT other/{APSL-2.0,GPL-2.0,Apache-2.0,OPENSOLARIS.LICENSE} \
	third-party/{Mesa-25.0.7-NOTICES,kernel,xnu,libdeflate,libzbitmap}.txt; do
	[ -s "$P/licenses/LICENSES/$notice" ] || die "missing licence or notice: $notice"
done
{
	echo "alioth27 $VERSION, built from $FROM of github.com/xiongnemo/hakios-alioth27"
	echo "iOS 27.2 (24B119), Redmi K40 / POCO F3 / Mi 11X (alioth)"
	echo "APSL 2.0 covered source and build scripts: https://github.com/xiongnemo/hakios-alioth27/tree/$FROM"
	echo "Kit source/ and packaging: https://github.com/xiongnemo/hakios-alioth27/tree/$(git rev-parse HEAD)"
	echo "See licenses/NOTICE.md and licenses/LICENSES/other/APSL-2.0"
} > "$P/BUILD"
[ "$(head -c 4 "$P/mach.development.bcm2837" | od -An -tx1 | tr -d ' \n')" = cffaedfe ] || die "$KERNEL is no kernel"
[ "$(head -c 2 "$P/loader.efi")" = MZ ] || die "$LOADER is no loader"
# (Linux's tables of the speakers' amplifiers are GPL-2.0-only, the kernel is under Apple's licence: they come as a file)
python3 - "$P/mach.development.bcm2837" <<'PY' || die "$KERNEL has Linux's CS35L41 tables compiled into it"
import sys
sys.path.insert(0, 'darwin/tools')
import cs35l41_trims as trims
kernel, tables = open(sys.argv[1], 'rb').read(), trims.tables(open('drivers/board/cs35l41_otp.h').read())
sys.exit(any(trims.pack([t, []])[12:12 + 8 * 8] in kernel for t in tables))
PY
# XNU as Apple publishes it has files under osfmk/corecrypto whose own header asks not to pass them on. Every kernel made of
# XNU has them. LICENSES/third-party/xnu.txt lists them; a kernel without them is being worked on, and this line goes with it.
echo "alioth-kit.sh: the kernel has XNU's corecrypto files in it: LICENSES/third-party/xnu.txt" >&2
# Do not print private matches. Read the full stream so an early match cannot
# turn into a false negative through pipefail and SIGPIPE.
while IFS= read -r -d '' file; do
	case "$(od -An -tx1 -N4 "$file" | tr -d ' \n')" in 584e5550|49444e54) die "$file is an image or an identity" ;; esac
	strings -n 6 "$file" > "$WORK/scan"
	if ! awk '
		/\/home\/(runner|user)\// {gsub(/\/home\/(runner|user)\//,"")}
		{gsub(/00:00:00:00:00:00|ff:ff:ff:ff:ff:ff/,"")}
		/\/home\/|\/Users\/|\/mnt\/[a-z]\/|[A-Z]:\\Users|[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]|192\.168\./ {bad=1}
		END {exit bad}' "$WORK/scan"; then
		die "$file names somebody's computer or network"
	fi
done < <(find "$P" -type f -print0)
(cd "$P" && find . -type f ! -name SHA256SUMS -printf '%P\n' | LC_ALL=C sort | xargs -d '\n' sha256sum > SHA256SUMS)
WHEN=@$(git log -1 --format=%ct)
find "$P" -exec touch -d "$WHEN" {} +
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="$WHEN" -C "$P" -cf - . | gzip -n9 > "$OUT/alioth27-prebuilt-$VERSION.tar.gz"

K=$WORK/alioth27-kit-$VERSION
mkdir -p "$K"
git archive --prefix=source/ HEAD | tar -xf - -C "$K"
cp -r "$P" "$K/prebuilt"
install -m755 scripts/kit/assemble.sh "$K/assemble.sh"
sed 's/\r$//; s/$/\r/' scripts/kit/assemble.bat > "$K/assemble.bat"        # (cmd.exe wants its line ends)
cp Documentation/alioth-kit.md "$K/README.md"
cp Documentation/alioth-kit.zh.md "$K/README.zh.md"
find "$K" -exec touch -d "$WHEN" {} +
rm -f "$OUT/alioth27-kit-$VERSION.zip"
(cd "$WORK" && python3 - "alioth27-kit-$VERSION" "$OUT/alioth27-kit-$VERSION.zip" <<'PY'
import os, sys, time, zipfile
top, out = sys.argv[1:]
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for folder, folders, names in os.walk(top):
        folders.sort()
        for name in sorted(names):
            path = os.path.join(folder, name)
            info = zipfile.ZipInfo(path, time.gmtime(os.stat(path, follow_symlinks=False).st_mtime)[:6])
            info.create_system = 3
            info.compress_type = zipfile.ZIP_DEFLATED
            if os.path.islink(path):
                info.external_attr = 0o120777 << 16
                z.writestr(info, os.readlink(path))
            else:
                info.external_attr = (0o100755 if os.access(path, os.X_OK) else 0o100644) << 16
                with open(path, 'rb') as f:
                    z.writestr(info, f.read())
PY
)
(cd "$OUT" && sha256sum "alioth27-kit-$VERSION.zip" "alioth27-prebuilt-$VERSION.tar.gz" | tee "SHA256SUMS-$VERSION")
ls -la "$OUT"
