#!/bin/bash
# flashable_test.sh: tools/giuliac/make-flashable.sh's zip against a phone that is made up (files instead of partitions): what it writes, and what it refuses.
set -uo pipefail
R=$(cd "$(dirname "$0")/.." && pwd); FT=$(mktemp -d) || exit 1; trap 'rm -rf "${FT:?}"' EXIT
checks=0 failed=0
ok() { checks=$((checks + 1)); if ! eval "$2"; then failed=$((failed + 1)); echo "flashable_test: NOT: $1"; sed 's/^/    | /' "$FT/out" | tail -n 8; fi; }
mkdir -p $FT/{bin,pkg,block,dsu/dsu,w/ios-ace5/tools/giuliac,w/out}; : > $FT/dsu/dsu/lp_metadata
cp "$R/tools/giuliac/make-flashable.sh" $FT/w/ios-ace5/tools/giuliac/; cp -r "$R/tools/giuliac/flashable" $FT/w/ios-ace5/tools/giuliac/
export BLOCK=$FT/block DSU=$FT/dsu BACKUPS=$FT/keep DROP=/dev/null REALDD=$(command -v dd) FT DEV=OP5D2BL1 ACTIVE=_b PSIZE=104857600 UIDN=0 BAD=
printf '#!/bin/sh\ncase $1 in ro.product.device) echo $DEV;; ro.boot.slot_suffix) echo $ACTIVE;; esac\n' > $FT/bin/getprop
printf '#!/bin/sh\necho $PSIZE\n' > $FT/bin/blockdev; printf '#!/bin/sh\necho $UIDN\n' > $FT/bin/id
# BAD=write: the first write to the partition comes out damaged; always: every one; backup: the backup does
cat > $FT/bin/dd <<'X'
#!/bin/bash
"$REALDD" "$@"; rc=$?
for a in "$@"; do case $a in of=*) o=${a#of=};; esac; done
hurt() { printf XXXX | "$REALDD" of="$o" bs=1 seek=5000 conv=notrunc 2> /dev/null; }
case "$BAD:$o" in write:*/recovery_?) [ -e $FT/once ] || { touch $FT/once; hurt; } ;; always:*/recovery_?|backup:*/keep/*) hurt ;; esac
exit $rc
X
printf '#!/bin/sh\nexec sh -c "$2"\n' > $FT/bin/su
cat > $FT/bin/adb <<'X'
#!/bin/bash
r() { printf '%s' "${1//\/data\/local\/tmp/$FT/tmp}"; }
case $1 in get-state) echo ${ADB:-device};; push) cp "$2" "$(r "$3")"; echo "$2: 1 file pushed";; shell) mkdir -p $FT/tmp; sh -c "$(r "$2")";; esac
X
chmod +x $FT/bin/*; export PATH=$FT/bin:$PATH
sum() { sha256sum "$1" 2> /dev/null | cut -c1-64; }
truncate -s 104857600 $FT/old $FT/w/out/ios-recovery.img; echo old | $REALDD of=$FT/old conv=notrunc 2> /dev/null; echo new | $REALDD of=$FT/w/out/ios-recovery.img conv=notrunc 2> /dev/null
OLD=$(sum $FT/old); NEW=$(sum $FT/w/out/ios-recovery.img); KEPT=$FT/keep/recovery-${OLD:0:12}.img
pack() { echo "$1" > $FT/w/out/slot.txt; $FT/w/ios-ace5/tools/giuliac/make-flashable.sh > $FT/out 2>&1; rc=$?; rm -rf $FT/pkg; mkdir $FT/pkg; unzip -q $FT/w/out/ios-recovery-flashable.zip -d $FT/pkg; }
fresh() { cp --sparse=always $FT/old $FT/block/recovery_a; cp --sparse=always $FT/old $FT/block/recovery_b; rm -rf $FT/keep $FT/once; mkdir -p $FT/mod; rm -f $FT/mod/*; }
F() { sh $FT/pkg/flash.sh $FT/pkg/recovery.img $NEW "$(cat $FT/pkg/slot)" "$@" > $FT/out 2>&1; rc=$?; }
said() { grep -q -- "$1" $FT/out; }
both() { [ "$(sum $FT/block/recovery_a)" = "$1" ] && [ "$(sum $FT/block/recovery_b)" = "$2" ]; }
refuse() { local n=$1 why=$2; shift 2; fresh; rc=$(export "$@"; F; echo $rc); ok "refuses: $n" '[ $rc != 0 ] && said "STOPPED: .*$why" && both $OLD $OLD'; }

pack _b; ok "a zip is made" '[ $rc = 0 ] && [ "$(cat $FT/pkg/slot)" = _b ] && [ "$(sum $FT/pkg/recovery.img)" = $NEW ]'
fresh; F; ok "slot b: written, the other left" '[ $rc = 0 ] && both $OLD $NEW && [ "$(sum $KEPT)" = $OLD ]'
F; ok "a second time there is nothing to do" '[ $rc = 0 ] && said "nothing written"'
sh $FT/pkg/flash.sh $KEPT $OLD _b restore > $FT/out 2>&1; rc=$?; ok "the old one back" '[ $rc = 0 ] && both $OLD $OLD'
refuse "another phone" "not the OnePlus" DEV=other
refuse "the other slot" "runs from slot" ACTIVE=_a
refuse "a partition of another size" "another size" PSIZE=1
refuse "no root" "needs root" UIDN=2000
refuse "no iOS on the phone" "iOS is not on" DSU=$FT/nothing
refuse "a backup that is not whole" "backup did not come out" BAD=backup
fresh; rc=$(export BAD=write; F; echo $rc); ok "a write that fails: the old one comes back" '[ $rc != 0 ] && said "old Recovery is back" && both $OLD $OLD'
fresh; rc=$(export BAD=always; F; echo $rc); ok "... and if that fails too, it is said" '[ $rc != 0 ] && said "Recovery is damaged"'
fresh; cp --sparse=always $FT/pkg/recovery.img $FT/hurt; printf X | $REALDD of=$FT/hurt bs=1 seek=99 conv=notrunc 2> /dev/null; sh $FT/pkg/flash.sh $FT/hurt $NEW _b > $FT/out 2>&1; rc=$?; ok "refuses: a damaged image" '[ $rc != 0 ] && said "checksum" && both $OLD $OLD'
app() { ( ui_print() { echo "$1"; }; abort() { ui_print "$1"; exit 1; }; export ZIPFILE=$FT/w/out/ios-recovery-flashable.zip TMPDIR=$FT/mt MODPATH=$FT/mod; mkdir -p $TMPDIR; . $FT/pkg/customize.sh ) > $FT/out 2>&1; rc=$?; }
fresh; app; ok "by the root app, and nothing stays installed" '[ $rc = 0 ] && both $OLD $NEW && [ -e $FT/mod/remove ] && [ -s $FT/mod/module.prop ]'
fresh; rc=$(export ACTIVE=_a; app; echo $rc); ok "the root app refuses the other slot" '[ $rc != 0 ] && both $OLD $OLD'
fresh; bash $FT/pkg/flash-from-pc.sh > $FT/out 2>&1; rc=$?; ok "from the computer, its words kept" '[ $rc = 0 ] && both $OLD $NEW && said "1 file pushed" && said "^- written"'
bash $FT/pkg/flash-from-pc.sh --restore $KEPT > $FT/out 2>&1; rc=$?; ok "from the computer: the old one back" '[ $rc = 0 ] && both $OLD $OLD'
fresh; rc=$(export ADB=none; bash $FT/pkg/flash-from-pc.sh > $FT/out 2>&1; echo $?); ok "from the computer: no phone" '[ $rc != 0 ] && both $OLD $OLD'
pack _a; fresh; export ACTIVE=_a; F; ok "made for slot a: a is written" '[ $rc = 0 ] && both $NEW $OLD'
echo nonsense > $FT/w/out/slot.txt; $FT/w/ios-ace5/tools/giuliac/make-flashable.sh > $FT/out 2>&1; rc=$?; ok "a slot there is not: no zip" '[ $rc != 0 ]'
# Android's shell has words of its own that sh here has not ("hash" is an alias there: a function of that name is never called)
ok "no function is called as a word of Android's shell" '! grep -qE "^(hash|type|stop|start|local|integer|login|nameref|nohup|r|source|suspend|functions|history|autoload)\(\)" $FT/pkg/flash.sh'
echo "flashable_test: $checks checks, $failed failed"; [ "$failed" = 0 ]
