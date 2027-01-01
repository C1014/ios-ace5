#!/bin/bash
# tools/giuliac/ready-parts.sh: the parts of the build that are the same for every phone and may be handed out, made once and used by everybody: with
# them nobody needs Rust, Mesa or FFmpeg's sources. Each is open source, and nothing of Apple's, OnePlus's, Qualcomm's or of a phone is in it.
#
#   ready-parts.sh make OUT.tar.zst   from a finished build in this checkout's folder (WORK)
#   ready-parts.sh use FILE           checks FILE and puts its parts where the build looks for them
#   ready-parts.sh fits PART          0 if PART is in place and belongs to this checkout's sources
#   ready-parts.sh inputs             what each part depends on, as hashes
#
# PARTS: video (FFmpeg's and openh264's static libraries), turnip, metal, nativemetal: build-all.sh's steps of these names.
# NOT among them, and made on everybody's own computer: the kernel (GPL-2.0-only Wi-Fi code in Apple's APSL kernel, and the phone's own tables), the
# UEFI (the phone makers' binaries are in it), the small image and the system (Apple's files).
#
# MAKE IT IN A FOLDER WITH A NEUTRAL PATH: compilers write the path into what they build. "make" refuses parts with somebody's home in them:
#   unshare -Urm sh -c 'mount --bind WORK /mnt && exec unshare -U --map-user='$(id -u)' --map-group='$(id -g)' env HOME=/mnt/home ... \
#       /mnt/ios-ace5/tools/giuliac/build-all.sh'          (with THEOS, RUSTUP_HOME, CARGO_HOME and PATH under /mnt too)
set -euo pipefail
R=$(cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")/../.." && pwd); WORK=${WORK:-$(cd "$R/.." && pwd)}
PARTS="video turnip metal nativemetal"; PLACED=$WORK/.ready-parts
die() { printf 'ready-parts.sh: %s\n' "$*" >&2; exit 1; }

TEMPORARY=; trap '[ -z "$TEMPORARY" ] || rm -rf "$TEMPORARY" "$TEMPORARY.sums"' EXIT

files() {       # PART: its files and folders under WORK
	case $1 in
	video) echo external/ffmpeg/prefix external/openh264/prefix ;;
	turnip) echo ios27/obj/libvulkan_freedreno.dylib ;;
	metal) echo ios27/obj/HakiosMetal ;;
	nativemetal) echo ios27/obj/libhakios-nativemetal.dylib ;;
	*) die "no part $1" ;;
	esac
}
sources() {     # PART: what of this repository it is made from (the outside projects are named there, each at one commit)
	local all="external/lib.sh darwin/userland/env.sh build.config.common build.config.darwin27 arch/arm64/tools/pacstrip.c"
	case $1 in
	video) echo "$all external/ffmpeg external/openh264" ;;
	turnip) echo "$all external/turnip" ;;
	metal) echo "$all external/turnip external/metal2vulkan darwin/userland/metal27.sh components/metal" ;;
	nativemetal) echo "$all external/turnip external/nativemetal" ;;
	esac
}
input() {       # PART: one hash of those files as they are now (the plug-in's own build writes its tests' fixtures: left out)
	# shellcheck disable=SC2046
	(cd "$R" && git ls-files -z -- $(sources "$1") ':!components/metal/plugin/tests' | LC_ALL=C sort -z | xargs -0 sha256sum) | sha256sum | cut -c1-64
}
inputs() { local p; for p in $PARTS; do echo "$p $(input "$p")"; done; }

