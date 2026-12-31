#!/bin/bash
# build.sh OUT.ipa: the infrared remote app. An ordinary app (arm64, with nothing of pointer authentication in it), signed ad hoc and packed as
# the Home Screen's Install IPA takes one; darwin/userland/root26-darwin.sh puts it into the small image. Needs what darwin/userland/env.sh
# sets up, ImageMagick for the icon, and zip.
set -euo pipefail
H=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
out=$(realpath -m "${1:?build.sh OUT.ipa}")
# shellcheck source=../../darwin/userland/env.sh
source "$H/../../darwin/userland/env.sh"
[ "$DARWIN_LLD" = 0 ] && link=(--ld-path="$DARWIN_LD") || link=()
w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
app=$w/Payload/IRRemote.app; mkdir -p "$app"
xnu-clang -arch arm64 -isysroot "$SDK" -mios-version-min=16.0 "${link[@]}" -O2 -Wall -Wextra -Wno-unused-parameter -fobjc-arc -framework UIKit -framework Foundation \
	-framework CoreGraphics -lobjc -o "$app/IRRemote" "$H/IRRemote.m"
cp "$H/Info.plist" "$app/"
for n in 2 3; do magick -background none -density 288 "$H/icon.svg" -resize $((60 * n))x$((60 * n)) -strip "PNG32:$app/AppIcon60x60@${n}x.png"; done
"$LDID" -S "$app/IRRemote"
find "$w/Payload" -exec touch -t 202601010000 {} +         # (the same app, the same file: installerd own goes by it)
rm -f "$out"; (cd "$w" && zip -qrX "$out" Payload)
echo "IR Remote: $out ($(stat -c %s "$out" 2> /dev/null || stat -f %z "$out") bytes)"
