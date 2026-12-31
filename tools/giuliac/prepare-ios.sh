#!/bin/bash
# prepare-ios.sh: ios-hyper-build.sh's steps dyld and libraries for giuliac, without the outside projects (GPU, Wi-Fi, video)
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export THEOS=$P/theos IOS=$P/ios27 OBJ=$P/ios27/obj BOARD=giuliac HAKIOS_BOARD=giuliac PATH=$P/tools:$PATH
R=$P/ios-ace5; mkdir -p "$OBJ"
set +u; source "$R/darwin/userland/env.sh"; set -u
if [ ! -d "$IOS/dyld-strip" ]; then
	rm -rf "$IOS/dyld-strip.new"; mkdir -p "$IOS/dyld-strip.new"
	"$R/arch/arm64/tools/pacstrip" cache "$IOS/dyld-strip.new" "$IOS"/dyld/dyld_shared_cache_arm64e "$IOS"/dyld/dyld_shared_cache_arm64e.[0-9]* > /dev/null
	mapfile -t F < <(sed -n '/^step_dyld/,/^}/p' "$R/ios-hyper-build.sh" | grep -oE '\b[0-9A-F]{64}\b')
	[ ${#F[@]} = 2 ] || { echo "no FIPS pair in ios-hyper-build.sh"; exit 1; }
	python3 -I "$R/darwin/tools/fips26.py" "$IOS/dyld-strip.new" "${F[0]}" "${F[1]}"
	python3 -I "$R/darwin/tools/objchash.py" "$IOS/dyld-strip.new"
	mv "$IOS/dyld-strip.new" "$IOS/dyld-strip"
fi
echo "dyld: done"
bash "$R/darwin/userland/inj26.sh"
echo "libraries: done"
