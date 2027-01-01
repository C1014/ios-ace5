#!/bin/bash
# flash-from-pc.sh                    the image in this folder into the phone's Recovery (Android running, USB debugging on, root)
# flash-from-pc.sh --restore FILE     an older Recovery back: FILE on the phone, as flash.sh named it, or on this computer
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
T=/data/local/tmp/ios-ace5
die() { echo "STOPPED: $*" >&2; exit 1; }
[ "$(adb get-state 2> /dev/null | tr -d '\r')" = device ] || die "no phone on adb. Start Android (not iOS, not fastboot), connect it, USB debugging on"
mode=
if [ "${1:-}" = --restore ]; then
	[ -n "${2:-}" ] || die "--restore needs the file"
	mode=restore
elif [ $# != 0 ]; then die "not known: $1"
else
	sha256sum -c recovery.sha256 > /dev/null || die "recovery.img is not whole"
fi
trap 'adb shell "rm -rf $T" > /dev/null 2>&1 || true' EXIT
adb shell "rm -rf $T; mkdir -p $T"
adb push flash.sh $T/flash.sh > /dev/null
if [ -z "$mode" ]; then
	image=$T/recovery.img; sum=$(cut -c1-64 recovery.sha256)
	adb push recovery.img $image | tail -1
elif [ -f "$2" ]; then
	image=$T/recovery.img; sum=$(sha256sum "$2" | cut -c1-64)
	adb push "$2" $image | tail -1
else
	image=$2
	case "$image" in *[!A-Za-z0-9/._-]*) die "a path of letters, digits and / . _ - please" ;; esac
	sum=$(adb shell "su -c 'sha256sum $image'" | tr -d '\r' | cut -c1-64)
	# (its name says the checksum it was kept with)
	case "$image" in */recovery-"${sum:0:12}".img) ;; *) die "not there, or not as it was kept: $image" ;; esac
fi
said=$(adb shell "su -c 'sh $T/flash.sh $image $sum $(cat slot) $mode; echo rc=\$?'" | tr -d '\r')
echo "$said" | grep -v '^rc='
echo "$said" | grep -qx 'rc=0'
