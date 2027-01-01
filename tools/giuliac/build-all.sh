#!/bin/bash
# tools/giuliac/build-all.sh: everything for YOUR OnePlus Ace 5 (PKG110, giuliac) from two things you have:
#
#   IPSW=FILE         Apple's iOS 27.0 (24A437) for the iPhone 11, iPhone12,1_27.0_24A437_Restore.ipsw
#   PHONE_PULL=DIR    what tools/giuliac/pull-phone.sh copied off your phone (in Android)
#
#   IPSW=... PHONE_PULL=... tools/giuliac/build-all.sh          the steps below, one after the other
#   STEP=NAME         from that step on;   ONLY=NAME: that step alone
#
# The steps video, turnip, metal and nativemetal take ready-made parts when tools/giuliac/ready-parts.sh has put them in place and they belong to these
# sources (patcher.sh does that); else they build them, which needs Rust.
#
# The checkout has to be called ios-ace5: the builds, some 100 GB, go into the folder it lies in (WORK), and links to the scripts there: start-ios.sh,
# make-recovery.sh ... The outside projects are fetched at pinned versions (external/README.md). Also needed: theos with sdks/iPhoneOS16.5.sdk, as
# WORK/theos or THEOS=DIR; the tools Documentation/giuliac-guide.md lists.
#
# Nothing here writes to the phone. What comes out holds Apple's, OnePlus's and Qualcomm's files and GPL-2.0-only code inside Apple's kernel:
# it is for your own phone, and not to be passed on.
set -euo pipefail
R=$(cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")/../.." && pwd); WORK=$(cd "$R/.." && pwd)
die() { echo "build-all.sh: $*" >&2; exit 1; }
[ "$(basename "$R")" = ios-ace5 ] || die "the checkout has to be called ios-ace5 (it is $R)"
export IOS=$WORK/ios27 EXT=$WORK/external XNUDEPS=${XNUDEPS:-$WORK/xnu-12377-hakios-deps} LLVM=${LLVM:-/usr/bin} AVB=${AVB:-$WORK/external/avb}
export OBJ=$IOS/obj BOARD=giuliac HAKIOS_BOARD=giuliac SHARE=1 PATH=$HOME/.cargo/bin:$PATH
[ -e "$WORK/theos" ] || [ -z "${THEOS:-}" ] || ln -s "$THEOS" "$WORK/theos"
export THEOS=$WORK/theos
OUT=$WORK/out; LOGS=$WORK/logs; mkdir -p "$OUT" "$LOGS" "$EXT" "$OBJ"
STEPS="check links phone unpack identity wifi kernel video turnip libraries metal nativemetal small system uefi loader recovery"

