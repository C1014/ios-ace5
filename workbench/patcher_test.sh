#!/bin/bash
# patcher_test.sh: tools/giuliac/ready-parts.sh and patcher.sh, in a checkout that is made up (no network, no phone): a package goes round whole, a damaged,
# foreign or outdated one is refused, no path of a computer's gets into one; and the patcher asks for Apple's file, and writes nothing by itself.
set -uo pipefail
R=$(cd "$(dirname "$0")/.." && pwd); BASE=$(mktemp -d) || exit 1; trap 'rm -rf "${BASE:?}"' EXIT
checks=0 failed=0
ok() { checks=$((checks + 1)); if ! eval "$2"; then failed=$((failed + 1)); echo "patcher_test: NOT: $1"; sed 's/^/    | /' "$T/said" | tail -n 8; fi; }
said() { grep -q -- "$1" "$T/said"; }

repo() {        # $T/NAME/ios-ace5: a checkout with the files the parts depend on
	local w=$T/$1 r=$T/$1/ios-ace5 f
	mkdir -p "$r"/{external/{ffmpeg,openh264,turnip,metal2vulkan,nativemetal},darwin/userland,arch/arm64/tools,components/metal/plugin/tests,tools/giuliac} "$w/ios27/obj"
	for f in external/{lib.sh,ffmpeg/build.sh,openh264/build.sh,turnip/build.sh,metal2vulkan/build.sh,nativemetal/build.sh} darwin/userland/{env.sh,metal27.sh} build.config.{common,darwin27} \
		arch/arm64/tools/pacstrip.c components/metal/core.c components/metal/plugin/tests/fixture; do echo "source of $f" > "$r/$f"; done
	cp "$R"/tools/giuliac/ready-parts.sh "$r/tools/giuliac/"
	git -C "$r" init -q; git -C "$r" add -A; git -C "$r" -c user.name=t -c user.email=t@t commit -qm t
}
outputs() {     # what a finished build has
	local w=$T/$1 d
	mkdir -p "$w"/external/{ffmpeg,openh264}/prefix/{lib,include}
	echo avcodec > "$w/external/ffmpeg/prefix/lib/libavcodec.a"; echo h264 > "$w/external/openh264/prefix/lib/libopenh264.a"; echo h > "$w/external/ffmpeg/prefix/include/a.h"
	echo vk > "$w/ios27/obj/libvulkan_freedreno.dylib"; echo mtl > "$w/ios27/obj/HakiosMetal"; echo nm > "$w/ios27/obj/libhakios-nativemetal.dylib"; echo secret > "$w/ios27/obj/other"
	for d in ffmpeg/src openh264/src turnip/mesa turnip/Adreno740 m2v/AdrenoMetal m2v/metal2vulkan nativemetal/src; do mkdir -p "$w/external/$d"; echo "licence of $d" > "$w/external/$d/LICENSE"; done
}
P() { local w=$1; shift; env -u WORK "$T/$w/ios-ace5/tools/giuliac/ready-parts.sh" "$@" > "$T/said" 2>&1; }
T=$BASE/parts; mkdir -p "$T"; repo a; outputs a; repo b
P a make "$T/p.tar.zst"; rc=$?; ok "a package is made" '[ $rc = 0 ] && [ -s "$T/p.tar.zst" ]'; [ -s "$T/p.tar.zst" ] || { echo "patcher_test: the rest needs one"; exit 1; }
ok "with the parts alone in it" '! tar -I zstd -tf "$T/p.tar.zst" | grep -q other && [ "$(tar -I zstd -tf "$T/p.tar.zst" | grep -c "LICENCES/.*LICENSE")" = 7 ]'
P a make "$T/q.tar.zst"; ok "the same again is the same file" 'cmp -s "$T/p.tar.zst" "$T/q.tar.zst"'
P b fits metal; rc=$?; ok "nothing is in place before" '[ $rc != 0 ]'
P b use "$T/p.tar.zst"; rc=$?; ok "it is taken" '[ $rc = 0 ] && said "in place: video turnip metal nativemetal" && [ "$(cat "$T/b/ios27/obj/HakiosMetal")" = mtl ] && [ -f "$T/b/external/ffmpeg/prefix/include/a.h" ]'
for p in video turnip metal nativemetal; do P b fits $p; rc=$?; ok "$p fits" '[ $rc = 0 ]'; done
ok "it is not older than the sources" '[ -z "$(find "$T/b/ios-ace5/components" -newer "$T/b/ios27/obj/HakiosMetal" -type f)" ]'
echo changed > "$T/b/ios-ace5/components/metal/plugin/tests/fixture"; P b fits metal; rc=$?; ok "the tests' fixtures do not count" '[ $rc = 0 ]'
echo changed >> "$T/b/ios-ace5/components/metal/core.c"; P b fits metal; rc=$?; P b fits turnip; rc2=$?; ok "a changed source: that part no longer fits, the others do" '[ $rc != 0 ] && [ $rc2 = 0 ]'
P b use "$T/p.tar.zst"; rc=$?; ok "... and is left out of a package made before" '[ $rc = 0 ] && said "left out: metal"'
echo changed > "$T/b/ios27/obj/libvulkan_freedreno.dylib"; P b fits turnip; rc=$?; ok "a changed part no longer fits" '[ $rc != 0 ]'
repo c; for f in external/lib.sh; do echo new >> "$T/c/ios-ace5/$f"; done; P c use "$T/p.tar.zst"; rc=$?
ok "a package for another version is refused, and leaves nothing" '[ $rc != 0 ] && said "no part of" && [ ! -e "$T/c/ios27/obj/HakiosMetal" ] && ! P c fits metal'
echo "built in /home/user/work" > "$T/a/ios27/obj/HakiosMetal"; P a make "$T/r.tar.zst"; rc=$?; ok "somebody's home in a part: no package" '[ $rc != 0 ] && said HakiosMetal && [ ! -e "$T/r.tar.zst" ]'
echo "by $(id -un)" > "$T/a/ios27/obj/HakiosMetal"; P a make "$T/r.tar.zst"; rc=$?; ok "the builder's name in a part: no package" '[ $rc != 0 ] && said HakiosMetal'
echo "/private/var/root/x /Users/Shared/y" > "$T/a/ios27/obj/HakiosMetal"; P a make "$T/r.tar.zst"; rc=$?; ok "an iPhone's folders are nobody's" '[ $rc = 0 ]'
repo d; head -c 700 "$T/p.tar.zst" > "$T/short"; P d use "$T/short"; rc=$?; ok "half a package is refused" '[ $rc != 0 ] && said "not a whole"'
change() { rm -rf "$T/x"; mkdir "$T/x"; tar -I zstd -xf "$T/p.tar.zst" -C "$T/x"; (cd "$T/x" && eval "$1" && tar -cf - *) | zstd -qf -o "$T/bad.tar.zst"; P d use "$T/bad.tar.zst"; rc=$?; }
none='[ $rc != 0 ] && [ ! -e "$T/d/ios27/obj/HakiosMetal" ] && [ ! -e "$T/d/.ready-parts" ]'
change 'echo evil > parts/ios27/obj/HakiosMetal'; ok "a changed file is refused" "$none"' && said damaged'
change 'echo more > parts/more'; ok "a file its list does not name is refused" "$none"' && said "does not name"'
change 'ln -s /etc/passwd parts/link'; ok "a link is refused" "$none"' && said links'
change 'echo x > script.sh'; ok "something else is refused" "$none"' && said "something else"'
ok "no leavings" '[ -z "$(find "$T" -maxdepth 2 -name ".parts.*")" ]'

