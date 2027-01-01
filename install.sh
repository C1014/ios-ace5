#!/bin/bash
# install.sh: iOS 27 on YOUR OnePlus Ace 5 (PKG110), from a fresh copy of this repository to the lock screen, one question at a time.
#
#   ./install.sh            everything below, in order; run it again after a stop, and it goes on where it was
#   ./install.sh check      only looks at this computer, and says what is missing
#   ./install.sh build      everything up to the finished images: the phone is only read, once
#   ./install.sh phone      the finished images onto the phone: asks before each thing it writes
#   ./install.sh start      starts iOS from this computer
#
#   --ipsw FILE             Apple's iOS file, if you have it already (else it is downloaded from Apple: 10.7 GB)
#   --phone-files DIR       what tools/giuliac/pull-phone.sh copied earlier
#   --ready FILE            ready-made parts (tools/giuliac/ready-parts.sh), so that less has to be built: patcher.sh gives them
#   --region b0c|b0i|b0e|b0a   the phone's Wi-Fi region (b0c, China: the PKG110's own)
#   --yes                   does not ask before downloads and system packages. What is written to the phone is always asked
#
# Everything goes into the folder this checkout lies in (some 60 GB). Outside of it: the system packages you agree to, and a made-up serial
# number in ~/.config/hakios. What is built holds Apple's, OnePlus's and Qualcomm's files: for your own phone, and not to be passed on.
set -euo pipefail
R=$(cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")" && pwd); WORK=$(cd "$R/.." && pwd)
STATE=$WORK/.install; LOG=$WORK/logs/install.log; BUILD=$R/tools/giuliac/build-all.sh

# what is downloaded, each at one version and with its SHA-256
IPSW_NAME=iPhone12,1_27.0_24A437_Restore.ipsw
IPSW_URL=${INSTALL_IPSW_URL:-https://updates.cdn-apple.com/2026FallFCS/d47bac10-cddf-4f79-a014-411e2fea1fdb/$IPSW_NAME}
IPSW_SHA=${INSTALL_IPSW_SHA:-e6975490354ada847d76141b15b6e397828f737266f47cc04f7da57fe3ee904f}
IPSW_SIZE=${INSTALL_IPSW_SIZE:-10706997265}
IPSWTOOL_URL=https://github.com/blacktop/ipsw/releases/download/v3.1.763/ipsw_3.1.763_linux_x86_64.tar.gz
IPSWTOOL_SHA=9276aae126aecb53bbcb30c66c893dde2f796e39e1a8d2ad4aee22b9ef8acea2
RUSTUP_URL=https://static.rust-lang.org/rustup/archive/1.29.4/x86_64-unknown-linux-gnu/rustup-init
RUSTUP_SHA=dd881cd289f588cae10e098b675fe77e2dc66cba7246a2ef2381f33a0f363c13
RUST=1.99.1
THEOS_REV=90af1a6c481f59c42fe2c8ea5a69dcc7a26d197a
SDKS_REV=4e758fde09452752d94494591eba65624e4aa56e
TOOLCHAIN_URL=https://github.com/L1ghtmann/llvm-project/releases/download/test-210562a/iOSToolchain-x86_64.tar.xz
TOOLCHAIN_SHA=a72a7a577e2fbe2838b6b5e9c72034fa7d114af96f0e1d4b016f18730ce4056e

NEED_GB=${INSTALL_NEED_GB:-90}         # for everything, from nothing
IPSW= PHONE_FILES= READY= YES= COMMAND=all
PARTS=$R/tools/giuliac/ready-parts.sh
export REGION=${REGION:-b0c}

# ---- talking -------------------------------------------------------------------------------------------------------
if [ -t 1 ]; then B=$'\e[1m' G=$'\e[32m' Y=$'\e[33m' E=$'\e[31m' N=$'\e[0m'; else B= G= Y= E= N=; fi
note() { [ ! -d "$WORK/logs" ] || printf '%s %s\n' "$(date '+%F %T')" "$*" >> "$LOG"; }
title() { printf '\n%s== %s ==%s\n' "$B" "$*" "$N"; note "== $*"; }
say() { printf '%s\n' "$*"; note "$*"; }
good() { printf '%s  ok%s  %s\n' "$G" "$N" "$*"; note "ok: $*"; }
warn() { printf '%s  !%s   %s\n' "$Y" "$N" "$*"; note "warning: $*"; }
stop() { printf '\n%sStopped:%s %s\n' "$E" "$N" "$1" >&2; note "stopped: $1"; shift; for l; do printf '  %s\n' "$l" >&2; done; exit 1; }
# yes or no; no is what silence means. $YES answers for downloads and packages only (agree), never for the phone (confirm)
agree() {
	[ -z "$YES" ] || { say "$1 yes (--yes)"; return 0; }
	local a=; printf '%s [y/N] ' "$1"; read -r a || true; note "asked: $1 -> ${a:-nothing}"
	case $a in y|Y|yes|Yes|YES) return 0 ;; *) return 1 ;; esac
}
# something is written to the phone: the word has to be typed out
confirm() {
	local a=; printf '%sType %s to go on, anything else to stop:%s ' "$B" "$1" "$N"; read -r a || true; note "to type: $1 -> ${a:-nothing}"
	[ "$a" = "$1" ]
}
usage() { sed -n '2,18p' "$R/install.sh" | sed 's/^# \{0,1\}//'; }

