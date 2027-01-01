#!/bin/bash
# install_test.sh: install.sh with a phone, a build and downloads that are made up (no network, no adb of this computer's, nothing outside a
# temporary folder): what it refuses, that nothing is written to the phone without the word typed out, and that it goes on after a stop.
set -uo pipefail
R=$(cd "$(dirname "$0")/.." && pwd)
BASE=$(mktemp -d) || exit 1
trap 'rm -rf "${BASE:?}/cases"; rmdir "${BASE:?}"' EXIT
checks=0 failed=0 cases=0
ok() {
	checks=$((checks + 1))
	if ! eval "$2"; then failed=$((failed + 1)); echo "install_test: NOT: $1"; sed 's/^/    | /' "$T/said" | tail -n 14; fi
}

fresh() {       # a folder of its own ($T): a checkout with made-up scripts, and a phone that answers as told in $T/phone/*
	cases=$((cases + 1)); T=$BASE/cases/$cases; export T
	mkdir -p "$T/w/ios-ace5/tools/giuliac" "$T/w/ios-ace5/tools/ios-hyper/phone" "$T/w/ios-ace5/Documentation" "$T/phone" "$T/bin" "$T/home"
	cp "$R/install.sh" "$T/w/ios-ace5/"
	: > "$T/calls"; : > "$T/said"
	cat > "$T/w/ios-ace5/tools/giuliac/build-all.sh" <<'S'
#!/bin/bash
STEPS="check links phone unpack kernel system recovery"
W=$(cd "$(dirname "$0")/../../.." && pwd); echo "build $ONLY ipsw=$(basename "${IPSW:-none}") pull=$(basename "${PHONE_PULL:-none}")" >> "$T/calls"
mkdir -p "$W/logs" "$W/out" "$W/ios27"; echo "the log of $ONLY" > "$W/logs/build-$ONLY.log"
[ "$ONLY" != "$(cat "$T/fail" 2> /dev/null)" ] || { echo "something broke here" >> "$W/logs/build-$ONLY.log"; exit 1; }
case $ONLY in
unpack) touch "$W/ios27/BuildManifest.plist" ;;
system) echo x > "$W/out/system27.apfs"; echo x > "$W/ios27/root26-darwin.apfs"; echo x > "$W/out/loader-quiet.img" ;;
recovery) echo x > "$W/out/ios-recovery.img" ;;
esac
S
	cat > "$T/w/ios-ace5/tools/giuliac/pull-phone.sh" <<'S'
#!/bin/bash
echo "pull $1" >> "$T/calls"; mkdir -p "$1/odm"; [ ! -f "$T/pull-breaks" ]
S
	cat > "$T/w/ios-ace5/tools/ios-hyper/phone/install-system.sh" <<'S'
#!/bin/bash
echo "WRITE system $2" >> "$T/calls"; echo installed > "$T/phone/dsu"
S
	cat > "$T/w/ios-ace5/tools/ios-hyper/phone/update-system.py" <<'S'
import os, sys
write = '--write' in sys.argv
open(os.environ['T'] + '/calls', 'a').write('WRITE update\n' if write else 'compare\n')
sys.exit(0 if write or os.path.exists(os.environ['T'] + '/same') else 1)
S
	cat > "$T/w/ios-ace5/tools/giuliac/write-recovery.sh" <<'S'
