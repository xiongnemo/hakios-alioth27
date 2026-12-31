#!/bin/bash
# alioth.sh -- iOS 27.2 on a Redmi K40 / POCO F3 / Mi 11X from this repository: from Apple's IPSW and the phone to iOS running,
# step by step or all of it. Everything runs in the phone's RAM: nothing here writes, erases or flashes its storage, and a
# restart brings Android back.
#
#   scripts/alioth.sh all        every step below but `start`, in order; what is done already is left alone
#   scripts/alioth.sh start      starts iOS on the phone, from the images made here
#
#   check      what this computer lacks (a Linux, or WSL on Windows; apt installs it when you say so)
#   tools      ipsw, ldid, 7-Zip and Android's platform tools, by their makers, checked, into IOS/tools
#   ipsw       the IPSW of iOS 27.2 for the iPhone 11 from Apple's servers: 11 GB (IPSW=FILE: the one you have)
#   unpack     Apple's files out of it, their pointer authentication taken out (this phone's processor has none)
#   firmware   the phone's own firmware from its Android, read as root; then the Wi-Fi network iOS is to join, if any
#   uefi       the phone's UEFI build, from the iOS 16.5 port's repository, checked
#   programs   our kernel, loader, Metal driver and libraries: ready made (prebuilt/, or downloaded), or built here with
#              BUILD=1 (needs theos and the kernel's toolchain: Documentation/building.md)
#   images     the small image and the system image
#   package    a folder with start.bat, for Windows: iOS started by a double click
#
# Set before, when the default does not suit:
#   IOS=DIR        Apple's files and the images (60 GB; default: ios27 beside this repository)
#   OUT=DIR        the folder of `package` (default: ios27-alioth beside the repository; in WSL in your Windows home)
#   PREBUILT=DIR   our programs, ready made (default: prebuilt/ of this repository; the kit has it)
#   ADB=FILE FASTBOOT=FILE SERIAL=S     the phone's tools, and one phone of several
#   SSID=... PSK=...                    the Wi-Fi network, without the question (SSID= : none)
#   IOS_FROM=DIR   an IPSW unpacked by this script before; SYSTEM_IMAGE=FILE  a system image made before
#   YES=1          no questions: apt may install, no Wi-Fi network unless SSID is set
#
# What it makes is yours alone: Apple's files, the vendor's firmware, this phone's calibration and addresses, the passphrase
# of your Wi-Fi. Pass on the repository or the kit, never the images. The guide: Documentation/alioth-kit.md.
set -euo pipefail
# (launchd refuses job files that others may write, whatever this computer's umask)
umask 022
TOP=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$TOP"
export IOS=${IOS:-$(dirname "$TOP")/ios27}
case "$TOP$IOS" in *[[:space:]]*) echo "alioth.sh: use paths without spaces for the tree and IOS directory" >&2; exit 1 ;; esac
[[ "$IOS" = /* && "$IOS" != / ]] || { echo "alioth.sh: IOS must name a dedicated absolute directory" >&2; exit 1; }
PREBUILT=${PREBUILT:-$TOP/prebuilt}
FIRMWARE=$TOP/firmware/alioth
BUILD_ID=24B119
IPSW_NAME=iPhone12,1_27.2_24B119_Restore.ipsw
IPSW_URL=https://updates.cdn-apple.com/2026FallFCS/22a2de9b-5ef9-44b7-9ace-62f861167fd8/$IPSW_NAME
IPSW_SHA=35cb92a648aa7ed8fa1c609f4f900bc6e51e339f4b7c2e3b66ecc39f5f23906a
UEFI_URL=https://raw.githubusercontent.com/xiongnemo/hakios-alioth/kit-v1.15/devices/redmi-k40/prebuilt
TOOLS=$IOS/tools

say() { printf '\n== %s\n' "$*"; }
note() { printf '   %s\n' "$*"; }
die() { printf 'alioth.sh: %s\n' "$*" >&2; exit 1; }
wsl() { grep -qi microsoft /proc/version 2> /dev/null; }
ask() { REPLY=; [ "${YES:-0}" != 1 ] && [ -t 0 ] || return 0; read -r -p "$1" REPLY || REPLY=; }
sha() { sha256sum "$1" | cut -d' ' -f1; }
# FILE URL SHA256: there and right, or fetched (continued where it stopped) and checked
fetch() {
	local file=$1 url=$2 want=$3
	[[ $want =~ ^[0-9a-f]{64}$ ]] || die "missing SHA-256 for $(basename "$file")"
	[ ! -L "$file" ] && [ ! -L "$file.part" ] || die "refusing a download through a symbolic link"
	[ ! -f "$file" ] || [ "$(sha "$file")" != "$want" ] || return 0
	mkdir -p "$(dirname "$file")"
	note "$(basename "$file")"
	if [ -f "$file.part" ] && [ "$(sha "$file.part")" = "$want" ]; then
		mv "$file.part" "$file"
		return 0
	fi
	local how=(--progress-bar)
	[ -t 2 ] || how=(-sS)
	local rc=0
	curl -fL --retry 5 --retry-delay 3 -C - -o "$file.part" "${how[@]}" "$url" || rc=$?
	# A stale partial file or a server without range support must not break every retry.
	if [ "$rc" = 33 ] || [ "$rc" = 36 ]; then
		curl -fL --retry 5 --retry-delay 3 -o "$file.part" "${how[@]}" "$url" || die "not fetched: $url"
	elif [ "$rc" != 0 ]; then
		die "not fetched: $url (run this again to resume, or move $file.part aside to start over)"
	fi
	if [ "$(sha "$file.part")" != "$want" ]; then
		rm -f "$file.part"
		die "$(basename "$file") is not the file it should be (its SHA-256 differs): deleted, run this again"
	fi
	mv "$file.part" "$file"
}

# --- this computer -----------------------------------------------------------------------------------
case "$(uname -s) $(uname -m)" in
	"Linux x86_64") ARCH=x86_64 ;;
	"Linux aarch64") ARCH=aarch64 ;;
	*) ARCH= ;;
esac
seven() {
	local banner
	command -v "$1" >/dev/null || return 1
	banner=$("$1" 2>&1) || return 1
	[[ "$banner" =~ 7-Zip[^0-9]*([0-9]+) ]] && (( BASH_REMATCH[1] >= 23 ))
}
# Resolve defaults again after step_tools. On a fresh WSL install there is no adb.exe yet.
use_tools() {
	export PATH=$TOOLS/bin:$PATH
	if wsl; then
		export ADB=${ADB:-$TOOLS/platform-tools/adb.exe} FASTBOOT=${FASTBOOT:-$TOOLS/platform-tools/fastboot.exe}
	else
		export ADB=${ADB:-adb} FASTBOOT=${FASTBOOT:-fastboot}
	fi
}

step_check() {
	say "this computer"
	local c
	[ -n "$ARCH" ] || die "a Linux on x86_64 or aarch64 is needed (on Windows: WSL). This is $(uname -s) $(uname -m)"
	if wsl; then
		for c in wslpath powershell.exe cmd.exe; do
			command -v "$c" >/dev/null || die "WSL cannot run $c. Enable Windows interop and check PATH."
		done
	fi
	local lacks=()
	for c in python3:python3 cc:build-essential make:build-essential curl:curl unzip:unzip xz:xz-utils git:git file:file \
		tar:tar gzip:gzip flock:util-linux timeout:coreutils awk:mawk sha256sum:coreutils openssl:openssl; do
		command -v "${c%%:*}" > /dev/null || lacks+=("${c#*:}")
	done
	if command -v cc > /dev/null; then
		printf '#include <openssl/sha.h>\nint main(void){return SHA256_DIGEST_LENGTH==32?0:1;}\n' | cc -x c - -lcrypto -o /dev/null 2> /dev/null || lacks+=(libssl-dev)
	else
		lacks+=(libssl-dev)
	fi
	if [ ${#lacks[@]} -gt 0 ]; then
		mapfile -t lacks < <(printf '%s\n' "${lacks[@]}" | sort -u)
		note "missing: ${lacks[*]}"
		command -v apt-get > /dev/null || die "install them, then run this again"
		if [ "${YES:-0}" != 1 ]; then
			ask "   install them with apt? [y/N] "
			case "$REPLY" in y|Y|yes|YES) ;; *) die "install the missing packages, then run this again" ;; esac
		fi
		local sudo=
		if [ "$(id -u)" != 0 ]; then
			command -v sudo >/dev/null || die "no sudo: ask an administrator to install the missing packages"
			sudo=sudo
		fi
		$sudo apt-get update -qq
		$sudo apt-get install -y -qq "${lacks[@]}" > /dev/null
	fi
	(umask 077; mkdir -p "$IOS")
	local probe
	probe=$(mktemp -d "$IOS/.kit-check.XXXXXXXX")
	: > "$probe/case"
	if [ -e "$probe/CASE" ]; then
		rm -f "$probe/case"; rmdir "$probe"
		die "set IOS to a case-sensitive Linux directory"
	fi
	rm -f "$probe/case"; rmdir "$probe"
	if [ ! -f "$IOS/.stripped" ] && [ -z "${IOS_FROM:-}" ]; then
		local free partial=0
		# Do not require another 60 GiB on top of a partially downloaded IPSW.
		for c in "$IOS/$IPSW_NAME" "$IOS/$IPSW_NAME.part"; do
			[ -f "$c" ] || continue
			partial=$(($(stat -c %s "$c") >> 30))
			[ "$partial" -le 11 ] || partial=0
			break
		done
		free=$(($(df -Pk "$IOS" | awk 'NR == 2 { print $4 }') >> 20))
		note "$free GiB free at $IOS"
		[ "$((free + partial))" -ge 60 ] || die "60 GiB including the IPSW are wanted there (IOS=DIR for another place)"
	fi
	note "ok"
}

step_tools() {
	say "the tools, by their makers"
	mkdir -p "$TOOLS/bin"
	local c d=$TOOLS/downloads
	if [ "$ARCH" = x86_64 ]; then
		fetch "$d/ipsw.tar.gz" https://github.com/blacktop/ipsw/releases/download/v3.1.739/ipsw_3.1.739_linux_x86_64.tar.gz 8124bdba7902e7627bae1bb2e1117c9cfcdc31de0f65ec55e341565ac6029a01
		fetch "$d/ldid" https://github.com/ProcursusTeam/ldid/releases/download/v2.1.5-procursus8/ldid_linux_x86_64 d7d8c8b06ec913b2778e3e2e0306b5383e83fafe994a3f8acf25f4a525e2a9e9
		seven 7z || fetch "$d/7z.tar.xz" https://github.com/ip7z/7zip/releases/download/25.01/7z2501-linux-x64.tar.xz 4ca3b7c6f2f67866b92622818b58233dc70367be2f36b498eb0bdeaaa44b53f4
	else
		fetch "$d/ipsw.tar.gz" https://github.com/blacktop/ipsw/releases/download/v3.1.739/ipsw_3.1.739_linux_arm64.tar.gz 1df59830692c44d7fc956eeba7e94234791f663fd74c0b16780c82808e6b1c62
		fetch "$d/ldid" https://github.com/ProcursusTeam/ldid/releases/download/v2.1.5-procursus8/ldid_linux_aarch64 8878c8fb918b4047df94e703346913ba92d5901054095e3d5b7dfa192f9a624e
		seven 7z || fetch "$d/7z.tar.xz" https://github.com/ip7z/7zip/releases/download/25.01/7z2501-linux-arm64.tar.xz 39c5140f02ce4436599303c59a149f654cb1bbc47cdc105a942120d747ae040d
	fi
	# Install from the verified inputs on every retry, including an interrupted extraction.
	tar -xzf "$d/ipsw.tar.gz" -C "$TOOLS/bin" ipsw
	install -m755 "$d/ldid" "$TOOLS/bin/ldid"
	if ! seven 7z; then
		tar -xJf "$d/7z.tar.xz" -C "$TOOLS/bin" 7zz
		ln -sf 7zz "$TOOLS/bin/7z"
	fi
	# Stable channel in Google's repository2-1.xml. Pin both downloads.
	if wsl; then
		fetch "$d/platform-tools-win.zip" https://dl.google.com/android/repository/platform-tools_r37.0.3-win.zip 89d108360a3bf2924d3bea837239edaccc22fd6ff5befd3787c4348a9fe4f09d
		unzip -q -o "$d/platform-tools-win.zip" -d "$TOOLS"
		chmod +x "$TOOLS"/platform-tools/*.exe
	elif ! { command -v "$ADB" && command -v "$FASTBOOT"; } >/dev/null || [ -e "$d/platform-tools-linux.zip" ]; then
		[ "$ARCH" = x86_64 ] || die "adb and fastboot: apt install adb fastboot"
		fetch "$d/platform-tools-linux.zip" https://dl.google.com/android/repository/platform-tools_r37.0.3-linux.zip 214548146cadb2ca3508143d8a1d4be4c59de5bb837253e3ede89ed74cf450d1
		unzip -q -o "$d/platform-tools-linux.zip" -d "$TOOLS"
		ln -sf ../platform-tools/adb ../platform-tools/fastboot "$TOOLS/bin/"
	fi
	use_tools
	ipsw version > /dev/null 2>&1 || die "ipsw does not run here"
	for c in "$ADB" "$FASTBOOT" ldid; do
		command -v "$c" >/dev/null || die "cannot find $c"
	done
	seven 7z || die "no 7-Zip of version 23 or newer"
	note "ok"
}

unpacked() {
	[ -f "$IOS/.stripped" ] || return 1
	local part
	for part in BuildManifest.plist cryptex DeviceTree.bin rootfs var.skel dyld-strip dyld; do
		[ -e "$IOS/$part" ] || die "incomplete IOS workspace ($part missing): use a fresh IOS directory"
	done
	[ -s "$IOS/dyld-strip/dyld_shared_cache_arm64e" ] || die "incomplete dyld cache in $IOS"
	python3 -IB - "$IOS/BuildManifest.plist" "$BUILD_ID" <<'PY' || die "wrong IPSW in $IOS: choose a fresh IOS directory"
import plistlib, sys
with open(sys.argv[1], "rb") as f:
    m = plistlib.load(f)
sys.exit(m.get("ProductBuildVersion") != sys.argv[2] or "iPhone12,1" not in m.get("SupportedProductTypes", []))
PY
}

CHECKED_IPSW=
step_ipsw() {
	[ -z "${IOS_FROM:-}" ] || return 0
	unpacked && return 0
	say "iOS 27.2 for the iPhone 11, from Apple's servers: 11 GB"
	if [ -n "${IPSW:-}" ]; then
		[ -f "$IPSW" ] || die "no $IPSW"
		note "checking $IPSW"
		[ "$(sha "$IPSW")" = "$IPSW_SHA" ] || die "$IPSW is not $IPSW_NAME as Apple gives it (its SHA-256 differs)"
	else
		fetch "$IOS/$IPSW_NAME" "$IPSW_URL" "$IPSW_SHA"
	fi
	CHECKED_IPSW=$IPSW_NAME
	note "ok"
}

pacstrip() {
	local tool=$TOP/arch/arm64/tools/pacstrip
	[ -x "$tool" ] && [ ! "$tool.c" -nt "$tool" ] || cc -O2 -o "$tool" "$tool.c" -lcrypto
}

step_unpack() {
	unpacked && return 0
	# A separate invocation of "unpack" must check the IPSW just as "all" does.
	if [ -z "${IOS_FROM:-}" ] && [ "${CHECKED_IPSW:-}" != "$IPSW_NAME" ]; then step_ipsw; fi
	say "Apple's files: unpacked, their pointer authentication taken out"
	pacstrip
	if [ -n "${IOS_FROM:-}" ]; then
		local part
		for part in BuildManifest.plist cryptex DeviceTree.bin rootfs var.skel dyld-strip; do
			[ -e "$IOS_FROM/$part" ] || die "IOS_FROM=$IOS_FROM has no $part"
			ln -sfn "$(cd "$IOS_FROM" && pwd)/$part" "$IOS/$part"
		done
		ln -sfn cryptex/os/System/Library/Caches/com.apple.dyld "$IOS/dyld"
	else
		darwin/tools/unpack.sh "${IPSW:-$IOS/$IPSW_NAME}" "$IOS"
		rm -rf "$IOS/dyld-strip"
		local caches=("$IOS"/dyld/dyld_shared_cache_arm64e "$IOS"/dyld/dyld_shared_cache_arm64e.[0-9]*)
		arch/arm64/tools/pacstrip cache "$IOS/dyld-strip" "${caches[@]}"
		python3 darwin/tools/fips26.py "$IOS/dyld-strip" \
			AE2C707EB9149A03BA76C9B332CA5C2FBF758191271C221E28EACA40D8065C18 \
			F0BBB5196E13FC74FEF80014965B915B0882AD557535BCAA07E34BA4959771D1
	fi
	touch "$IOS/.stripped"
	unpacked
	[ ! -f "$IOS/$IPSW_NAME" ] || note "the IPSW is not needed any more: $IOS/$IPSW_NAME (11 GB) may be deleted"
}

phone_firmware() { [ -s "$FIRMWARE/fw/a650_sqe.fw" ] && [ -s "$FIRMWARE/fw/adsp.mdt" ]; }
select_android() {
	local rows
	rows=$("$ADB" devices | tr -d '\r') || die "adb could not list the phones"
	SERIAL=$(printf '%s\n' "$rows" | awk -v pick="${SERIAL:-}" '
		$1 != "List" && NF >= 2 && $1 !~ /^\*/ && (pick == "" || ("_" $1) == ("_" pick)) {
			n++; if ($2 == "device" && $1 !~ /[?]/) id=$1
		}
		END { if (n==1 && id!="") print id; else exit 1 }') ||
		die "one ready Android phone is needed. Approve USB debugging, disconnect other devices or set SERIAL"
	export SERIAL
}
step_firmware() {
	if phone_firmware && [ -z "${AGAIN:-}" ]; then
		note "the phone's firmware is there already ($FIRMWARE; AGAIN=1 reads it again)"
	else
		say "the phone's firmware, from its Android (USB debugging on; allow root for the shell when the phone asks)"
		select_android
		darwin/tools/pull-alioth-firmware.sh
	fi
	[ ! -f "$FIRMWARE/fw/network" ] || return 0
	if [ -z "${SSID+set}" ]; then
		say "the Wi-Fi network iOS is to join by itself (Enter: none, choose one in Settings later)"
		ask "   its name: "
		SSID=$REPLY
		if [ -n "$SSID" ] && [ -z "${PSK:-}" ]; then read -r -s -p "   its password: " PSK || PSK=; echo; fi
	fi
	[ -z "$SSID" ] || (umask 077; printf '%s\n%s\n' "$SSID" "${PSK:-}" > "$FIRMWARE/fw/network")
}

step_uefi() {
	say "the phone's UEFI build, from the iOS 16.5 port's repository"
	fetch "$FIRMWARE/uefi/SILICIUM_UEFI.fd" "$UEFI_URL/SILICIUM_UEFI.fd" bf3bcab227e910792626f98b750879996410e58389764f19abb53d51fa421a50
	fetch "$FIRMWARE/uefi/BootShim.bin" "$UEFI_URL/BootShim.bin" 310db2f5a44c9726b44e7560f7e0b644c030fcf47a66004b7a3de6ca1f2d78f9
	fetch "$FIRMWARE/uefi/device-tree.dtb" "$UEFI_URL/device-tree.dtb" 6a0fbafdb4e176a381075831bbac70e0a0ae6884cd7fe622dc8af6f3aa54b9aa
	note "ok"
}

verify_programs() {
	[ -z "${BUILD:-}" ] || return 0
	[ -s "$PREBUILT/BUILD" ] && [ -s "$PREBUILT/SHA256SUMS" ] &&
		(cd "$PREBUILT" && sha256sum --strict --quiet -c SHA256SUMS) ||
		die "missing or damaged prebuilt programs: run programs or unpack the matching kit again"
}
step_programs() {
	say "our kernel, loader, Metal driver and libraries"
	if [ -n "${BUILD:-}" ]; then
		note "built here"
		kernel/build.sh
		arch/arm64/boot/build.sh
		PREBUILT='' BOARD=alioth HAKIOS_BOARD=alioth BUILD=$BUILD_ID bash darwin/userland/inj26.sh
		BOARD=alioth HAKIOS_BOARD=alioth IOS_ARCH=arm64e ARCTURUS_CHIP=650 bash darwin/userland/arcturus.sh
		return 0
	fi
	if [ ! -f "$PREBUILT/SHA256SUMS" ]; then
		# shellcheck source=alioth.prebuilt
		source "$TOP/scripts/alioth.prebuilt"
		[ -n "${PREBUILT_URL:-}" ] || die "no ready-made programs for this commit: BUILD=1 builds them (Documentation/building.md)"
		fetch "$TOOLS/downloads/$PREBUILT_NAME" "$PREBUILT_URL" "$PREBUILT_SHA"
		mkdir -p "$PREBUILT"
		tar -xzf "$TOOLS/downloads/$PREBUILT_NAME" -C "$PREBUILT"
	fi
	verify_programs
	note "ready made: $(head -1 "$PREBUILT/BUILD")"
}

step_images() {
	unpacked || die "Apple's files first: scripts/alioth.sh unpack"
	verify_programs
	phone_firmware || die "the phone's firmware first: scripts/alioth.sh firmware"
	pacstrip
	local slpi=()
	[ ! -s "$FIRMWARE/slpi/slpi.mdt" ] || slpi=(SLPI_FW_DIR="$FIRMWARE/slpi" SLPI_REGISTRY=1)
	# (MKAPFS=none: a computer that happens to have mkapfs would make an empty data volume for the flash, which a start from
	# RAM never reads; on WSL 1 its scratch file takes 8 GB of the disk)
	local common=(BOARD=alioth HAKIOS_BOARD=alioth BUILD=$BUILD_ID OBJ="$IOS/obj" JB=0 MKAPFS=none)
	say "the small image: our programs, the phone's firmware"
	mkdir -p "$IOS/obj"
	[ -n "${BUILD:-}" ] || common+=(PREBUILT="$PREBUILT/programs")
	env "${common[@]}" SETUP=0 "${slpi[@]}" bash darwin/userland/root26-darwin.sh > "$IOS/small-image.log" 2>&1 ||
		{ tail -25 "$IOS/small-image.log"; die "the small image was not made (all of it: $IOS/small-image.log)"; }
	note "$IOS/root26-darwin.apfs"
	if [ -n "${SYSTEM_IMAGE:-}" ]; then
		[ -s "$SYSTEM_IMAGE" ] || die "no $SYSTEM_IMAGE"
		note "the system image: $SYSTEM_IMAGE"
		return 0
	fi
	if [ -s "$IOS/system27.apfs" ] && [ -z "${AGAIN:-}" ]; then
		note "the system image is there already ($IOS/system27.apfs; AGAIN=1 makes it anew)"
		return 0
	fi
	say "the system image: 4 GB packed, half an hour or more"
	rm -f "$IOS/system27.apfs.new"
	env "${common[@]}" METAL=1 LAUNCHDAEMONS="$IOS/jobs26" WORK="$IOS/image-tree" python3 darwin/tools/mkimage26.py --prune \
		--leave-out arch/arm64/boot/dts/alioth/ram-image.txt "$IOS/system27.apfs.new" > "$IOS/system-image.log" 2>&1 ||
		{ tail -25 "$IOS/system-image.log"; die "the system image was not made (all of it: $IOS/system-image.log)"; }
	rm -rf "$IOS/image-tree"
	mv "$IOS/system27.apfs.new" "$IOS/system27.apfs"
	note "$IOS/system27.apfs"
}

kernel_file() { if [ -n "${BUILD:-}" ]; then (source kernel/env.sh && echo "$XNU_SRC/BUILD/obj/mach.development.bcm2837"); else echo "$PREBUILT/mach.development.bcm2837"; fi; }
loader_file() { if [ -n "${BUILD:-}" ]; then echo "$TOP/arch/arm64/boot/loader.efi"; else echo "$PREBUILT/loader.efi"; fi; }
out_folder() {
	[ -z "${OUT:-}" ] || return 0
	OUT=$(dirname "$TOP")/ios27-alioth
	if wsl; then
		local home
		home=$(cd /mnt/c && cmd.exe /c 'echo %USERPROFILE%' 2> /dev/null | tr -d '\r') || home=
		[ -z "$home" ] || OUT=$(wslpath -u "$home")/ios27-alioth
	fi
}
step_package() (
	verify_programs
	out_folder
	say "the folder that starts iOS: $OUT"
	[ -s "$IOS/root26-darwin.apfs" ] || die "the images first: scripts/alioth.sh images"
	# Never dismantle a working folder before the replacement has been built.
	umask 077
	OUT=${OUT%/}
	[ -n "$OUT" ] && [ ! -L "$OUT" ] || die "OUT must be a dedicated directory"
	local stage parent tools=()
	parent=$(dirname "$OUT")
	mkdir -p "$parent"
	stage=$(mktemp -d "$parent/.alioth-package.XXXXXXXX")
	trap 'if [ -e "$stage/previous" ]; then echo "Previous package preserved in $stage/previous" >&2; else rm -rf -- "$stage"; fi' EXIT
	if [ -e "$OUT" ]; then
		[ -f "$OUT/start.ps1" ] && [ -d "$OUT/boot" ] || die "$OUT is something else: choose another OUT"
		python3 -IB - "$OUT" <<'PY'
from pathlib import Path
import sys
root = Path(sys.argv[1])
allowed = set("start.ps1 start.bat settings.txt SHA256SUMS boot bin boot/loader.img boot/run.payload boot/system.apfs bin/adb.exe bin/fastboot.exe bin/AdbWinApi.dll bin/AdbWinUsbApi.dll".split())
for p in root.rglob("*"):
    if p.is_symlink() or p.relative_to(root).as_posix() not in allowed or p.is_dir() != (p.parent == root and p.name in {"boot", "bin"}):
        sys.exit("Unknown files in the output directory. Keep it and choose another OUT.")
PY
	fi
	[ ! -f "$TOOLS/platform-tools/fastboot.exe" ] || tools=(--platform-tools "$TOOLS/platform-tools")
	python3 scripts/ram-package.py "$stage/new" --board alioth --defconfig alioth --kernel "$(kernel_file)" --loader "$(loader_file)" \
		--ios "$IOS" --system "${SYSTEM_IMAGE:-$IOS/system27.apfs}" "${tools[@]}"
	[ ! -f "$OUT/settings.txt" ] || cp "$OUT/settings.txt" "$stage/new/settings.txt"
	[ ! -e "$OUT" ] || mv -T -- "$OUT" "$stage/previous"
	if ! mv -T -- "$stage/new" "$OUT"; then
		[ ! -d "$stage/previous" ] || mv -T -- "$stage/previous" "$OUT"
		die "could not replace $OUT"
	fi
	rm -rf -- "$stage/previous"
)

step_start() {
	out_folder
	if wsl; then
		[ -f "$OUT/start.ps1" ] || die "nothing to start yet: scripts/alioth.sh all"
		local serial=()
		[ -z "${SERIAL:-}" ] || serial=(-Serial "$SERIAL")
		(cd "$(dirname "$OUT")" && powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(wslpath -w "$OUT/start.ps1")" "${serial[@]}")
		return
	fi
	[ -s "$IOS/root26-darwin.apfs" ] || die "nothing to start yet: scripts/alioth.sh all"
	verify_programs
	[ -s "${SYSTEM_IMAGE:-$IOS/system27.apfs}" ] || die "the system image is missing"
	local existing model
	existing=$("$FASTBOOT" devices) || die "fastboot could not list the phones"
	[ -z "$existing" ] || die "start in Android with no other phone in fastboot"
	select_android
	model=$("$ADB" -s "$SERIAL" shell getprop ro.product.device | tr -d '\r')
	case "$model" in alioth|aliothin) ;; *) die "the selected phone is not alioth" ;; esac
	[ "$("$ADB" -s "$SERIAL" shell getprop sys.boot_completed | tr -d '\r')" = 1 ] || die "wait for Android to finish starting"
	export BENCH_KIT_SERIAL=$SERIAL BENCH_KIT_ADB=$ADB BENCH_KIT_FASTBOOT=$FASTBOOT
	umask 077
	# ./bench is the way on Linux: the loader by `fastboot boot`, the system image into RAM, the kernel
	python3 arch/arm64/boot/mkidentity.py --blob "$FIRMWARE/identity.bin" "$IOS/DeviceTree.bin" > /dev/null
	[ -n "${BUILD:-}" ] || install -m644 "$PREBUILT/loader.efi" arch/arm64/boot/loader.efi
	export BENCH_BOARD=alioth BENCH_DEFCONFIG=alioth BENCH_SECS=0 BENCH_FOLLOW='' BENCH_KERNEL
	BENCH_KERNEL=$(kernel_file)
	./bench enter
	./bench ramdisk "${SYSTEM_IMAGE:-$IOS/system27.apfs}"
	./bench run
}

use_tools
case "${1:-}" in
	all) if [ -z "${BUILD:-}" ] && [ ! -s "$PREBUILT/SHA256SUMS" ]; then
			(source "$TOP/scripts/alioth.prebuilt"; [ -n "${PREBUILT_URL:-}" ] && [[ ${PREBUILT_SHA:-} =~ ^[0-9a-f]{64}$ ]]) ||
				die "no ready-made programs for this checkout. Use the matching kit, set PREBUILT or follow Documentation/building.md"
		fi
		for step in check tools ipsw unpack firmware uefi programs images package; do "step_$step"; done
		say "done. Start iOS: $(wsl && echo "double-click start.bat in $OUT, or ")scripts/alioth.sh start" ;;
	check | tools | ipsw | unpack | firmware | uefi | programs | images | package | start)
		for step in "$@"; do declare -F "step_$step" > /dev/null || die "no step \"$step\""; done
		for step in "$@"; do "step_$step"; done ;;
	*) sed -n '2,39p' "$0" | sed 's/^# \{0,1\}//'; [ -z "${1:-}" ] || exit 2 ;;
esac