# ---- this computer -------------------------------------------------------------------------------------------------
# a command that has to be there, and the package it is in: Arch (and CachyOS, Manjaro ...), Debian/Ubuntu, Fedora
PACKAGES='git:git:git:git curl:curl:curl:curl python3:python:python3:python3 make:make:make:make cc:gcc:gcc:gcc gawk:gawk:gawk:gawk
clang:clang:clang:clang ld.lld:lld:lld:lld lld-link:lld:lld:lld llvm-ar:llvm:llvm:llvm llvm-strip:llvm:llvm:llvm llvm-objcopy:llvm:llvm:llvm
flex:flex:flex:flex bison:bison:bison:bison unzip:unzip:unzip:unzip xz:xz:xz-utils:xz zstd:zstd:zstd:zstd 7z:7zip:7zip:p7zip-plugins
magick:imagemagick:imagemagick:ImageMagick openssl:openssl:openssl:openssl ar:binutils:binutils:binutils rsync:rsync:rsync:rsync
adb:android-tools:adb:android-tools fastboot:android-tools:fastboot:android-tools flock:util-linux:util-linux:util-linux'

family() {
	local id=
	[ ! -r /etc/os-release ] || id=$(. /etc/os-release; echo " ${ID:-} ${ID_LIKE:-} ")
	case $id in *" arch "*|*" cachyos "*) echo arch ;; *" debian "*|*" ubuntu "*) echo debian ;; *" fedora "*) echo fedora ;; *) echo other ;; esac
}
missing_packages() {    # the packages of what is not there, each once
	local entry command arch debian fedora family; family=$(family)
	for entry in $PACKAGES; do
		IFS=: read -r command arch debian fedora <<< "$entry"
		command -v "$command" > /dev/null && continue
		case $family in arch) echo "$arch" ;; debian) echo "$debian" ;; fedora) echo "$fedora" ;; *) echo "$command" ;; esac
	done | sort -u
	# (Debian keeps venv out of its Python)
	[ "$family" != debian ] || python3 -c 'import venv, ensurepip' 2> /dev/null || echo python3-venv
}
free_gb() { df -Pk "$1" | awk 'NR == 2 {print int($4 / 1048576)}'; }

