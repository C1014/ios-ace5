#!/bin/bash
# patcher.sh: iOS 27 on YOUR OnePlus Ace 5 (PKG110), the short way. You bring Apple's iOS file (or let it be downloaded from Apple); this patches it for
# your phone with parts that are ready-made, and puts it on the phone, one question at a time. Start here:
#
#   ./patcher.sh            everything; run it again after a stop, and it goes on where it was
#   ./patcher.sh check      only looks at this computer
#   ./patcher.sh build      everything up to the finished images: the phone is only read, once
#   ./patcher.sh phone      the finished images onto the phone: asks before each thing it writes
#   ./patcher.sh start      starts iOS from this computer
#
#   --ready FILE            the package of ready-made parts, if it does not find it by itself
#   --ipsw FILE, --phone-files DIR, --region R, --yes: as install.sh has them
#
# It is install.sh with less to build: that one makes every part itself. What comes out is for your own phone, and not to be passed on: it holds Apple's,
# OnePlus's and Qualcomm's files. Share this repository and the ready-made parts instead.
set -euo pipefail
R=$(cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")" && pwd); WORK=$(cd "$R/.." && pwd); PARTS=$R/tools/giuliac/ready-parts.sh
IPSW_NAME=$(sed -n 's/^IPSW_NAME=//p' "$R/install.sh"); IPSW_SIZE=$(sed -n 's/^IPSW_SIZE=.*:-\([0-9]*\)}$/\1/p' "$R/install.sh"); IPSW_SIZE=${INSTALL_IPSW_SIZE:-$IPSW_SIZE}
if [ -t 1 ]; then B=$'\e[1m' N=$'\e[0m' E=$'\e[31m'; else B= N= E=; fi
title() { printf '\n%s== %s ==%s\n' "$B" "$*" "$N"; }
say() { printf '%s\n' "$*"; }
stop() { printf '\n%sStopped:%s %s\n' "$E" "$N" "$1" >&2; shift; for l; do printf '  %s\n' "$l" >&2; done; exit 1; }

COMMAND=all READY= IPSW= REST=()
while [ $# -gt 0 ]; do
	case $1 in
	check|build|phone|start|all) COMMAND=$1 ;;
	--ready|--ipsw) [ $# -ge 2 ] || stop "$1 needs a file after it."; [ "$1" = --ipsw ] && IPSW=$2 || READY=$2; shift ;;
	--phone-files|--region) [ $# -ge 2 ] || stop "$1 needs something after it."; REST+=("$1" "$2"); shift ;;
	--yes) REST+=("$1") ;;
	-h|--help|help) sed -n '2,17p' "$R/patcher.sh" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) stop "\"$1\" is nothing this knows." "./patcher.sh --help says what there is." ;;
	esac
	shift
done
case $COMMAND in check|phone|start) exec "$R/install.sh" "$COMMAND" ${REST[@]+"${REST[@]}"} ;; esac

title "iOS 27 on your OnePlus Ace 5"
say "  1. Your phone's own files are copied off it (it is only read)."
say "  2. You choose Apple's iOS file, or it is downloaded from Apple (10.7 GB)."
say "  3. It is patched for your phone, on this computer."
[ "$COMMAND" = build ] || say "  4. It goes onto the phone. You type a word before each thing that is written. Android and your data stay."