make_parts() {
	local out=$1 t p f bad
	out=$(realpath -m "$out"); t=$(mktemp -d "$WORK/.parts.XXXXXX"); TEMPORARY=$t
	for p in $PARTS; do for f in $(files "$p"); do
		[ -e "$WORK/$f" ] || die "$WORK/$f is not built"
		mkdir -p "$t/parts/$(dirname "$f")"; cp -a "$WORK/$f" "$t/parts/$(dirname "$f")/"
	done; done
	# (nothing but the libraries and headers)
	rm -rf "$t/parts/external/ffmpeg/prefix/share" "$t/parts/external/ffmpeg/prefix/lib/pkgconfig"
	# (an iPhone's own /private/var/root and the /Users/Shared in AdrenoMetal's source are nobody's)
	bad=$(grep -roaE '(/private/var)?/root/|/(home|Users)/[A-Za-z0-9._-]+/' "$t/parts" | grep -avE ':(/private/var/root/|/Users/Shared/)$' | cut -d: -f1 | sort -u || true)
	[ "$(id -un)" = root ] || bad="$bad$(grep -rlaiF -- "$(id -un)" "$t/parts" || true)"
	[ -z "$bad" ] || die "a path or the name of somebody's computer is in: ${bad//$t\/parts\//}" "(build in a neutral folder: see above)"
	licences "$t"
	inputs > "$t/INPUTS"
	echo "ios-ace5 $(git -C "$R" rev-parse HEAD)" > "$t/VERSION"
	(cd "$t" && find . -type f ! -name SHA256SUMS -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) > "$t.sums"; mv "$t.sums" "$t/SHA256SUMS"
	(cd "$t" && tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 -cf - INPUTS LICENCES SHA256SUMS SOURCES.txt VERSION parts) | zstd -q -19 -T0 -f -o "$out"
	echo "$out: $(stat -c %s "$out") bytes, SHA-256 $(sha256sum < "$out" | cut -c1-64)"
}
licences() {    # where the sources of each part are, and its licence
	local t=$1 E=$WORK/external d n f; mkdir -p "$t/LICENCES"
	cat > "$t/SOURCES.txt" <<'S'
What is in parts/, where its source is, and its licence. Each is built by the script named, in https://github.com/C1014/ios-ace5 (at the commit in VERSION),
from the project at the commit that script names, with the patch beside it. To change a part: change its source, and run that script.

video        external/ffmpeg/build.sh        FFmpeg n7.1 (H.264 and HEVC decoders): LGPL-2.1-or-later, static libraries
             external/openh264/build.sh      Cisco's openh264 v2.7.0: BSD-2-Clause
turnip       external/turnip/build.sh        Mesa's Turnip: MIT; UniXNU/Adreno740: MIT
metal        external/metal2vulkan/build.sh  metal2vulkan: GPL-2.0-or-later / LGPL-3.0-or-later; UniXNU/AdrenoMetal: MIT; Rust crates (Cargo.lock)
             darwin/userland/metal27.sh      the Metal plug-in, components/metal; Mesa's compiler: MIT
nativemetal  external/nativemetal/build.sh   UniXNU/NativeMetal: BSD-2-Clause-Patent; UniXNU/Adreno740: MIT; Mesa's compiler: MIT; Rust crates
S
	for d in "$E"/ffmpeg/src "$E"/openh264/src "$E"/turnip/mesa "$E"/turnip/Adreno740 "$E"/m2v/AdrenoMetal "$E"/m2v/metal2vulkan "$E"/nativemetal/src; do
		[ -d "$d" ] || die "no $d: the licences are taken from the sources"
		n=$(realpath --relative-to="$E" "$d" | tr / -)
		find "$d" -maxdepth 2 \( -iname 'LICEN[CS]E*' -o -iname 'COPYING*' -o -name 'NOTICE*' -o -name 'license.rst' \) -type f | while read -r f; do cp "$f" "$t/LICENCES/$n-$(basename "$f")"; done
		[ ! -d "$d/licenses" ] || cp -r "$d/licenses" "$t/LICENCES/$n-licenses"
		ls "$t/LICENCES/$n"* > /dev/null 2>&1 || echo "$n: no licence file in its sources; see NOTICE.md" >> "$t/SOURCES.txt"
	done
	# the Rust crates that were fetched for them
	[ ! -d "$WORK/rust/cargo/registry/src" ] || find "$WORK"/rust/cargo/registry/src -mindepth 3 -maxdepth 3 \( -iname 'LICEN[CS]E*' -o -iname 'COPYING*' \) -type f 2> /dev/null | LC_ALL=C sort | while read -r f; do
		mkdir -p "$t/LICENCES/crates"; cp "$f" "$t/LICENCES/crates/$(basename "$(dirname "$f")")-$(basename "$f")"
	done
	chmod -R u=rwX,go=rX "$t"
}

