#!/bin/bash
# The firmware the K40's drivers load, copied from the phone's own Android into the places darwin/userland/root26-darwin.sh
# reads: the GPU's, the audio and sensor DSPs', the amplifiers' tuning, Wi-Fi's, Bluetooth's, the vibration motor's, the
# video unit's.
#
#   darwin/tools/pull-alioth-firmware.sh [DIRECTORY]      (default firmware/alioth; ADB=FILE, SERIAL=... for one phone of several)
#
#   DIRECTORY/fw/       what goes into the small image as /hakios/fw
#   DIRECTORY/wifi-mac  the Wi-Fi radio's address, one line
#   DIRECTORY/slpi/     the sensor DSP's image and what its sensors are set up with: SLPI_FW_DIR=DIRECTORY/slpi SLPI_REGISTRY=1
#
# Nothing on the phone is written. It must be in Android with USB debugging on and give root to the shell (Magisk or the
# like): the DSPs' images and the calibration in /mnt/vendor/persist are root's. What comes out is this phone's own -- the
# vendor's files, its calibration, its Bluetooth address -- and stays on this computer: git ignores firmware/alioth/.
#
# After the 16.5 port's script for the same phone (hakios-alioth, devices/redmi-k40/kit/pull-firmware.sh), which had help
# from @quanliew28 and @kobe-koto.
set -euo pipefail
umask 077
HERE=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-$HERE/firmware/alioth}
ADB=${ADB:-adb}
command -v "$ADB" > /dev/null 2>&1 || { echo "pull-alioth-firmware: no adb ($ADB)" >&2; exit 1; }
A=("$ADB")
[ -z "${SERIAL:-}" ] || A+=(-s "$SERIAL")
fail() { echo "pull-alioth-firmware: $1" >&2; exit 1; }
# a command for the phone's shell as root: on su's standard input, so that quotes and wildcards are the phone's; without the
# carriage returns Windows' adb adds
run() { printf '%s\n' "$1" | "${A[@]}" shell su 2> /dev/null | tr -d '\r'; }
# the files a command on the phone lists (a path a line), into a directory, each by its own name
grab() {
	local into=$1 list tmp
	list=$(run "$2" | grep '^/' | sort -u || true)
	[ -n "$list" ] || return 1
	tmp=$(mktemp -d)
	# (exec-out is binary-safe, and carries the phone's stderr with its stdout: tar's own messages must not get into it)
	"${A[@]}" exec-out "su -c 'tar -cf - $(echo $list) 2>/dev/null'" | tar -C "$tmp" -xf - 2> /dev/null || true
	mkdir -p "$into"
	find "$tmp" -type f -exec cp -f {} "$into/" \;
	chmod -R u+rwX "$into"
	rm -rf "$tmp"
	echo "  $(echo "$list" | wc -l) files -> $into"
}
# a directory of the phone, whole
tree() {
	mkdir -p "$2"
	"${A[@]}" exec-out "su -c 'tar -C $1 -cf - . 2>/dev/null'" 2> /dev/null | tar -C "$2" -xf - 2> /dev/null || true
	chmod -R u+rwX "$2"
}

[ "$("${A[@]}" get-state 2> /dev/null | tr -d '\r' || true)" = device ] || fail "no phone in Android over adb"
model=$("${A[@]}" shell getprop ro.product.device | tr -d '\r')
case "$model" in
	alioth|aliothin) ;;
	*) fail "this is \"$model\", not alioth (Redmi K40 / POCO F3 / Mi 11X)" ;;
esac
run id | grep -q 'uid=0' || fail "su gave no root shell (allow it on the phone, then run this again)"

# into a new directory, put in place when it is whole: a run cut short leaves the last one as it was
NEW=$(mktemp -d "${TMPDIR:-/tmp}/alioth-fw.XXXXXX")
trap 'rm -rf "$NEW"' EXIT
FW=$NEW/fw SLPI=$NEW/slpi

echo "the GPU"
grab "$FW" "find /vendor/firmware -maxdepth 1 -name 'a650_gmu.bin' -o -maxdepth 1 -name 'a650_sqe.fw' -o -maxdepth 1 -name 'a650_zap.*'" ||
	fail "no a650_* in /vendor/firmware"
echo "the audio DSP and the speakers' amplifiers"
grab "$FW" "find /vendor/firmware_mnt/image -maxdepth 1 -name 'adsp.*'" || fail "no adsp.* in /vendor/firmware_mnt/image"
grab "$FW/cs35l41" "find /vendor/firmware -maxdepth 1 -name 'cs35l41-dsp1-spk-prot-revb2.*' -o -maxdepth 1 \
	-name 'cs35l41-dsp1-spk-prot-RCV-revb2.bin'; find /mnt/vendor/persist -name 'cs35l41_cal*.bin'" ||
	echo "  none: the speakers stay without their tuning" >&2
