#!/system/bin/sh
# flash.sh IMAGE SHA256 SLOT [restore]: IMAGE into the OnePlus Ace 5's recovery_a or recovery_b (SLOT: _a, _b), as root, only if all is as expected.
# The Recovery that is there is kept first, in BACKUPS. Nothing else is written. "restore": an older Recovery back (iOS need not be there).
BLOCK=${BLOCK:-/dev/block/by-name}; DSU=${DSU:-/metadata/gsi/dsu}; BACKUPS=${BACKUPS:-/data/media/0/ios-recovery-backup}
IMAGE=$1; NEW=$2; SLOT=$3; MODE=$4; PART=$BLOCK/recovery$SLOT; SIZE=104857600

say() { echo "- $*"; }
die() { echo "! STOPPED: $*"; exit 1; }
# (not "hash": that is a word of Android's own shell)
sum_of() { sha256sum "$1" 2> /dev/null | cut -c1-64; }
# (read from the storage, not from memory)
reread() { sync; echo 3 > "${DROP:-/proc/sys/vm/drop_caches}" 2> /dev/null; sum_of "$1"; }
put() { dd if="$1" of="$PART" bs=1048576 conv=fsync,notrunc 2> /dev/null; }

[ "$(id -u)" = 0 ] || die "this needs root"
[ "${#NEW}" = 64 ] || die "no checksum was given"
case $SLOT in _a|_b) ;; *) die "no slot was given" ;; esac
is=
for p in ro.product.device ro.product.vendor.device ro.product.odm.device; do [ "$(getprop $p)" != OP5D2BL1 ] || is=1; done
[ -n "$is" ] || die "this is not the OnePlus Ace 5 (OP5D2BL1) but: $(getprop ro.product.device)"
[ "$(getprop ro.boot.slot_suffix)" = "$SLOT" ] || die "Android runs from slot '$(getprop ro.boot.slot_suffix)'; this image is made for slot $SLOT. An Android update changes the slot: make a new image then, with patcher.sh"
[ -e "$PART" ] || die "there is no recovery$SLOT"
[ "$(blockdev --getsize64 "$PART")" = $SIZE ] || die "recovery$SLOT has another size than expected"
if [ "$MODE" != restore ]; then
	found=
	for f in "$DSU"/*/lp_metadata; do [ ! -e "$f" ] || found=1; done
	[ -n "$found" ] || die "iOS is not on this phone's storage (no DSU image): this zip only starts it, it does not bring it"
fi
[ "$(wc -c < "$IMAGE" | tr -d ' ')" = $SIZE ] || die "the image is not whole (size)"
[ "$(sum_of "$IMAGE")" = "$NEW" ] || die "the image is not whole (checksum)"
say "phone, slot, partition and image are as expected"

OLD=$(sum_of "$PART"); [ "${#OLD}" = 64 ] || die "recovery$SLOT cannot be read"
if [ "$OLD" = "$NEW" ]; then
	say "Recovery holds exactly this image already: nothing written"
	exit 0
fi

KEPT=$BACKUPS/recovery-$(echo "$OLD" | cut -c1-12).img
mkdir -p "$BACKUPS" || die "no folder for the backup: $BACKUPS"
if [ "$(sum_of "$KEPT")" != "$OLD" ]; then
	dd if="$PART" of="$KEPT" bs=1048576 conv=fsync 2> /dev/null
	[ "$(reread "$KEPT")" = "$OLD" ] || { rm -f "$KEPT"; die "the backup did not come out the same (storage full?): nothing written"; }
fi
say "the Recovery until now is kept: $KEPT"

say "writing recovery$SLOT: leave the phone alone for a moment"
put "$IMAGE"
if [ "$(reread "$PART")" = "$NEW" ]; then
	say "written, and read back the same"
	exit 0
fi
echo "! what was read back is different: putting the old Recovery back"
put "$KEPT"
[ "$(reread "$PART")" = "$OLD" ] && die "the old Recovery is back, the new one was not taken"
die "Recovery is damaged. Android itself is not touched and still starts; the old Recovery is in $KEPT"
