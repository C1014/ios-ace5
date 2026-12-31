#!/bin/bash
# tools/giuliac/write-recovery.sh IMAGE: out/ios-recovery.img into the recovery partition of the slot in use, with the phone in Android and root for
# the shell. iOS then starts by "restart to recovery"; a normal start stays Android's.
#
# WRITES recovery_a or recovery_b, and nothing else. Before: the phone, the slot and the partition's size are checked, and what is in the partition
# now is copied to out/phone-backup/recovery-HASH.img and compared. After: read back and compared. Android's own recovery is gone until such a copy
# is written back, with this same script. Try IMAGE from RAM first: fastboot boot IMAGE.
set -euo pipefail
die() { echo "write-recovery.sh: $*" >&2; exit 1; }
IMG=$(realpath "${1:?usage: write-recovery.sh IMAGE}"); P=$(cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")/../../.." && pwd); B=$P/out/phone-backup; mkdir -p "$B"
root() { adb shell "su -c '$1'" < /dev/null | tr -d '\r'; }
[ "$(adb get-state 2> /dev/null | tr -d '\r')" = device ] || die "no phone in Android on adb"
[ "$(root 'getprop ro.product.device')" = OP5D2BL1 ] || die "this is not a OnePlus Ace 5 (OP5D2BL1)"
[ "$(root 'getprop sys.boot_completed')" = 1 ] || die "Android has not finished starting"
[ "$(root 'id -u')" = 0 ] || die "no root for the shell"
slot=$(root 'getprop ro.boot.slot_suffix'); case $slot in _a|_b) ;; *) die "Android does not say its slot ('$slot')" ;; esac
D=/dev/block/by-name/recovery$slot; size=$(root "blockdev --getsize64 $D")
[ "$size" = "$(stat -c %s "$IMG")" ] || die "the image has $(stat -c %s "$IMG") bytes, recovery$slot $size"
[ "$(head -c 8 "$IMG")" = 'ANDROID!' ] || die "$IMG is not a boot image"
new=$(sha256sum < "$IMG" | cut -c1-64); old=$(root "sha256sum $D" | cut -c1-64)
[ "$new" != "$old" ] || { echo "recovery$slot holds this image already"; exit 0; }
keep=$B/recovery-${old:0:12}.img
if [ ! -s "$keep" ] || [ "$(sha256sum < "$keep" | cut -c1-64)" != "$old" ]; then
	root "cat $D | base64" | base64 -di > "$keep"
	[ "$(sha256sum < "$keep" | cut -c1-64)" = "$old" ] || die "the copy of what is there now is not whole: nothing written"
fi
echo "recovery$slot as it is now: $keep"
F=/data/local/tmp/new-recovery.img
adb push "$IMG" $F > /dev/null
[ "$(root "sha256sum $F" | cut -c1-64)" = "$new" ] || die "the image did not arrive whole: nothing written"
root "dd if=$F of=$D bs=1048576 conv=fsync && sync && echo 3 > /proc/sys/vm/drop_caches" > /dev/null 2>&1 || true
now=$(root "sha256sum $D" | cut -c1-64); root "rm $F"
[ "$now" = "$new" ] || die "DIFFERENT AFTER WRITING: write $keep back with this script before you restart"
echo "written to recovery$slot and read back: the same. Start iOS: adb reboot recovery"