echo "the vibration motor"
grab "$FW" "ls /vendor/firmware/aw8697_haptic.bin" || echo "  none: no vibration" >&2
echo "the video unit"
grab "$FW" "find /vendor/firmware_mnt/image -maxdepth 1 -name 'venus.*'" || echo "  none: venus_step=1 is as far as it goes" >&2
echo "Wi-Fi"
grab "$FW/qca6390" "for d in /vendor/firmware_mnt/image/qca6390 /vendor/firmware/qca6390; do for f in amss20.bin m3.bin regdb.bin \
	bd_k11a.elf; do [ -f \$d/\$f ] && echo \$d/\$f; done; done" || echo "  no qca6390/: no Wi-Fi" >&2
echo "Bluetooth"
if grab "$FW/qca6390-bt" "find /vendor/bt_firmware /bt_firmware /vendor/firmware -name htbtfw20.tlv -o -name htnv20.bin"; then
	# The stock settings have a placeholder for the address, the same on every K40; Android gives the controller this phone's.
	address=$("${A[@]}" shell settings get secure bluetooth_address | tr -d '\r')
	[[ "$address" == *:* ]] || address=$("${A[@]}" shell getprop ro.boot.btmacaddr | tr -d '\r')
	[[ "$address" == *:* ]] || address=$("${A[@]}" shell getprop persist.vendor.service.bdroid.bdaddr | tr -d '\r')
	python3 -I - "$FW/qca6390-bt/htnv20.bin" "$address" "$(run 'cat /mnt/vendor/persist/wlan_mac.bin 2>/dev/null' | head -n 4)" <<'EOF' ||
import os, re, struct, sys
path, address, wlan = sys.argv[1:]


def usable(raw):                # (some phones' Android says one that begins with ff: a group address, which a radio cannot have)
    return len(raw) == 6 and not raw[0] & 1 and any(raw)


raw = bytes.fromhex(address.replace(':', '')) if re.fullmatch(r'([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}', address) else b''
if not usable(raw):
    found = re.search(r'([0-9A-Fa-f]{2}(?::?[0-9A-Fa-f]{2}){5})', wlan)
    raw = ((int(found.group(1).replace(':', ''), 16) + 1) & (1 << 48) - 1).to_bytes(6, 'big') if found else b''
    if usable(raw):
        print("  Android's address is of no use: the factory's Wi-Fi address + 1")
    else:
        raw = bytes([os.urandom(1)[0] & 0xfc | 2]) + os.urandom(5)
        print("  Android's address is of no use: a random one of this computer's own")
data = bytearray(open(path, 'rb').read())
if data[0] != 2 or int.from_bytes(data[1:4], 'little') != len(data) - 4:
    sys.exit(1)
at = 4
while at + 12 <= len(data):     # records: tag, length, eight bytes more, the data
    tag, length = struct.unpack_from('<HH', data, at)
    if tag == 2 and length >= 6:
        data[at + 12:at + 18] = raw[::-1]
        open(path, 'wb').write(data)
        sys.exit(0)
    at += 12 + length
sys.exit(1)
EOF
		fail "htnv20.bin is not the settings file this knows"
else
	echo "  no htbtfw20.tlv, htnv20.bin: no Bluetooth" >&2
fi
echo "the sensor DSP"
if grab "$SLPI" "find /vendor/firmware_mnt/image -maxdepth 1 -name 'slpi.*'"; then
	tree /vendor/etc/sensors "$SLPI/sensors/vendor/etc/sensors"
	tree /mnt/vendor/persist/sensors "$SLPI/sensors/mnt/vendor/persist/sensors"
	mkdir -p "$SLPI/sensors/sys/devices/soc0"
	run 'for f in /sys/devices/soc0/*; do [ -f "$f" ] && echo "${f##*/} = $(cat "$f" 2>/dev/null)"; done' |
		while IFS= read -r line; do
			name=${line%% = *}
			case "$name" in */*|""|.*) continue ;; esac
			printf '%s\n' "${line#* = }" > "$SLPI/sensors/sys/devices/soc0/$name"
		done
else
	echo "  no slpi.*: no accelerometer, gyroscope or light sensor" >&2
fi

# the radio's own address, which ./bench gives to a run with wifi=1: Android's, which the router may know already
wifi=$(run 'cat /sys/class/net/wlan0/address 2>/dev/null' | head -n 1)
# the network iOS joins by itself is no file of the phone's: kept from the last time
[ ! -f "$OUT/fw/network" ] || cp -p "$OUT/fw/network" "$FW/network"
mkdir -p "$OUT"
for part in fw slpi; do
	[ -d "$NEW/$part" ] || continue
	rm -rf "${OUT:?}/$part"
	cp -r "$NEW/$part" "$OUT/$part"
done
if [[ "$wifi" =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}$ ]]; then
	printf '%s\n' "$wifi" > "$OUT/wifi-mac"
elif [ ! -s "$OUT/wifi-mac" ]; then
	echo "  no Wi-Fi address (Wi-Fi off in Android?): turn it on and run this again, or write it into $OUT/wifi-mac" >&2
fi
echo "$OUT: $(find "$OUT/fw" "$OUT/slpi" -type f 2> /dev/null | wc -l) files. They are this phone's: do not pass them on."