#!/bin/bash
echo "WRITE recovery $(basename "$1")" >> "$T/calls"
S
	printf '#!/bin/bash\necho "start $*" >> "$T/calls"\n' > "$T/w/start-ios.sh"
	printf '#!/bin/bash\necho "end ios" >> "$T/calls"\n' > "$T/w/restart-direct.sh"
	chmod +x "$T"/w/ios-ace5/tools/giuliac/*.sh "$T"/w/ios-ace5/tools/ios-hyper/phone/*.sh "$T"/w/*.sh
	echo OP5D2BL1 > "$T/phone/device"; echo 0 > "$T/phone/root"; echo 80 > "$T/phone/battery"; echo normal > "$T/phone/dsu"
	echo 200 > "$T/phone/free"; echo 1 > "$T/phone/count"
	cat > "$T/bin/adb" <<'S'
#!/bin/bash
if [ "$(cat "$T/phone/count")" = 0 ]; then
	[ "$1" != devices ] || { echo "List of devices attached"; exit 0; }
	echo "error: no devices" >&2; exit 1
fi
case "$*" in
devices) echo "List of devices attached"; for i in $(seq "$(cat "$T/phone/count")"); do printf 'serial%s\tdevice\n' "$i"; done ;;
get-state) echo device ;;
*ro.product.device*) cat "$T/phone/device" ;;
*ro.product.model*) echo PKG110 ;;
*boot_completed*) echo 1 ;;
*"id -u"*) cat "$T/phone/root" ;;
*battery*) printf '  level: %s\r\n' "$(cat "$T/phone/battery")" ;;
*"gsi_tool status"*) cat "$T/phone/dsu" ;;
*"df -k"*) printf 'Filesystem 1K-blocks Used Available Use%% Mounted\n/dev/x 1 1 %s 1%% /data\n' "$(($(cat "$T/phone/free") * 1048576))" ;;
*) echo "adb $*" >> "$T/calls" ;;
esac
S
	printf '#!/bin/bash\nexit 0\n' > "$T/bin/fastboot"
	printf '#!/bin/bash\n[ "$1" != -dumpversion ] || cat "$T/clang" 2> /dev/null || echo 23.1.7\n' > "$T/bin/clang"
	for c in ld.lld ld64.lld lld-link llvm-ar llvm-strip llvm-objcopy flex bison 7z magick zstd; do printf '#!/bin/bash\n' > "$T/bin/$c"; done
	chmod +x "$T"/bin/*
	# the tools it would download, there already
	mkdir -p "$T/w/tools" "$T/w/rust/cargo/bin" "$T/w/theos"; touch "$T/w/theos/.install-done"
	printf '#!/bin/bash\n' > "$T/w/tools/ipsw"; printf '#!/bin/bash\necho aarch64-apple-ios\n' > "$T/w/rust/cargo/bin/rustup"
	chmod +x "$T/w/tools/ipsw" "$T/w/rust/cargo/bin/rustup"
	echo "apple's file" > "$T/apple"; echo "apple's file" > "$T/apple.good"
}
run() {         # ANSWERS ARGUMENTS...: what it said is in $T/said, how it ended in $rc
	local answers=$1; shift
	printf "$answers" | env -i T="$T" HOME="$T/home" PATH="$T/bin:/usr/bin:/bin" INSTALL_NEED_GB=1 INSTALL_PAUSE=0 INSTALL_PHONE_TRIES=1 \
		INSTALL_IPSW_URL="file://$T/apple" INSTALL_IPSW_SHA="$(sha256sum < "$T/apple.good" | cut -c1-64)" INSTALL_IPSW_SIZE="$(stat -c %s "$T/apple.good")" \
		"$T/w/${IN:-ios-ace5}/install.sh" "$@" > "$T/said" 2>&1
	rc=$?
}
said() { grep -q -- "$1" "$T/said"; }
called() { grep -q -- "$1" "$T/calls"; }
built() { fresh; run 'y\n' build; : > "$T/calls"; }
F=iPhone12,1_27.0_24A437_Restore.ipsw

fresh; run '' check
ok "a ready computer is ready" '[ $rc = 0 ] && said "This computer is ready"'
fresh; mv "$T/w/ios-ace5" "$T/w/other"; IN=other run '' check
ok "another folder name is refused" '[ $rc = 1 ] && said "has to be called ios-ace5"'
fresh; echo 18.1.3 > "$T/clang"; run '' check
ok "an old clang is refused" '[ $rc = 1 ] && said "clang 18 is too old"'
fresh; run '' nonsense
ok "an unknown word is refused" '[ $rc = 1 ] && said "nothing this knows"'
fresh; run '' build --region xyz
ok "an unknown region is refused" '[ $rc = 1 ] && ! called .'

fresh; run 'y\n' build
ok "a build goes through" '[ $rc = 0 ] && called "build recovery"'
ok "it uses the phone's files and Apple's" 'called "build unpack ipsw=$F pull=phone-files"'
ok "a build writes nothing to the phone" '! called WRITE'
: > "$T/calls"; run '' build
ok "a second build has nothing left to do, and asks nothing" '[ $rc = 0 ] && ! called . && said "done before"'
mkdir -p "$T/w/ios-ace5/drivers/board"; echo imx906_2048x1536 > "$T/w/ios-ace5/drivers/board/own_imx906.h"; run '' build
ok "tables of an older version are made again, without the phone" '[ $rc = 0 ] && called "build phone" && called "pull=phone-files" && ! called "pull "'
echo imx906_8192x6144 > "$T/w/ios-ace5/drivers/board/own_imx906.h"; : > "$T/calls"; run '' build
ok "... and today's are left" '[ $rc = 0 ] && ! called .'
rm -r "$T/w/phone-files"; run '' build
ok "a deleted copy of the phone's files is made anew, and the images with it" '[ $rc = 0 ] && called "pull " && called "build phone" && called "build kernel" && called "build recovery" && ! called "build system"'
fresh; run 'n\n' build
ok "no download without a yes" '[ $rc = 1 ] && said "nothing can be built" && ! called "build"'
fresh; echo damaged > "$T/apple"; run 'y\n' build
ok "a wrong download is refused and deleted" '[ $rc = 1 ] && said "not the expected file" && ! called build && [ ! -e "$T/w/downloads/$F" ] && [ ! -e "$T/w/downloads/$F.part" ]'
fresh; echo wrong > "$T/mine.ipsw"; run '' build --ipsw "$T/mine.ipsw"
ok "a wrong file of one's own is refused, and kept" '[ $rc = 1 ] && said "is not iOS 27.0" && [ -f "$T/mine.ipsw" ]'
fresh; echo kernel > "$T/fail"; run 'y\n' build
ok "a step that fails stops it, with its log" '[ $rc = 1 ] && said "something broke here" && said "build-kernel.log" && ! called "build system"'
echo none > "$T/fail"; : > "$T/calls"; run '' build
ok "it goes on from the step that failed" '[ $rc = 0 ] && ! called "build unpack" && ! called "pull " && called "build kernel" && called "build recovery"'
fresh; touch "$T/pull-breaks"; run 'y\n' build
ok "files that did not come over stop it" '[ $rc = 1 ] && said "did not come over whole"'
mv "$T/pull-breaks" "$T/mended"; run 'y\n' build
ok "... and are copied again" '[ $rc = 0 ] && [ "$(grep -c "^pull " "$T/calls")" = 2 ]'
fresh; mkdir "$T/w/phone-files"; echo mine > "$T/w/phone-files/keep"; run 'y\n' build
ok "a folder of somebody's own is not touched" '[ $rc = 1 ] && [ -f "$T/w/phone-files/keep" ]'

own() { fresh; mv "$T/w/theos" "$T/gone"; mkdir -p "$T/mine/sdks/iPhoneOS16.5.sdk/usr/include" "$T/mine/toolchain/linux/iphone/bin"; echo precious > "$T/mine/file"; cp "$T/bin/flex" "$T/mine/toolchain/linux/iphone/bin/ld"; ln -s "$T/mine" "$T/w/theos"; }
own; find "$T/mine" | sort > "$T/before"; run 'y\n' build; find "$T/mine" | sort > "$T/after"
ok "somebody's own theos is used and not changed" '[ $rc = 0 ] && said "your own, left as it is" && cmp -s "$T/before" "$T/after" && [ "$(cat "$T/mine/file")" = precious ]'
own; mv "$T/mine/sdks" "$T/mine/other"; run 'y\n' build
ok "... and one that lacks something stops it, unchanged" '[ $rc = 1 ] && said "is your own" && [ -d "$T/mine/other" ] && [ ! -e "$T/mine/.git" ] && ! called build'

fresh; echo other > "$T/phone/device"; run 'y\n' build
ok "another phone is refused" '[ $rc = 1 ] && said "not a OnePlus Ace 5" && ! called "pull "'
fresh; echo 2000 > "$T/phone/root"; run 'y\n' build
ok "no root is said" '[ $rc = 1 ] && said "no root" && ! called "pull "'
fresh; echo 2 > "$T/phone/count"; run 'y\n' build
ok "two phones are refused" '[ $rc = 1 ] && said "more than one phone" && ! called "pull "'
fresh; echo 0 > "$T/phone/count"; run '\n\n' build
ok "no phone: says how, and ends" '[ $rc = 1 ] && said "USB debugging" && said "did not appear"'

fresh; run '' phone
ok "nothing onto the phone before a build" '[ $rc = 1 ] && said "nothing is built yet" && ! called WRITE'
built; run '\n' phone
ok "silence is a no" '[ $rc = 1 ] && ! called WRITE'
built; run 'y\n64\ny\n' phone
ok "y is not the word: no system written" '[ $rc = 1 ] && said "nothing was written" && ! called WRITE'
built; run 'y\n64\ninstall\n' phone --yes
ok "--yes does not answer for the phone" '[ $rc = 1 ] && ! called WRITE'
built; run '' phone --yes
ok "--yes does not say the backup is made" '[ $rc = 1 ] && ! called WRITE'
built; run 'y\n100\nINSTALL\n' phone
ok "a size there is not" '[ $rc = 1 ] && ! called WRITE'
built; echo 70 > "$T/phone/free"; run 'y\n64\nINSTALL\n' phone
ok "too little free space" '[ $rc = 1 ] && said "only 70 GB are free" && ! called WRITE'
built; echo 20 > "$T/phone/battery"; run 'y\n64\nINSTALL\n' phone
ok "an empty battery" '[ $rc = 1 ] && said "battery is at 20" && ! called WRITE'
built; run 'y\n128\nINSTALL\n\nn\n' phone
ok "iOS not seen: Recovery is not offered" '[ $rc = 1 ] && called "WRITE system 128" && ! called "WRITE recovery" && said "Hold Power and Volume Up"'
built; run 'y\n64\nINSTALL\n\ny\nn\n' phone
ok "Recovery left out" '[ $rc = 0 ] && called "WRITE system 64" && ! called "WRITE recovery"'
built; run 'y\n64\nINSTALL\n\ny\ny\nyes\n' phone
ok "Recovery wants its word too" '[ $rc = 0 ] && ! called "WRITE recovery"'
built; run 'y\n64\nINSTALL\n\ny\ny\nRECOVERY\n' phone
ok "everything" '[ $rc = 0 ] && called "WRITE system 64" && called "WRITE recovery ios-recovery.img" && said "Done"'
built; echo installed > "$T/phone/dsu"; run 'y\nno\n' phone
ok "an iOS that is there is not replaced without the word" '[ $rc = 1 ] && called compare && ! called WRITE'
built; echo installed > "$T/phone/dsu"; run 'y\nUPDATE\n\ny\nn\n' phone
ok "... and updated with it, its data kept" '[ $rc = 0 ] && called "WRITE update" && ! called "WRITE system"'
built; echo installed > "$T/phone/dsu"; touch "$T/same"; run 'y\n\ny\nn\n' phone
ok "the same system is not written again" '[ $rc = 0 ] && ! called WRITE'
built; ( exec 9> "$T/w/.install/lock"; flock 9; sleep 2 ) & sleep .3; run '' build
ok "not twice at once" '[ $rc = 1 ] && said "running already"'
wait
echo "install_test: $checks checks, $failed failed"
[ "$failed" = 0 ]
