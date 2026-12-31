#!/bin/bash
# webcon.sh P: the Safari error listener built, and a TEST start image with it (out/root26-webcon.apfs); the normal image put back
set -euo pipefail; P=$1; cd "$P"
export THEOS=$P/theos IOS=$P/ios27 OBJ=$P/ios27/obj BOARD=giuliac HAKIOS_BOARD=giuliac SHARE=1 PATH=$P/tools:$PATH
set +u; source ios-ace5/darwin/userland/env.sh; set -u
$DYN -O2 -fobjc-arc -dynamiclib -install_name /hakios/lib/libhakios-webconsole.dylib -framework Foundation -framework CoreGraphics -Wl,-undefined,dynamic_lookup -lobjc \
	-o "$OBJ/libhakios-webconsole.dylib" ios-ace5/components/debug/webconsole.m
cp ios27/root26-darwin.apfs "$P/out/root26-keep.tmp"
INJECT_MORE="/hakios/lib/libhakios-webconsole.dylib MobileSafari" ONLY_SMALL=1 bash build-images.sh | tail -1
mv ios27/root26-darwin.apfs out/root26-webcon.apfs; mv out/root26-keep.tmp ios27/root26-darwin.apfs; rm -f "$OBJ/libhakios-webconsole.dylib"
ls -la out/root26-webcon.apfs ios27/root26-darwin.apfs | awk '{print $5,$NF}'
