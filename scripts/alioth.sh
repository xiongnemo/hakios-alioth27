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
ask() { REPLY=; [ -z "${YES:-}" ] && [ -t 0 ] || return 0; read -r -p "$1" REPLY || REPLY=; }
sha() { sha256sum "$1" | cut -d' ' -f1; }
# FILE URL SHA256: there and right, or fetched (continued where it stopped) and checked
fetch() {
	local file=$1 url=$2 want=$3
	[ ! -f "$file" ] || [ "$(sha "$file")" != "$want" ] || return 0
	mkdir -p "$(dirname "$file")"
	note "$(basename "$file")"
	local how=(--progress-bar)
	[ -t 2 ] || how=(-sS)
	curl -fL --retry 5 --retry-delay 3 -C - -o "$file.part" "${how[@]}" "$url" || die "not fetched: $url (run this again: it goes on where it stopped)"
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
seven() { command -v "$1" > /dev/null && [ "$("$1" 2>&1 | grep -o '7-Zip[^0-9]*[0-9]*' | head -1 | grep -o '[0-9]*$')" -ge 23 ] 2> /dev/null; }
use_tools() {
	export PATH=$TOOLS/bin:$PATH
	if [ -z "${ADB:-}" ]; then
		if wsl && [ -f "$TOOLS/platform-tools/adb.exe" ]; then ADB=$TOOLS/platform-tools/adb.exe; else ADB=adb; fi
	fi
	export ADB
}

step_check() {
	say "this computer"
	[ -n "$ARCH" ] || die "a Linux on x86_64 or aarch64 is needed (on Windows: WSL). This is $(uname -s) $(uname -m)"
	case "$TOP$IOS" in *[[:space:]]*) die "a path with a space in it: move it ($TOP, $IOS)" ;; esac
	local lacks=() c
	for c in python3:python3 cc:build-essential make:build-essential curl:curl unzip:unzip xz:xz-utils git:git file:file; do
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
		if [ -z "${YES:-}" ]; then
			ask "   install them with apt? [Y/n] "
			case "$REPLY" in [nN]*) die "install them, then run this again" ;; esac
		fi
		local sudo=
		[ "$(id -u)" = 0 ] || sudo=sudo
		$sudo apt-get update -qq
		$sudo apt-get install -y -qq "${lacks[@]}" > /dev/null
	fi
	mkdir -p "$IOS"
	# iOS's file names differ in case only, which a Windows drive cannot keep apart
	rm -f "$IOS/.case" "$IOS/.CASE"
	: > "$IOS/.case"
	if [ -e "$IOS/.CASE" ]; then
		rm -f "$IOS/.case"
		die "$IOS is where file names differing in case only are one (a Windows drive?): set IOS= to a Linux directory"
	fi
	rm -f "$IOS/.case"
	if [ ! -f "$IOS/.stripped" ] && [ -z "${IOS_FROM:-}" ]; then
		local free
		free=$(($(df -Pk "$IOS" | awk 'NR == 2 { print $4 }') >> 20))
		note "$free GB free at $IOS"
		[ "$free" -ge 60 ] || die "60 GB are wanted there (IOS=DIR for another place)"
	fi
	note "ok"
}