check_computer() {
	local gb ram probe need=$NEED_GB missing major family; family=$(family)
	title "This computer"
	[ "$(uname -s)" = Linux ] || stop "this needs Linux." "On Windows or a Mac: a Linux in a virtual machine, with $NEED_GB GB of space (not tried yet)."
	[ "$(uname -m)" = x86_64 ] || stop "this needs a computer with an Intel or AMD processor (x86_64); this one is $(uname -m)."
	[ "$(id -u)" != 0 ] || stop "please run this as yourself, not as root (without sudo)." "It asks for your password by itself if a system package is missing."
	[ "$(basename "$R")" = ios-ace5 ] || stop "this folder has to be called ios-ace5 (it is $(basename "$R"))." "Rename it, then start again."
	case $WORK in *[[:space:]]*) stop "there is a space in the path $WORK, which the builds do not take." "Move the folder somewhere without one." ;; esac
	[ -w "$WORK" ] || stop "$WORK cannot be written to." "Everything is built there: put ios-ace5 into a folder of your own."
	mkdir -p "$WORK/logs" "$STATE"
	probe=$(mktemp -d "$WORK/.probe.XXXXXX"); touch "$probe/a" "$probe/A"
	[ "$(ls "$probe" | wc -l)" = 2 ] || { rm -r "$probe"; stop "this disk does not tell A from a." "Use a Linux file system (ext4, btrfs, xfs), not NTFS or exFAT."; }
	ln -s a "$probe/link" 2> /dev/null || { rm -r "$probe"; stop "this disk has no symbolic links." "Use a Linux file system (ext4, btrfs, xfs), not NTFS or exFAT."; }
	rm -r "$probe"
	good "Linux on $(uname -m), in $WORK"
	ram=$(awk '/^MemTotal/ {print int($2 / 1000000)}' /proc/meminfo)
	if [ "$ram" -lt 7 ]; then stop "$ram GB of memory are too few: 16 are needed."; elif [ "$ram" -lt 15 ]; then warn "$ram GB of memory: 16 are asked for, the build may run out"; else good "$ram GB of memory"; fi
	# (ready-made parts that are in place: less is built)
	[ -n "${INSTALL_NEED_GB:-}" ] || ! all_ready || need=$((need < 70 ? need : 70))
	# (what is there already does not have to fit again)
	[ ! -f "$STATE/built-system" ] || need=$((NEED_GB < 20 ? NEED_GB : 20))
	[ -f "$STATE/built-system" ] || [ ! -f "$WORK/ios27/BuildManifest.plist" ] || need=$((NEED_GB / 3))
	gb=$(free_gb "$WORK")
	[ "$gb" -ge "$need" ] || stop "$gb GB are free in $WORK, about $need are needed."
	good "$gb GB free"
	missing=$(missing_packages | tr '\n' ' '); missing=${missing% }
	if [ -n "$missing" ]; then
		MISSING=$missing; warn "not installed yet: $missing"
	else
		MISSING=; good "the tools from your Linux are there"
		major=$(clang -dumpversion | cut -d. -f1)
		[ "$major" -ge 21 ] || stop "clang $major is too old: 21 or newer is needed." "Your Linux may have it as clang-21 and lld-21; the commands clang, ld.lld and llvm-ar have to be that version."
		good "clang $major"
	fi
	[ "$family" = arch ] || warn "this was made and tried on CachyOS (Arch) only; on another Linux the names of packages may differ"
}

install_packages() {
	[ -n "$MISSING" ] || return 0
	local command
	case $(family) in
	arch) command="sudo pacman -S --needed $MISSING" ;;
	debian) command="sudo apt-get install $MISSING" ;;
	fedora) command="sudo dnf install $MISSING" ;;
	*) stop "please install these with your package manager: $MISSING" "Then start this again." ;;
	esac
	say ""; say "These come from your Linux itself. The command is:"; say "    $command"
	agree "Run it now (it asks for your password)?" || stop "nothing was installed." "Run the command yourself, then start this again."
	$command || stop "the packages were not installed." "The lines above say why. On Arch, a full update first may help: sudo pacman -Syu"
	missing=$(missing_packages | tr '\n' ' '); [ -z "${missing% }" ] || stop "still not there: $missing"
	good "the tools from your Linux are there"
}

