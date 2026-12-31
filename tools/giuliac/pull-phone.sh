#!/bin/bash
# tools/giuliac/pull-phone.sh OUT: copy off YOUR OnePlus Ace 5 (in Android, USB debugging on, root granted to "Shell") what the build needs and
# cannot ship: the firmware of the audio DSP, Wi-Fi, Bluetooth and GPU, the sensor hub's files, the sound's calibration, the cameras' register
# lists, and the two device tree partitions a recovery image needs. Then: tools/giuliac/place-files.sh OUT.
#
# READ ONLY: every command on the phone is a tar or a cat of what is there, and each file is compared by its SHA-256 afterwards.
# The modem's own partitions (modemst1, modemst2, fsg, fsc, oplusstanvbk, oplusdycnvbk: IMEI and radio calibration) are NOT read, and no copy of
# them is needed: iOS's modem service reads them on the phone. Nothing in this port writes them; do not either.
# What is in OUT is OnePlus's, Qualcomm's and your phone's own: keep it on your computer, never publish it.
set -euo pipefail
die() { echo "pull-phone.sh: $*" >&2; exit 1; }
OUT=${1:-}; [ -n "$OUT" ] || die "usage: pull-phone.sh OUT"
[ ! -e "$OUT" ] || die "$OUT exists: give a new folder"
command -v adb > /dev/null || die "no adb (Android platform-tools)"
ask() { adb shell "$1" < /dev/null | tr -d '\r'; }
[ "$(adb get-state 2> /dev/null | tr -d '\r')" = device ] || die "no phone in Android on adb (USB debugging on, this computer allowed?)"
case "$(ask 'getprop ro.product.device')" in OP5D2BL1) ;; *) die "this is not a OnePlus Ace 5 (OP5D2BL1): $(ask 'getprop ro.product.device')" ;; esac
# (base64: what su prints beside the data would be in it otherwise)
root() { adb shell "su -c '$1'" < /dev/null; }
[ "$(root 'id -u' | tr -d '\r')" = 0 ] || die "no root for the shell (grant \"Shell\" in KernelSU / Magisk)"
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)

folder() {      # FOLDER NAMES...: those files of a folder of the phone's, at the same path under OUT
	local d=$1 list; shift
	list=$(root "cd $d 2>/dev/null && ls -d $* 2>/dev/null" | tr -d '\r' | tr '\n' ' ') || true
	[ -n "${list// /}" ] || die "nothing of $* in $d"
	mkdir -p "$OUT$d"
	root "cd $d && tar cf - $list | base64" | base64 -di | tar -xf - -C "$OUT$d" || die "could not copy $d"
	(cd "$OUT$d" && find . -type f ! -name .sums -exec sha256sum {} + | sort -k2 > .sums)
	root "cd $d && find $list -type f -exec sha256sum {} +" | tr -d '\r' | sed 's#  \./#  #; s#  #  ./#' | sort -k2 | cmp -s - "$OUT$d/.sums" || die "$d: a file did not come over whole"
	echo "  $d: $(wc -l < "$OUT$d/.sums") files"; rm "$OUT$d/.sums"
}
folder /vendor/firmware gmu_gen70900.bin gen70900_sqe.fw gen70900_zap.mbn vpu33_4v.mbn
folder /vendor/firmware_mnt/image 'adsp.mdt adsp.b* adsp_dtb.*'
folder /vendor/firmware_mnt/image/kiwi amss20.bin phy_ucode20.elf
folder /odm/etc/wifi/kiwi 'bdwlan.* regdb.bin'
folder /vendor/bt_firmware/image hmtbtfw20.tlv hmtnv20.bin
folder /odm/etc/acdbdata acdb_cal.acdb
folder /odm/lib64/camera 'com.qti.sensormodule.sunny_imx*.bin'
folder /odm/etc/sensor .
folder /vendor/etc/sensors .
folder /mnt/vendor/persist/sensors .
# (the kernel's own files say 4096 bytes, whatever is in them: tar cannot take them)
mkdir -p "$OUT/sys/devices/soc0"
for f in hw_platform platform_subtype platform_subtype_id platform_version revision soc_id; do
	root "cat /sys/devices/soc0/$f" | tr -d '\r' > "$OUT/sys/devices/soc0/$f"; [ -s "$OUT/sys/devices/soc0/$f" ] || die "no /sys/devices/soc0/$f"
done
echo "  /sys/devices/soc0: 6 files"

slot=$(ask 'getprop ro.boot.slot_suffix'); case $slot in _a|_b) ;; *) die "Android does not say which slot it runs from ('$slot')" ;; esac
mkdir -p "$OUT/partitions"; echo "$slot" > "$OUT/SLOT.txt"          # (the modem's firmware is read from this slot's partition)
part() {        # NAME FILE BYTES: the beginning of a partition
	root "head -c $3 /dev/block/by-name/$1 | base64" | base64 -di > "$OUT/partitions/$2"
	[ "$(root "head -c $3 /dev/block/by-name/$1 | sha256sum" | cut -c1-64)" = "$(sha256sum < "$OUT/partitions/$2" | cut -c1-64)" ] || die "$1 did not come over whole"
	echo "  $1: $(stat -c %s "$OUT/partitions/$2") bytes"
}
part "vendor_boot$slot" vendor_boot_b-32M.img 33554432
part "dtbo$slot" dtbo_b.img 100000000
ask 'getprop ro.build.display.id' > "$OUT/SOURCE.txt"
echo "pull-phone.sh: $OUT ($(du -sh "$OUT" | cut -f1)), $(cat "$OUT/SOURCE.txt"). Next: tools/giuliac/place-files.sh $OUT"
