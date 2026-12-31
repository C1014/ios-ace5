#!/bin/bash
# make-recovery.sh: out/ios-recovery.img, an image for the Ace 5's recovery partition that starts iOS with no computer:
#   byte 0   what start-loader.sh boots from RAM (UEFI + loader), here with an "autoboot" entry: it reads the rest itself
#   17 MB    the start-up disk, the kernel, the small image and the boot arguments (mkrecovery.py's bundle, each part checked by the loader)
# It only makes the file. Writing it replaces Clover's recovery; a normal start stays Clover's. Volume Down held: the loader waits for the PC.
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); R=$P/ios-ace5; OUT=$P/out/ios-recovery.img; A=${AVB:-$P/external/avb}
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
K=$P/xnu-12377-hakios/BUILD/obj/mach.development.bcm2837
IOS=$P/ios27 LOADER_CFLAGS="-DPAYLOAD_BASE=0xE2000000ULL -DLOADER_NO_LOG_PARTITION ${LOADER_TEXT--DLOADER_QUIET} -DAUTOBOOT_OFFSET=(17u<<20)" LOADER_BASE=0xE8000000 bash "$R/arch/arm64/boot/build.sh" > "$W/log" 2>&1 || { cat "$W/log"; exit 1; }
python3 "$R/arch/arm64/boot/mkpayload.py" -o "$W/loader.bin" loader.efi="$R/arch/arm64/boot/loader.efi" --autoboot recovery_b,recovery_a --usb
FD_BASE=0xA7100000 PAYLOAD_BASE=0xE2000000 python3 "$R/tools/ios-hyper/mkbase.py" --mu "$P/Mu-Silicium" --fd "$P/out/SILICIUM_UEFI.fd" \
	--dtb "$P/Mu-Silicium/Resources/DTBs/giulia.dtb" --payload "$W/loader.bin" -o "$W/base.img" > /dev/null
python3 "$R/tools/ios-hyper/mkgiuliac.py" "$W/base.img" -o "$W/v4.img" > /dev/null
# Header version 2, with the phone's own device trees in it: for a recovery with a kernel this bootloader loads neither vendor_boot nor init_boot,
# and of versions 3 and 4 it wants them (it goes back to fastboot without a word)
python3 "$R/tools/giuliac/mkv2.py" "$W/v4.img" "$P/out/phone-backup/vendor_boot_b-32M.img" "$P/out/phone-backup/dtbo_b.img" "$W/boot.img"
CMDLINE=${CMDLINE:-loader_return_after=0 gpu=1 touchscreen=1 buttons=1 launchd_unsecure_cache=1 cpus=7 systrace=0 metal=1 wifi=0 cpufreq=0 ddr=0 adsp=1 sound=0 cam=5 torch=3 haptic=5 sensors=0 backlight=2 battery=0 bootcpu=1 rtc=1 usb=0 ufs=2 root_apfs=ufs_darwin ufs_write=1 var_flash=ufs nw=1}
# the same made-up serial number and chip ID at every start, and as from the PC
CMDLINE="$CMDLINE $(python3 -I "$R/tools/identity.py" giuliac | grep -oE 'identity=[0-9a-f]{16}' | head -1)"
[ "$(cat "$P/out/slot.txt" 2> /dev/null)" != _a ] || CMDLINE="$CMDLINE modem_slot=0"       # (from pull-phone.sh: the slot Android runs from)
case "$CMDLINE" in *identity=*) ;; *) echo "no identity"; exit 1 ;; esac
# the boot arguments: the ones a start from the PC gives (run-payload.bin holds the last one's), but no time limit and no time of the PC's
python3 - "$R" "$W/boot.img" "$P/ios27/flashboot.apfs" "$K" "$P/ios27/root26-darwin.apfs" "$W/out.img" "$CMDLINE" <<'PY'
import struct, sys
sys.path.insert(0, sys.argv[1] + '/tools/ios-hyper')
from mkrecovery import fnv, pad, xnup, AUTOBOOT_OFFSET, PAYLOAD_MAX, ALIGN
AUTOBOOT_OFFSET = 17 << 20             # (the loader's, above; the boot image has 16.2 MB)
boot, resident, kernel, root = (open(p, 'rb').read() for p in sys.argv[2:6])
identity = open(sys.argv[1] + '/firmware/giuliac/identity.bin', 'rb').read()
line = sys.argv[7]
assert len(line) <= 440, 'the boot line is too long for the loader'
assert len(boot) <= AUTOBOOT_OFFSET and boot[:8] == b'ANDROID!'
run = xnup([('kernel', kernel), ('ramdisk', root), ('identity', identity)], line)
assert len(run) <= PAYLOAD_MAX
pay = ALIGN + len(pad(resident))
head = struct.pack('<8sIIQQQQQQ64s', b'IOSHBOOT', 1, 136, ALIGN, len(resident), fnv(resident), pay, len(run), fnv(run), b'iOS for the OnePlus Ace 5')
head += struct.pack('<Q', fnv(head))
open(sys.argv[6], 'wb').write(pad(boot, AUTOBOOT_OFFSET) + pad(head) + pad(resident) + pad(run))
PY
python3 "$A/avbtool.py" add_hash_footer --image "$W/out.img" --partition_name recovery --partition_size 104857600 --algorithm SHA256_RSA4096 \
	--key "$A/test/data/testkey_rsa4096.pem" --rollback_index 1796428800
cp "$W/boot.img" "$P/out/v2-test.img"; mv "$W/out.img" "$OUT"; ls -la "$OUT"; sha256sum "$OUT" | cut -c1-64