# ---- the ready-made parts: given, beside this, or downloaded ---------------------------------------------------------
sha() { sha256sum < "$1" | cut -c1-64; }
find_ready() {
	local name sum url d
	all=1; for d in video turnip metal nativemetal; do "$PARTS" fits "$d" 2> /dev/null || all=; done
	[ -z "$all" ] || return 0
	if [ -n "$READY" ]; then [ -f "$READY" ] || stop "there is no file $READY"; READY=$(realpath "$READY"); return 0; fi
	read -r name sum url < <(grep -vE '^(#|$)' "$R/tools/giuliac/ready-parts.txt") || true
	[ -n "${name:-}" ] || stop "this version names no package of ready-made parts." "Give one with --ready FILE, or build everything yourself: ./install.sh"
	for d in "$WORK" "$WORK/downloads" "$R" "$HOME/Downloads"; do
		[ -f "$d/$name" ] || continue
		[ "$(sha "$d/$name")" = "$sum" ] && { READY=$d/$name; return 0; }
		say "$d/$name is not the one that belongs to this version: left alone."
	done
	[ "${url:--}" != - ] || stop "the package of ready-made parts is not here: $name" "Put it into $WORK, or give it with --ready FILE." "Without it: ./install.sh builds everything itself (25 minutes on a fast computer, hours on a small one)."
	title "The ready-made parts"
	mkdir -p "$WORK/downloads"; curl -fL --connect-timeout 20 -C - -# -o "$WORK/downloads/$name.part" "$url" || stop "could not download $url" "Start this again: it goes on where it stopped."
	[ "$(sha "$WORK/downloads/$name.part")" = "$sum" ] || { rm -f "$WORK/downloads/$name.part"; stop "what was downloaded is not the expected file, and was deleted." "Start this again. If it happens twice, please report it."; }
	mv "$WORK/downloads/$name.part" "$WORK/downloads/$name"; READY=$WORK/downloads/$name
}

# ---- Apple's file ----------------------------------------------------------------------------------------------------
looks_right() { [ -f "$1" ] && [ "$(stat -c %s "$1")" = "$IPSW_SIZE" ]; }     # (install.sh checks its SHA-256)
choose_ipsw() {
	local found= d a
	[ -z "$IPSW" ] || return 0
	[ ! -f "$WORK/.install/built-unpack" ] || [ ! -f "$WORK/ios27/BuildManifest.plist" ] || return 0        # (unpacked already)
	for d in "$WORK/downloads" "$WORK" "$HOME/Downloads" "$HOME"; do looks_right "$d/$IPSW_NAME" && { found=$d/$IPSW_NAME; break; }; done
	title "Apple's iOS file"
	say "It has to be exactly iOS 27.0 (24A437) for the iPhone 11: $IPSW_NAME"
	if [ -n "$found" ]; then say "Found: $found"; printf 'Press Enter to use it, or type the path of another: '
	else printf 'Type the path of the file (or drag it into this window), or press Enter to download it from Apple: '; fi
	while :; do
		IFS= read -r a || { [ -n "$found" ] || stop "no file was chosen."; a=; }
		# (as a file manager drops it: quoted, or with file:// before it)
		a=${a#"${a%%[![:space:]]*}"}; a=${a%"${a##*[![:space:]]}"}
		case $a in \'*\') a=${a#\'}; a=${a%\'} ;; \"*\") a=${a#\"}; a=${a%\"} ;; esac
		a=${a#file://}; a=${a//\\ / }; case $a in "~/"*) a=$HOME/${a#"~/"} ;; esac
		[ -n "$a" ] || { IPSW=$found; return 0; }
		if looks_right "$a"; then IPSW=$(realpath "$a"); return 0; fi
		if [ -f "$a" ]; then say "That is another file: it has $(stat -c %s "$a") bytes, not $IPSW_SIZE."; else say "There is no file $a"; fi
		printf 'The path (Enter: %s): ' "$([ -n "$found" ] && echo "the one found" || echo "download it from Apple")"
	done
}

find_ready; choose_ipsw
GIVE=(); [ -z "$READY" ] || GIVE+=(--ready "$READY"); [ -z "$IPSW" ] || GIVE+=(--ipsw "$IPSW")
"$R/install.sh" build ${GIVE[@]+"${GIVE[@]}"} ${REST[@]+"${REST[@]}"}
"$R/tools/giuliac/make-flashable.sh" > /dev/null && say "A zip for your phone's root app, should an Android update ever replace Recovery: $WORK/out/ios-recovery-flashable.zip"
[ "$COMMAND" = all ] || exit 0
exec "$R/install.sh" phone ${REST[@]+"${REST[@]}"}