# ---- downloads -----------------------------------------------------------------------------------------------------
sha() { sha256sum < "$1" | cut -c1-64; }
fetch() {       # URL SHA256 FILE: downloaded once, gone on with after a stop, and checked
	local part=$3.part try
	[ ! -f "$3" ] || [ "$(sha "$3")" != "$2" ] || return 0
	mkdir -p "$(dirname "$3")"
	for try in 1 2 3 4 5; do
		# (416: the part is whole already)
		if curl -fL --connect-timeout 20 --speed-limit 1000 --speed-time 60 -C - -# -o "$part" "$1"; then break; fi
		[ ! -s "$part" ] || [ "$(sha "$part")" != "$2" ] || break
		[ "$try" -lt 5 ] || stop "could not download $1" "Is the internet connection there? Start this again: it goes on where it stopped."
		say "The download broke off; again in 5 seconds ($try of 5)"; sleep "${INSTALL_PAUSE:-5}"
	done
	if [ "$(sha "$part")" != "$2" ]; then
		rm -f "$part"; stop "what was downloaded is not the expected file, and was deleted: $1" "Start this again. If it happens twice, the file was changed where it comes from: please report it."
	fi
	mv "$part" "$3"
}
tools_env() {
	export THEOS=$WORK/theos RUSTUP_HOME=$WORK/rust/rustup CARGO_HOME=$WORK/rust/cargo PATH=$WORK/rust/cargo/bin:$WORK/tools:$PATH LLVM=${LLVM:-$(dirname "$(command -v ld64.lld || echo /usr/bin/x)")}
}
# the ready-made parts put in place, once for each file and each version of this repository
all_ready() { local p; for p in video turnip metal nativemetal; do "$PARTS" fits "$p" 2> /dev/null || return 1; done; }
ready_parts() {
	local said s
	[ -n "$READY" ] && ! all_ready || return 0
	title "The ready-made parts"
	said=$("$PARTS" use "$READY" 2>&1) || stop "$READY cannot be used: $said" "Get it again, or build everything yourself: ./install.sh"
	note "$said"
	# (built here before: these take their place)
	for s in video turnip libraries metal nativemetal small system recovery; do rm -f "$STATE/built-$s"; done
	if all_ready; then good "$(basename "$READY")"; else warn "$said"; say "What is left out is built here: that needs Rust and takes longer."; fi
}
get_tools() {
	title "Building tools, into $WORK"
	local dl=$WORK/downloads
	tools_env
	if [ ! -x "$WORK/tools/ipsw" ]; then
		say "ipsw, which opens Apple's file (45 MB)"
		fetch "$IPSWTOOL_URL" "$IPSWTOOL_SHA" "$dl/ipsw.tar.gz"; mkdir -p "$WORK/tools"; tar -xzf "$dl/ipsw.tar.gz" -C "$WORK/tools" ipsw
	fi
	good "ipsw"
	if all_ready; then
		good "ready-made parts (no Rust needed)"
	elif ! "$WORK/rust/cargo/bin/rustup" target list --toolchain "$RUST" --installed 2> /dev/null | grep -qx aarch64-apple-ios; then
		say "Rust $RUST (about 300 MB)"
		fetch "$RUSTUP_URL" "$RUSTUP_SHA" "$dl/rustup-init"; chmod +x "$dl/rustup-init"
		"$dl/rustup-init" -y -q --no-modify-path --profile minimal --default-toolchain "$RUST" --target aarch64-apple-ios >> "$LOG" 2>&1 || stop "Rust could not be installed." "See the end of $LOG"
	fi
	all_ready || good "Rust $RUST"
	# one of your own, linked or put here by hand (as the guide had it before there was this script): used as it is, never changed
	if [ ! -f "$WORK/theos/.install-done" ] && [ ! -f "$STATE/theos-begun" ] && { [ -e "$WORK/theos" ] || [ -L "$WORK/theos" ]; }; then
		[ -d "$WORK/theos/sdks/iPhoneOS16.5.sdk/usr/include" ] && [ -x "$WORK/theos/toolchain/linux/iphone/bin/ld" ] ||
			stop "$WORK/theos is your own, and has no toolchain or no iPhoneOS16.5.sdk." "It was left as it is. Add them, or take the folder (or the link) away: then this gets its own."
		good "theos (your own, left as it is)"
		return 0
	fi
	if [ ! -f "$WORK/theos/.install-done" ]; then
		touch "$STATE/theos-begun"
		say "theos: the iPhone linker and headers (about 500 MB)"
		[ -d "$WORK/theos/.git" ] || { mkdir -p "$WORK/theos"; git -C "$WORK/theos" init -q; git -C "$WORK/theos" remote add origin https://github.com/theos/theos.git; }
		{ git -C "$WORK/theos" fetch -q --depth 1 origin "$THEOS_REV" && git -C "$WORK/theos" -c advice.detachedHead=false checkout -q -f "$THEOS_REV"; } || stop "theos could not be downloaded." "Start this again."
		git -C "$WORK/theos" submodule -q update --init --recursive --depth 1 || stop "theos could not be downloaded whole." "Start this again."
		fetch "$TOOLCHAIN_URL" "$TOOLCHAIN_SHA" "$dl/toolchain.tar.xz"; mkdir -p "$WORK/theos/toolchain" "$WORK/theos/sdks"; tar -xJf "$dl/toolchain.tar.xz" -C "$WORK/theos/toolchain"
		if [ ! -d "$WORK/theos/sdks/iPhoneOS16.5.sdk/usr/include" ]; then
			rm -rf "${dl:?}/sdks"; git init -q "$dl/sdks"; git -C "$dl/sdks" remote add origin https://github.com/theos/sdks.git
			git -C "$dl/sdks" sparse-checkout set iPhoneOS16.5.sdk
			{ git -C "$dl/sdks" fetch -q --depth 1 --filter=blob:none origin "$SDKS_REV" && git -C "$dl/sdks" -c advice.detachedHead=false checkout -q "$SDKS_REV"; } || stop "the iPhone headers could not be downloaded." "Start this again."
			rm -rf "${WORK:?}/theos/sdks/iPhoneOS16.5.sdk"; mv "$dl/sdks/iPhoneOS16.5.sdk" "$WORK/theos/sdks/"; rm -rf "${dl:?}/sdks"
		fi
		"$WORK/theos/toolchain/linux/iphone/bin/ld" -v > /dev/null 2>&1 || stop "theos' linker does not run on this computer." "ldd $WORK/theos/toolchain/linux/iphone/bin/ld says which library is missing."
		touch "$WORK/theos/.install-done"
	fi
	good "theos"
}
get_ipsw() {
	[ ! -f "$WORK/ios27/BuildManifest.plist" ] || [ ! -f "$STATE/built-unpack" ] || return 0
	title "Apple's iOS 27.0 for the iPhone 11"
	if [ -n "$IPSW" ]; then
		[ -f "$IPSW" ] || stop "there is no file $IPSW"
		IPSW=$(realpath "$IPSW")
	else
		IPSW=$WORK/downloads/$IPSW_NAME
		if [ ! -f "$IPSW" ]; then
			say "It comes from Apple's own server: 10.7 GB. A stop is no harm, it goes on from there."
			agree "Download it now?" || stop "without it nothing can be built." "If you have it already: ./install.sh --ipsw FILE"
			fetch "$IPSW_URL" "$IPSW_SHA" "$IPSW"
			touch "$STATE/ipsw-checked"
		fi
	fi
	if [ ! "$STATE/ipsw-checked" -nt "$IPSW" ]; then
		say "Checking it (a minute)"
		[ "$(stat -c %s "$IPSW")" = "$IPSW_SIZE" ] && [ "$(sha "$IPSW")" = "$IPSW_SHA" ] || stop "$IPSW is not iOS 27.0 (24A437) for the iPhone 11, or is damaged." "It has to be exactly $IPSW_NAME. Delete it, or give another with --ipsw."
		touch "$STATE/ipsw-checked"
	fi
	good "$(basename "$IPSW")"
}

# ---- the phone, read only ------------------------------------------------------------------------------------------
ask_phone() { adb shell "$1" < /dev/null 2> /dev/null | tr -d '\r'; }
ask_root() { adb shell "su -c '$1'" < /dev/null 2> /dev/null | tr -d '\r'; }
check_phone() {         # in Android, the right one, with root; waits for the cable
	local state n device tries=0
	while :; do
		n=$(adb devices 2> /dev/null | awk 'NR > 1 && NF >= 2' | wc -l)
		[ "$n" -le 1 ] || stop "there is more than one phone on this computer." "Leave only the OnePlus Ace 5 connected."
		state=$(adb get-state 2> /dev/null | tr -d '\r') || true
		[ "$state" != device ] || break
		[ "$tries" -lt "${INSTALL_PHONE_TRIES:-20}" ] || stop "the phone did not appear." "Try another cable or USB port, then start this again."
		tries=$((tries + 1))
		say ""; say "The phone is not there yet. Please:"
		say "  1. start Android on it and unlock it"
		say "  2. Settings > Developer options > USB debugging: on"
		say "  3. connect the cable, and allow this computer on the phone's screen"
		printf 'Then press Enter. '; read -r _ || stop "no phone."
	done
	device=$(ask_phone 'getprop ro.product.device')
	[ "$device" = OP5D2BL1 ] || stop "this phone is not a OnePlus Ace 5 with the Snapdragon 8 Gen 3 (it says ${device:-nothing}, not OP5D2BL1)." "Nothing was done to it. This must not be used on any other phone."
	[ "$(ask_phone 'getprop sys.boot_completed')" = 1 ] || stop "Android has not finished starting." "Wait a minute, then start this again."
	[ "$(ask_root 'id -u')" = 0 ] || stop "there is no root for the shell." "In KernelSU or Magisk, allow it for \"Shell\", then start this again."
	good "OnePlus Ace 5 ($(ask_phone 'getprop ro.product.model')), Android, root"
}
phone_files() {
	local tables=$R/drivers/board/own_imx906.h
	# (a copy of ours that was deleted: made anew)
	if [ -f "$STATE/phone-files" ] && [ ! -d "$WORK/phone-files" ]; then rm -f "$STATE/phone-files" "$STATE/phone-files-begun" "$STATE/built-phone"; fi
	# (made by an older version, without the photographs' settings: made again out of the same files)
	if [ -f "$tables" ] && ! grep -q imx906_8192x6144 "$tables"; then rm -f "$STATE/built-phone"; fi
	[ ! -f "$STATE/built-phone" ] || return 0
	# (what is made out of them is made again: the slot, the tables in the kernel, the firmware in the images)
	rm -f "$STATE/built-kernel" "$STATE/built-small" "$STATE/built-recovery"
	title "Your phone's own files"
	if [ -z "$PHONE_FILES" ]; then
		PHONE_FILES=$WORK/phone-files
		if [ ! -f "$STATE/phone-files" ]; then
			say "The firmware of the sound, Wi-Fi, cameras and sensors is copied off your phone. Nothing on it is changed, and its IMEI is not read."
			check_phone
			# (what a stop left half: made by us, and only then)
			[ ! -e "$PHONE_FILES" ] || { [ -f "$STATE/phone-files-begun" ] || stop "$PHONE_FILES is there already." "If you copied it earlier: ./install.sh --phone-files $PHONE_FILES"; rm -rf "${WORK:?}/phone-files"; }
			touch "$STATE/phone-files-begun"
			"$R/tools/giuliac/pull-phone.sh" "$PHONE_FILES" 2>&1 | tee -a "$LOG" | sed 's/^/  /' || stop "the files did not come over whole." "Leave the phone unlocked and connected, then start this again."
			touch "$STATE/phone-files"
			say "You can unplug the phone now, until the build is done."
		fi
	fi
	[ -d "$PHONE_FILES/odm" ] || stop "$PHONE_FILES is not what tools/giuliac/pull-phone.sh makes."
	PHONE_FILES=$(realpath "$PHONE_FILES")
	good "$PHONE_FILES"
}

# ---- the build -----------------------------------------------------------------------------------------------------
label() {
	case $1 in
	check) echo "Checking the tools" ;; links) echo "Getting ready" ;; phone) echo "Putting your phone's files in place" ;; unpack) echo "Unpacking iOS (25 GB)" ;;
	identity) echo "A serial number of your phone's own" ;; wifi) echo "Wi-Fi" ;; video) echo "Video and screen recording" ;; turnip) echo "Graphics driver" ;;
	kernel) echo "The kernel" ;; libraries) echo "The parts that fit iOS to the phone" ;; metal) echo "Apple's graphics on the driver" ;; nativemetal) echo "Faster graphics" ;;
	small) echo "The start image" ;; system) echo "iOS's system image (5.6 GB)" ;; uefi) echo "The phone's start-up firmware" ;; loader) echo "The boot loader" ;;
	recovery) echo "The Recovery image" ;; *) echo "$1" ;;
	esac
}
build() {
	title "Building"
	local version steps s n=0 total began t
	tools_env
	version=$(git -C "$R" rev-parse HEAD 2> /dev/null || echo none)
	# a newer version of this repository: every step again (they keep what has not changed)
	if [ -f "$STATE/version" ] && [ "$(cat "$STATE/version")" != "$version" ]; then
		say "This repository has changed since the last build: the steps run again."
		for s in "$STATE"/built-*; do case $s in */built-unpack|*/built-phone) ;; *) rm -f "$s" ;; esac; done
	fi
	echo "$version" > "$STATE/version"
	steps=$(sed -n 's/^STEPS="\(.*\)"$/\1/p' "$BUILD"); total=$(wc -w <<< "$steps")
	[ "$total" -gt 0 ] || stop "$BUILD names no steps."
	if all_ready; then say "$total steps, some of them ready-made. You can stop with Ctrl+C and start again."
	else say "$total steps. The first time took 25 minutes on a fast computer with 16 cores, and takes hours on a small one. You can stop with Ctrl+C and start again."; fi
	for s in $steps; do
		n=$((n + 1))
		if [ -f "$STATE/built-$s" ]; then printf '  %2d/%d  %-44s done before\n' "$n" "$total" "$(label "$s")"; continue; fi
		printf '  %2d/%d  %-44s ' "$n" "$total" "$(label "$s")"; note "build: $s"
		began=$(date +%s)
		if ! IPSW=$IPSW PHONE_PULL=$PHONE_FILES ONLY=$s "$BUILD" >> "$LOG" 2>&1 < /dev/null; then
			echo "FAILED"; say ""; say "The last lines:"; tail -n 12 "$WORK/logs/build-$s.log" 2> /dev/null | cut -c1-200 | sed 's/^/    /'
			stop "\"$(label "$s")\" did not work." "Its whole log: $WORK/logs/build-$s.log" "Start this again to go on from here. If it stays, please report it with the end of that log (look through it first)."
		fi
		t=$(($(date +%s) - began)); touch "$STATE/built-$s"; note "build: $s took $t s"
		if [ "$t" -ge 60 ]; then echo "$((t / 60)) min $((t % 60)) s"; else echo "$t s"; fi
	done
	for s in out/system27.apfs out/ios-recovery.img ios27/root26-darwin.apfs out/loader-quiet.img; do [ -s "$WORK/$s" ] || stop "the build is through, but there is no $WORK/$s" "Please report this."; done
	good "everything is built, in $WORK/out"
}

