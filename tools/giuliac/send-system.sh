#!/bin/bash
# send-system.sh [IMAGE]: the iOS system image into the phone's RAM (the loader must be up: start-loader.sh). In pieces,
# as one download is under 4 GB. Nothing is written to the phone's storage.
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
IMG=$(realpath "${1:-$P/ios27/system27-ram.apfs}"); SIZE=$(stat -c %s "$IMG"); PIECE=$((2 << 30))
[ "$(timeout 5 fastboot getvar product 2>&1 | sed -n 's/^product: *//p')" = xnuloader ] || { echo "the loader is not up"; exit 1; }
T=$(mktemp -d "$P/ios27/pieces.XXXX"); trap 'rm -rf "$T"' EXIT
t0=$(date +%s); at=0; word=ramdisk
while [ $at -lt "$SIZE" ]; do
	dd if="$IMG" of="$T/piece" bs=4M iflag=skip_bytes,count_bytes skip=$at count=$PIECE status=none
	timeout 10 fastboot oem $word 2>&1 | grep -q OKAY || { echo "oem $word refused"; exit 1; }
	timeout 900 fastboot stage "$T/piece" 2>&1 | grep -q OKAY || { echo "upload failed at $at"; exit 1; }
	at=$((at + $(stat -c %s "$T/piece"))); word="ramdisk append"; echo "$((at >> 20)) of $((SIZE >> 20)) MB, $(($(date +%s) - t0)) s"
done
printf '%s\t%s\t%s\n' "$P/ios-ace5" "$IMG" "$SIZE" > "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ramdisk"
echo "system image in RAM"