READY=$R/tools/giuliac/ready-parts.sh
ready() { "$READY" fits "$1" && echo "$1: ready-made"; }
step_check() {
	local t missing= rust=
	for t in turnip metal nativemetal; do "$READY" fits $t || rust="cargo rustup"; done
	for t in git curl python3 make clang ld.lld llvm-ar llvm-strip $rust bison flex unzip xz zstd 7z magick; do
		command -v $t > /dev/null || missing="$missing $t"
	done
	[ -z "$missing" ] || die "missing tools:$missing (Documentation/giuliac-guide.md)"
	[ -d "$THEOS/sdks/iPhoneOS16.5.sdk/usr/include" ] || die "no $THEOS/sdks/iPhoneOS16.5.sdk (theos, and https://github.com/theos/sdks)"
	[ -x "$THEOS/toolchain/linux/iphone/bin/ld" ] || die "no theos toolchain in $THEOS/toolchain/linux/iphone"
	[ -f "$IOS/BuildManifest.plist" ] || [ -f "${IPSW:-}" ] || die "IPSW=FILE: Apple's iOS 27.0 (24A437) for the iPhone 11 (iPhone12,1)"
	[ -f "$R/drivers/board/own_imx906.h" ] || [ -d "${PHONE_PULL:-}/odm" ] || die "PHONE_PULL=DIR: tools/giuliac/pull-phone.sh DIR, with your phone in Android"
	[ -L "$XNUDEPS/external" ] || [ -d "$XNUDEPS/external" ] || { mkdir -p "$XNUDEPS"; ln -s "$EXT" "$XNUDEPS/external"; }
}
step_links() { local f; for f in "$R"/tools/giuliac/*.sh "$R"/tools/giuliac/mkv2.py; do case ${f##*/} in build-all.sh) ;; *) ln -sfn "ios-ace5/tools/giuliac/${f##*/}" "$WORK/${f##*/}" ;; esac; done; }
step_phone() { [ -z "${PHONE_PULL:-}" ] || bash "$R/tools/giuliac/place-files.sh" "$PHONE_PULL"; }
step_unpack() {
	[ -f "$IOS/BuildManifest.plist" ] || bash "$R/darwin/tools/unpack.sh" "$IPSW" "$IOS"
	grep -q 24A437 "$IOS/BuildManifest.plist" || die "$IOS holds another iOS: this port is made for 27.0 (24A437), iPhone12,1"
}
step_identity() {
	mkdir -p "$R/firmware/giuliac"
	[ -s "$R/firmware/giuliac/identity.bin" ] || python3 "$R/arch/arm64/boot/mkidentity.py" --blob "$R/firmware/giuliac/identity.bin" "$IOS/DeviceTree.bin"
	python3 -I "$R/tools/identity.py" giuliac > /dev/null       # a made-up serial number of your phone's own, kept in ~/.config/hakios/identity
}
step_wifi() { bash "$R/external/ath12k/build.sh"; }
# (and ldid for the installer: without it a modified app keeps add-ons dyld refuses, and ends as it is opened)
step_video() {
	ready video || { bash "$R/external/ffmpeg/build.sh"; bash "$R/external/openh264/build.sh"; }
	bash "$R/external/procursus/build.sh"
}
step_turnip() { ready turnip || bash "$R/external/turnip/build.sh"; }
step_kernel() { bash "$WORK/build-kernel.sh" || { tail -5 "$LOGS/kernel-build.log"; die "the kernel did not build"; }; }
step_libraries() { bash "$WORK/prepare-ios.sh"; }
step_metal() {
	! ready metal || return 0
	# (the plug-in's build writes its tests' shaders anew with this computer's clang: as they were again, or "git pull" would stop at them)
	local made=components/metal/plugin/tests/fixtures own
	own=$(git -C "$R" status --porcelain -- "$made" 2> /dev/null || echo unknown)
	bash "$R/external/metal2vulkan/build.sh"; bash "$R/darwin/userland/metal27.sh"
	[ -n "$own" ] || git -C "$R" checkout -q -- "$made"
}
step_nativemetal() { ready nativemetal || bash "$R/external/nativemetal/build.sh"; }
step_small() { ONLY_SMALL=1 bash "$WORK/build-images.sh"; }
step_system() { WORK=$IOS/image-tree FOR_STORAGE=1 WALLPAPERS=1 FACEID_V165=none LAUNCHDAEMONS=$IOS/jobs26 python3 "$R/darwin/tools/mkimage26.py" --prune "$OUT/system27.apfs"; }
step_uefi() {
	local mu=$WORK/Mu-Silicium pin; pin=$(awk '$1 == "Mu-Silicium" {print $3}' "$R/uefi/BASE.txt")
	[ -d "$mu/.git" ] || git clone -q https://github.com/Project-Silicium/Mu-Silicium.git "$mu"
	# (its parts are gigabytes: gone on with after a download that broke off. What is patched already is whole)
	[ -f "$mu/.giuliac-patched" ] || { git -C "$mu" checkout -q "$pin"; git -C "$mu" submodule -q update --init --recursive; }
	bash "$R/uefi/build-giuliac.sh" "$mu" "$OUT/SILICIUM_UEFI.fd"
}
step_loader() {
	[ -f "$AVB/avbtool.py" ] || { git clone -q https://github.com/LineageOS/android_external_avb "$AVB"; git -C "$AVB" checkout -q 01ecfc9c3df4fbe3e785185742f3313252e70a18; }
	bash "$WORK/build-loader.sh" "$OUT/loader-quiet.img"; cp --reflink=auto "$OUT/loader-quiet.img" "$OUT/test-raw.img"
}
step_recovery() { bash "$WORK/make-recovery.sh"; }

[ -z "${STEP:-}${ONLY:-}" ] || case " $STEPS " in *" ${ONLY:-$STEP} "*) ;; *) die "no step ${ONLY:-$STEP} ($STEPS)" ;; esac
on=${STEP:+no}
for s in $STEPS; do
	[ "$s" != "${STEP:-}" ] || on=
	if [ -n "${ONLY:-}" ]; then [ "$s" = "$ONLY" ] || continue; else [ -z "$on" ] || continue; fi
	echo "=== $s ($(date +%T))"
	# (in a shell of its own and not behind "||": set -e then holds inside the step)
	set +e; (set -e; "step_$s") 2>&1 | tee "$LOGS/build-$s.log" | tail -n "${LINES_SHOWN:-4}" | cut -c1-200; rc=${PIPESTATUS[0]}; set -e
	[ "$rc" = 0 ] || die "$s failed ($rc): $LOGS/build-$s.log"
done
echo "build-all.sh: done. Next: Documentation/giuliac-guide.md, \"Put it on the phone\""