# ---- onto the phone ------------------------------------------------------------------------------------------------
battery() {
	local level; level=$(ask_phone 'dumpsys battery' | sed -n 's/^ *level: *//p' | head -1)
	[ "${level:-0}" -ge 40 ] || stop "the phone's battery is at ${level:-an unknown level} %." "Charge it to 40 % or more first."
	good "battery at $level %"
}
install_system() {
	local status size free
	title "Onto the phone, 1 of 3: iOS's system"
	check_phone; battery
	status=$(ask_root 'gsi_tool status' | sed -n 1p)
	if [ "$status" = installed ]; then
		say "iOS (or another Android test system) is on this phone's storage already."
		if IOS_HYPER_DEVICE=OP5D2BL1 python3 "$R/tools/ios-hyper/phone/update-system.py" "$WORK/out/system27.apfs" --compare >> "$LOG" 2>&1; then good "it is this very version"; return 0; fi
		say "Its system part can be replaced with the new one. Your iOS apps, photos and settings stay."
		confirm UPDATE || stop "nothing was written."
		IOS_HYPER_DEVICE=OP5D2BL1 python3 "$R/tools/ios-hyper/phone/update-system.py" "$WORK/out/system27.apfs" --write 2>&1 | tee -a "$LOG" || stop "the update did not go through." "The lines above say what was done and what was not."
		good "iOS's system is updated"; return 0
	fi
	free=$(ask_root 'df -k /data' | awk 'NR == 2 {print int($4 / 1048576)}')
	say "iOS gets a part of your phone's free space, as one file in Android. Android and your data stay as they are."
	say "How much? 64, 128 or 256 GB. It cannot be changed later without deleting iOS. Free now: ${free:-?} GB (16 GB have to stay free)."
	printf 'GB [64]: '; read -r size || true; size=${size:-64}
	case $size in 64|128|256) ;; *) stop "64, 128 or 256, not \"$size\"." ;; esac
	[ "${free:-0}" -ge $((size + 16)) ] || stop "only ${free:-?} GB are free, $((size + 16)) are needed for that."
	say ""; say "${B}This writes to your phone:${N} a file of $size GB in Android's storage. It takes about 10 minutes, and the phone may restart by itself."
	say "It can be undone (that deletes iOS): adb shell su -c 'gsi_tool wipe'"
	confirm INSTALL || stop "nothing was written."
	IOS_HYPER_DEVICE=OP5D2BL1 "$R/tools/ios-hyper/phone/install-system.sh" "$WORK/out/system27.apfs" "$size" 2>&1 | tee -a "$LOG" || stop "it did not go through." "When the phone is back in Android: IOS_HYPER_DEVICE=OP5D2BL1 $R/tools/ios-hyper/phone/install-system.sh --finish"
	good "iOS's system is on the phone"
}
start_ios() {
	local a pid
	title "${1:-Starting iOS from this computer}"
	say "The phone restarts into iOS, for an hour. This start changes nothing in Android: an ordinary restart is Android again."
	say "It takes about two minutes. The first start shows the Apple logo for longer. Leave the cable in."
	say "Mobile data stays off until you turn it on in iOS (Settings > Cellular)."
	printf 'Press Enter to start. '; read -r _ || true
	(cd "$WORK" && exec ./start-ios.sh first 3600) > "$WORK/logs/start-first.txt" 2>&1 < /dev/null 9>&- & pid=$!      # (9: the lock is not iOS's to hold)
	printf 'Do you see iOS on the phone? [y/N] '; read -r a || true; note "iOS seen: ${a:-nothing}"
	case $a in y|Y|yes|Yes) good "iOS runs"; disown "$pid"; touch "$STATE/ios-seen"; return 0 ;; esac
	tail -n 6 "$WORK/logs/start-first.txt" | cut -c1-200 | sed 's/^/    /'
	stop "iOS did not come up." "Hold Power and Volume Up for about 15 seconds: the phone starts Android." "Then try once more: ./install.sh start" "If it stays so, please report it with the end of $WORK/logs/start-first.txt"
}
install_recovery() {
	title "Onto the phone, 3 of 3: starting without a computer"
	say "So far iOS starts from this computer alone. It can go into the phone's Recovery: \"Restart to Recovery\" is iOS then, an ordinary restart stays Android."
	say "Your phone's own Recovery is copied to $WORK/out/phone-backup first. Keep that copy: it is the way back."
	agree_phone "Do that now?" || { say "Left as it is. Later: ./install.sh phone"; return 0; }
	if [ "$(adb get-state 2> /dev/null | tr -d '\r')" != device ]; then
		say "The phone has to be in Android again. iOS is ended cleanly first."
		(cd "$WORK" && ./restart-direct.sh) >> "$LOG" 2>&1 || true
		[ -z "$(timeout 5 fastboot devices 2> /dev/null)" ] || timeout 10 fastboot reboot >> "$LOG" 2>&1 || true
		say "Wait until Android is there and unlock it."
	fi
	check_phone; battery
	say ""; say "${B}This writes to your phone:${N} its Recovery partition, and nothing else."
	confirm RECOVERY || { say "Nothing was written. Later: ./install.sh phone"; return 0; }
	"$R/tools/giuliac/write-recovery.sh" "$WORK/out/ios-recovery.img" 2>&1 | tee -a "$LOG" || stop "Recovery was not written." "The line above says why, and what to do before you restart."
	good "done. Start iOS: hold the power button in Android, Restart, Recovery"
}
agree_phone() { local a=; printf '%s [y/N] ' "$1"; read -r a || true; note "asked: $1 -> ${a:-nothing}"; case $a in y|Y|yes|Yes) return 0 ;; *) return 1 ;; esac; }
phone() {
	[ -f "$STATE/built-recovery" ] && [ -s "$WORK/out/system27.apfs" ] || stop "nothing is built yet." "First: ./install.sh build"
	title "Before anything is written"
	say "This is an early alpha, tried on one phone. Please know:"
	say "  - Do not rely on iOS here for emergency calls: they were never tested."
	say "  - It runs hot, and there is no secure passcode. Keep banking in Android."
	say "  - Back up what matters on the phone now. You do this at your own risk."
	agree_phone "Have you backed up, and do you want to go on?" || stop "nothing was written." "When you are ready: ./install.sh phone"
	install_system
	[ -f "$STATE/ios-seen" ] || start_ios "Onto the phone, 2 of 3: the first start, from this computer"
	install_recovery
	title "Done"
	say "What works, what does not, and the way back: $R/Documentation/giuliac-guide.md"
	say "Never share the files in $WORK: they hold Apple's, OnePlus's and Qualcomm's files and your phone's identity."
}