use_parts() {
	local file=$1 t p f left=
	[ -f "$file" ] || die "there is no file $file"
	# (names first: nothing may land outside the folder, and no links)
	tar -I zstd -tvf "$file" > /dev/null 2>&1 || die "$file is not a whole package of parts"
	! tar -I zstd -tvf "$file" | grep -qvE '^[-d]' || die "$file holds links or devices"
	! tar -I zstd -tf "$file" | grep -qvE '^(INPUTS|LICENCES|SHA256SUMS|SOURCES\.txt|VERSION|parts)(/|$)|^$' || die "$file holds something else than parts"
	! tar -I zstd -tf "$file" | grep -qE '(^|/)\.\.(/|$)' || die "$file holds a path that leads outside"
	t=$(mktemp -d "$WORK/.parts.XXXXXX"); TEMPORARY=$t
	tar -I zstd -xf "$file" --no-same-owner -C "$t"
	(cd "$t" && sha256sum -c --quiet SHA256SUMS > /dev/null 2>&1) || die "$file is damaged"
	[ "$(find "$t" -type f ! -path "$t/SHA256SUMS" | wc -l)" = "$(wc -l < "$t/SHA256SUMS")" ] || die "$file holds files its list does not name"
	: > "$PLACED.new"
	for p in $PARTS; do
		if [ "$(awk -v p="$p" '$1 == p {print $2}' "$t/INPUTS")" != "$(input "$p")" ]; then left="$left $p"; continue; fi
		for f in $(files "$p"); do
			[ -e "$t/parts/$f" ] || die "$file has no $f"
			mkdir -p "$WORK/$(dirname "$f")"; rm -rf "${WORK:?}/$f"; cp -a "$t/parts/$f" "$WORK/$f"
			# (now, so that it is not older than the sources it was made from: build-images.sh looks)
			find "$WORK/$f" -type f -exec touch {} +
			find "$WORK/$f" -type f -exec sha256sum {} + | sed "s#  $WORK/#  #; s#^#$p $(input "$p") #" >> "$PLACED.new"
		done
	done
	mkdir -p "$WORK/LICENCES-ready-parts"; cp -r "$t/LICENCES" "$t/SOURCES.txt" "$WORK/LICENCES-ready-parts/"
	mv "$PLACED.new" "$PLACED"
	if [ -n "$left" ]; then echo "made for other sources than these, and left out:$left"; fi
	[ -s "$PLACED" ] || die "no part of $file belongs to this version of ios-ace5"
	echo "in place: $(awk '{print $1}' "$PLACED" | uniq | tr '\n' ' ')"
}
fits() {        # in place, unchanged, and of these sources
	[ -s "$PLACED" ] && grep -q "^$1 " "$PLACED" && ! awk -v p="$1" '$1 == p {print $2}' "$PLACED" | grep -qvx "$(input "$1")" &&
		(cd "$WORK" && sed -n "s/^$1 [0-9a-f]* //p" "$PLACED" | sha256sum -c --quiet > /dev/null 2>&1)
}

case ${1:-} in
make) [ $# = 2 ] || die "usage: ready-parts.sh make OUT.tar.zst"; make_parts "$2" ;;
use) [ $# = 2 ] || die "usage: ready-parts.sh use FILE"; use_parts "$2" ;;
fits) [ $# = 2 ] || die "usage: ready-parts.sh fits PART"; fits "$2" ;;
inputs) inputs ;;
*) sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
esac