# ---- the patcher, with an install.sh that only says what it was given
fresh() { n=$((${n:-0} + 1)); T=$BASE/w$n; W=$T/w; mkdir -p "$W/ios-ace5/tools/giuliac" "$T/home/Downloads" "$T/else"; : > "$T/calls"; : > "$T/said"; cp "$R/patcher.sh" "$W/ios-ace5/"
	printf '#!/bin/bash\nIPSW_NAME=i.ipsw\nIPSW_SIZE=${INSTALL_IPSW_SIZE:-6}\necho "install $*" >> "$T/calls"; [ ! -e "$T/breaks" ]\n' > "$W/ios-ace5/install.sh"
	printf '#!/bin/bash\n[ "$1" = fits ] && [ -e "$T/placed" ]\n' > "$W/ios-ace5/tools/giuliac/ready-parts.sh"
	printf '#!/bin/bash\necho flashable >> "$T/calls"\n' > "$W/ios-ace5/tools/giuliac/make-flashable.sh"
	echo parts > "$W/p.tar.zst"; printf '# x\n\np.tar.zst %s -\n' "$(sha256sum < "$W/p.tar.zst" | cut -c1-64)" > "$W/ios-ace5/tools/giuliac/ready-parts.txt"; chmod +x "$W"/ios-ace5/*.sh "$W"/ios-ace5/tools/giuliac/*.sh; }
run() { local a=$1; shift; printf "$a" | env -i T="$T" HOME="$T/home" PATH=/usr/bin:/bin "$W/ios-ace5/patcher.sh" "$@" > "$T/said" 2>&1; rc=$?; }
calls() { [ "$(sed "s#$T/##g" "$T/calls" | tr '\n' '|')" = "$1" ]; }
fresh; run '\n'; ok "all of it: Apple's file to be downloaded" '[ $rc = 0 ] && calls "install build --ready w/p.tar.zst|flashable|install phone|"'
fresh; echo apple > "$T/home/Downloads/i.ipsw"; run '\n' build; ok "a file in Downloads is found" '[ $rc = 0 ] && said "Found: " && calls "install build --ready w/p.tar.zst --ipsw home/Downloads/i.ipsw|flashable|"'
fresh; echo apple > "$T/else/my file.ipsw"; run "'$T/else/my file.ipsw' \n" build; ok "a path dragged in, quoted and with a space" 'calls "install build --ready w/p.tar.zst --ipsw else/my file.ipsw|flashable|"'
fresh; echo apple > "$T/else/a.ipsw"; run "file://$T/else/a.ipsw\n" build; ok "... and as file://" 'calls "install build --ready w/p.tar.zst --ipsw else/a.ipsw|flashable|"'
fresh; echo "another one" > "$T/else/b.ipsw"; echo apple > "$T/else/a.ipsw"; run "$T/else/b.ipsw\n/nowhere\n$T/else/a.ipsw\n" build
ok "another file, and none, are asked again" '[ $rc = 0 ] && said "another file" && said "no file /nowhere" && calls "install build --ready w/p.tar.zst --ipsw else/a.ipsw|flashable|"'
fresh; run '' build; ok "no answer: nothing is done" '[ $rc = 1 ] && calls ""'
fresh; mkdir -p "$W/.install" "$W/ios27"; touch "$W/.install/built-unpack" "$W/ios27/BuildManifest.plist"; run '' build; ok "unpacked already: not asked again" '[ $rc = 0 ] && calls "install build --ready w/p.tar.zst|flashable|"'
fresh; rm "$W/p.tar.zst"; run '\n' build; ok "no package: says where it goes" '[ $rc = 1 ] && said "p.tar.zst" && said "install.sh" && calls ""'
fresh; echo old > "$W/p.tar.zst"; run '\n' build; ok "another version's package is not taken" '[ $rc = 1 ] && said "not the one" && calls "" && [ "$(cat "$W/p.tar.zst")" = old ]'
fresh; rm "$W/p.tar.zst"; touch "$T/placed"; run '\n' build; ok "parts in place: no package needed" '[ $rc = 0 ] && calls "install build|flashable|"'
fresh; mv "$W/p.tar.zst" "$T/else/p"; sed -i "s# -\$# file://$T/else/p#" "$W/ios-ace5/tools/giuliac/ready-parts.txt"; run '\n' build; ok "downloaded where it has an address" '[ $rc = 0 ] && calls "install build --ready w/downloads/p.tar.zst|flashable|"'
fresh; rm "$W/p.tar.zst"; echo evil > "$T/else/p"; sed -i "s# -\$# file://$T/else/p#" "$W/ios-ace5/tools/giuliac/ready-parts.txt"; run '\n' build; ok "... a wrong one is deleted" '[ $rc = 1 ] && said "not the expected" && calls "" && [ -z "$(ls "$W/downloads")" ]'
fresh; touch "$T/breaks"; run '\n'; ok "a build that stops: nothing onto the phone" '[ $rc != 0 ] && calls "install build --ready w/p.tar.zst|"'
for c in check phone start; do fresh; run '' $c; ok "$c is install.sh's" '[ $rc = 0 ] && calls "install $c|"'; done
fresh; run '\n' build --region b0i --yes; ok "the rest is handed on" 'calls "install build --ready w/p.tar.zst --region b0i --yes|flashable|"'
fresh; run '' nonsense; ok "an unknown word is refused" '[ $rc = 1 ] && calls ""'
echo "patcher_test: $checks checks, $failed failed"; [ "$failed" = 0 ]