step_tools() {
	say "the tools, by their makers"
	mkdir -p "$TOOLS/bin"
	local d=$TOOLS/downloads
	if [ "$ARCH" = x86_64 ]; then
		fetch "$d/ipsw.tar.gz" https://github.com/blacktop/ipsw/releases/download/v3.1.739/ipsw_3.1.739_linux_x86_64.tar.gz 8124bdba7902e7627bae1bb2e1117c9cfcdc31de0f65ec55e341565ac6029a01
		fetch "$d/ldid" https://github.com/ProcursusTeam/ldid/releases/download/v2.1.5-procursus8/ldid_linux_x86_64 d7d8c8b06ec913b2778e3e2e0306b5383e83fafe994a3f8acf25f4a525e2a9e9
		seven 7z || fetch "$d/7z.tar.xz" https://github.com/ip7z/7zip/releases/download/25.01/7z2501-linux-x64.tar.xz 4ca3b7c6f2f67866b92622818b58233dc70367be2f36b498eb0bdeaaa44b53f4
	else
		fetch "$d/ipsw.tar.gz" https://github.com/blacktop/ipsw/releases/download/v3.1.739/ipsw_3.1.739_linux_arm64.tar.gz 1df59830692c44d7fc956eeba7e94234791f663fd74c0b16780c82808e6b1c62
		fetch "$d/ldid" https://github.com/ProcursusTeam/ldid/releases/download/v2.1.5-procursus8/ldid_linux_aarch64 8878c8fb918b4047df94e703346913ba92d5901054095e3d5b7dfa192f9a624e
		seven 7z || fetch "$d/7z.tar.xz" https://github.com/ip7z/7zip/releases/download/25.01/7z2501-linux-arm64.tar.xz 39c5140f02ce4436599303c59a149f654cb1bbc47cdc105a942120d747ae040d
	fi
	[ -x "$TOOLS/bin/ipsw" ] || tar -xzf "$d/ipsw.tar.gz" -C "$TOOLS/bin" ipsw
	[ -x "$TOOLS/bin/ldid" ] || install -m755 "$d/ldid" "$TOOLS/bin/ldid"
	if [ -f "$d/7z.tar.xz" ] && [ ! -x "$TOOLS/bin/7z" ]; then
		tar -xJf "$d/7z.tar.xz" -C "$TOOLS/bin" 7zz
		ln -sf 7zz "$TOOLS/bin/7z"
	fi
	# Google's own, whose newest file has no fixed sum: Windows' adb and fastboot in WSL, which has no USB of its own
	if wsl && [ ! -f "$TOOLS/platform-tools/fastboot.exe" ]; then
		note "platform-tools for Windows"
		curl -fsSL --retry 5 -o "$d/platform-tools.zip" https://dl.google.com/android/repository/platform-tools-latest-windows.zip
		unzip -q -o "$d/platform-tools.zip" -d "$TOOLS"
		chmod +x "$TOOLS"/platform-tools/*.exe
	elif ! wsl && ! { command -v adb && command -v fastboot; } > /dev/null; then
		[ "$ARCH" = x86_64 ] || die "adb and fastboot: apt install adb fastboot"
		note "platform-tools for Linux"
		curl -fsSL --retry 5 -o "$d/platform-tools.zip" https://dl.google.com/android/repository/platform-tools-latest-linux.zip
		unzip -q -o "$d/platform-tools.zip" -d "$TOOLS"
		ln -sf ../platform-tools/adb ../platform-tools/fastboot "$TOOLS/bin/"
	fi
	use_tools
	ipsw version > /dev/null 2>&1 || die "ipsw does not run here"
	seven 7z || die "no 7-Zip of version 23 or newer"
	note "ok"
}

step_ipsw() {
	[ -z "${IOS_FROM:-}" ] && [ ! -f "$IOS/.stripped" ] || return 0
	say "iOS 27.2 for the iPhone 11, from Apple's servers: 11 GB"
	if [ -n "${IPSW:-}" ]; then
		[ -f "$IPSW" ] || die "no $IPSW"
		note "checking $IPSW"
		[ "$(sha "$IPSW")" = "$IPSW_SHA" ] || die "$IPSW is not $IPSW_NAME as Apple gives it (its SHA-256 differs)"
	else
		fetch "$IOS/$IPSW_NAME" "$IPSW_URL" "$IPSW_SHA"
	fi
	note "ok"
}

pacstrip() {
	local tool=$TOP/arch/arm64/tools/pacstrip
	[ -x "$tool" ] && [ ! "$tool.c" -nt "$tool" ] || cc -O2 -o "$tool" "$tool.c" -lcrypto
}

step_unpack() {
	if [ -f "$IOS/.stripped" ]; then return 0; fi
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
	[ ! -f "$IOS/$IPSW_NAME" ] || note "the IPSW is not needed any more: $IOS/$IPSW_NAME (11 GB) may be deleted"
}

phone_firmware() { [ -s "$FIRMWARE/fw/a650_sqe.fw" ] && [ -s "$FIRMWARE/fw/adsp.mdt" ]; }
step_firmware() {
	if phone_firmware && [ -z "${AGAIN:-}" ]; then
		note "the phone's firmware is there already ($FIRMWARE; AGAIN=1 reads it again)"
	else
		say "the phone's firmware, from its Android (USB debugging on; allow root for the shell when the phone asks)"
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
	(cd "$PREBUILT" && sha256sum --quiet -c SHA256SUMS) || die "$PREBUILT is damaged: unpack the kit again"
	note "ready made: $(head -1 "$PREBUILT/BUILD")"
}

step_images() {
	[ -f "$IOS/.stripped" ] || die "Apple's files first: scripts/alioth.sh unpack"
	phone_firmware || die "the phone's firmware first: scripts/alioth.sh firmware"
	pacstrip
	local slpi=()
	[ ! -s "$FIRMWARE/slpi/slpi.mdt" ] || slpi=(SLPI_FW_DIR="$FIRMWARE/slpi" SLPI_REGISTRY=1)
	local common=(BOARD=alioth HAKIOS_BOARD=alioth BUILD=$BUILD_ID OBJ="$IOS/obj" JB=0)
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
step_package() {
	out_folder
	say "the folder that starts iOS: $OUT"
	[ -s "$IOS/root26-darwin.apfs" ] || die "the images first: scripts/alioth.sh images"
	# one made before is replaced whole; your settings.txt stays
	local kept=
	if [ -e "$OUT" ]; then
		[ -f "$OUT/start.ps1" ] && [ -d "$OUT/boot" ] || die "$OUT is something else: OUT=DIR for another place"
		if [ -f "$OUT/settings.txt" ]; then kept=$(mktemp); cp "$OUT/settings.txt" "$kept"; fi
		rm -rf "$OUT/boot" "$OUT/bin"
		rm -f "$OUT/start.ps1" "$OUT/start.bat" "$OUT/settings.txt" "$OUT/SHA256SUMS"
		rmdir "$OUT" 2> /dev/null || die "$OUT has files of yours in it: move them, or OUT=DIR"
	fi
	local tools=()
	[ ! -f "$TOOLS/platform-tools/fastboot.exe" ] || tools=(--platform-tools "$TOOLS/platform-tools")
	python3 scripts/ram-package.py "$OUT" --board alioth --defconfig alioth --kernel "$(kernel_file)" --loader "$(loader_file)" \
		--ios "$IOS" --system "${SYSTEM_IMAGE:-$IOS/system27.apfs}" "${tools[@]}"
	[ -z "$kept" ] || { cp "$kept" "$OUT/settings.txt"; rm -f "$kept"; }
}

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
	all) for step in check tools ipsw unpack firmware uefi programs images package; do "step_$step"; done
		say "done. Start iOS: $(wsl && echo "double-click start.bat in $OUT, or ")scripts/alioth.sh start" ;;
	check | tools | ipsw | unpack | firmware | uefi | programs | images | package | start)
		for step in "$@"; do declare -F "step_$step" > /dev/null || die "no step \"$step\""; done
		for step in "$@"; do "step_$step"; done ;;
	*) sed -n '2,39p' "$0" | sed 's/^# \{0,1\}//'; [ -z "${1:-}" ] || exit 2 ;;
esac
