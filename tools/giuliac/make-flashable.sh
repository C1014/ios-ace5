#!/bin/bash
# tools/giuliac/make-flashable.sh [OUT.zip]: out/ios-recovery.img as a zip this phone's root app installs (default out/ios-recovery-flashable.zip). For your
# own phone only, never to be passed on: see flashable/README.txt, which goes into it. Nothing is written to the phone here.
set -euo pipefail
R=$(cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")/../.." && pwd); P=$(cd "$R/.." && pwd); S=$R/tools/giuliac/flashable
OUT=$(realpath -m "${1:-$P/out/ios-recovery-flashable.zip}"); IMG=$P/out/ios-recovery.img
die() { echo "make-flashable.sh: $*" >&2; exit 1; }
[ "$(stat -c %s "$IMG" 2> /dev/null)" = 104857600 ] || die "no finished $IMG"
slot=$(cat "$P/out/slot.txt" 2> /dev/null || echo _b); case $slot in _a|_b) ;; *) die "out/slot.txt says '$slot'" ;; esac
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/META-INF/com/google/android"
cp "$S"/{flash.sh,customize.sh,flash-from-pc.sh,README.txt} "$T/"; cp "$S/update-binary" "$T/META-INF/com/google/android/"
echo '#MAGISK' > "$T/META-INF/com/google/android/updater-script"
cp --reflink=auto "$IMG" "$T/recovery.img"; (cd "$T" && sha256sum recovery.img > recovery.sha256); echo "$slot" > "$T/slot"
cat > "$T/module.prop" <<P
id=ios_ace5_recovery
name=iOS on the OnePlus Ace 5 (start image)
version=$(git -C "$R" log -1 --format=%cs-%h 2> /dev/null || echo unknown)
versionCode=$(git -C "$R" rev-list --count HEAD 2> /dev/null || echo 1)
author=ios-ace5
description=Writes iOS's start image to Recovery once. Nothing stays installed: this entry goes away after a restart.
P
chmod 755 "$T"/*.sh "$T/META-INF/com/google/android/update-binary"
# (Python's: no zip program is asked for)
python3 -I - "$T" "$OUT.new" <<'PY'
import os, sys, zipfile
top, out = sys.argv[1:]
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    for folder, _, names in sorted(os.walk(top)):
        for n in sorted(names):
            p = os.path.join(folder, n); z.write(p, os.path.relpath(p, top))
PY
mv "$OUT.new" "$OUT"; echo "$OUT ($(stat -c %s "$OUT") bytes, for slot $slot)"
