#!/bin/bash
# (LOADER_TEXT= : with its text on the screen)
# build-loader.sh [OUT.img]: the loader (UEFI + loader.efi) as an image for "fastboot boot"; default out/loader-new.img.
# out/test-raw.img, the one start-loader.sh boots, is only replaced by hand, once a new one has been seen to work.
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); R=$P/ios-ace5; OUT=${1:-$P/out/loader-new.img}
A=${AVB:-$P/external/avb}
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
IOS=$P/ios27 LOADER_CFLAGS="-DPAYLOAD_BASE=0xE2000000ULL -DLOADER_NO_LOG_PARTITION ${LOADER_TEXT--DLOADER_QUIET}" LOADER_BASE=0xE8000000 bash "$R/arch/arm64/boot/build.sh" > "$W/log" 2>&1 || { cat "$W/log"; exit 1; }
python3 "$R/arch/arm64/boot/mkpayload.py" -o "$W/payload.bin" loader.efi="$R/arch/arm64/boot/loader.efi" --usb
FD_BASE=0xA7100000 PAYLOAD_BASE=0xE2000000 python3 "$R/tools/ios-hyper/mkbase.py" --mu "$P/Mu-Silicium" --fd "$P/out/SILICIUM_UEFI.fd" \
	--dtb "$P/Mu-Silicium/Resources/DTBs/giulia.dtb" --payload "$W/payload.bin" -o "$W/base.img"
python3 "$R/tools/ios-hyper/mkgiuliac.py" "$W/base.img" -o "$W/raw.img"
python3 "$A/avbtool.py" add_hash_footer --image "$W/raw.img" --partition_name boot --partition_size 201326592 --algorithm SHA256_RSA4096 \
	--key "$A/test/data/testkey_rsa4096.pem" --rollback_index 1796428800 --prop com.android.build.boot.os_version:17 \
	--prop com.android.build.boot.security_patch:2026-10-01
mv "$W/raw.img" "$OUT"; ls -la "$OUT"