# ---- ---------------------------------------------------------------------------------------------------------------
while [ $# -gt 0 ]; do
	case $1 in
	check|build|phone|start|all) COMMAND=$1 ;;
	--ipsw|--phone-files|--region|--ready) [ $# -ge 2 ] || stop "$1 needs something after it."; case $1 in --ipsw) IPSW=$2 ;; --ready) READY=$2 ;; --phone-files) PHONE_FILES=$2 ;; *) REGION=$2 ;; esac; shift ;;
	--yes) YES=1 ;;
	-h|--help|help) usage; exit 0 ;;
	*) usage >&2; stop "\"$1\" is nothing this knows." ;;
	esac
	shift
done
case $REGION in b0c|b0i|b0e|b0a) ;; *) stop "the region is b0c, b0i, b0e or b0a, not \"$REGION\"." ;; esac
[ -z "$READY" ] || { READY=$(realpath -m "$READY"); [ -f "$READY" ] || stop "there is no file $READY"; NEED_GB=${INSTALL_NEED_GB:-70}; }
[ -z "$IPSW" ] || IPSW=$(realpath -m "$IPSW"); [ -z "$PHONE_FILES" ] || PHONE_FILES=$(realpath -m "$PHONE_FILES")
printf '%siOS 27 on the OnePlus Ace 5%s: an early alpha, for the PKG110 (Snapdragon 8 Gen 3) only\n' "$B" "$N"
check_computer
if [ "$COMMAND" = check ]; then
	[ -z "$MISSING" ] || { say ""; say "Missing packages are installed by ./install.sh, after it has asked."; exit 1; }
	say ""; say "This computer is ready. Next: ./install.sh"; exit 0
fi
# one at a time
exec 9> "$STATE/lock"; flock -n 9 2> /dev/null || ! command -v flock > /dev/null || stop "this is running already, in another window."
install_packages
[ -z "$MISSING" ] || [ "$(clang -dumpversion | cut -d. -f1)" -ge 21 ] || stop "clang is too old: 21 or newer is needed."
case $COMMAND in
all|build)
	ready_parts; get_tools; phone_files; get_ipsw; build
	[ "$COMMAND" = all ] || { say ""; say "Next, onto the phone: ./install.sh phone"; exit 0; }
	phone ;;
phone) tools_env; phone ;;
start) [ -f "$STATE/built-recovery" ] || stop "nothing is built yet." "First: ./install.sh build"; start_ios ;;
esac
