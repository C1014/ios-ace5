#!/bin/bash
# build-images.sh: the small image and a system image to run from RAM (drawn in software: no GPU driver for this phone yet)
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export STORE_COUNTRY=${STORE_COUNTRY:-143474-2,29}     # the App Store's country with no account signed in: the Philippines, in English
export THEOS=$P/theos IOS=$P/ios27 OBJ=$P/ios27/obj BOARD=giuliac HAKIOS_BOARD=giuliac SHARE=1 PATH=$P/tools:$PATH
R=$P/ios-ace5
[ ! -s "$P/out/fw-audio/adsp.mdt" ] || export FW_AUDIO=${FW_AUDIO-$P/out/fw-audio}      # the audio DSP's, from this phone
[ ! -s "$P/out/sensors.pack" ] || export SENSORS_PACK=${SENSORS_PACK-$P/out/sensors.pack}      # the sensor hub's files, from this phone
# (12-29: a small image was packed twice with libraries older than their source: its two fixes were not in it)
# (components/metal has its own: build-metal.sh, the plug-in HakiosMetal)
plug=$(find "$OBJ" -maxdepth 3 -name HakiosMetal -type f | head -1)
[ -z "$plug" ] || [ -z "$(find "$R/components/metal/plugin/plugin" -name '*.m' -newer "$plug" | head -1)" ] || { echo "the graphics plug-in is older than its source: build-metal.sh plugin first" >&2; exit 1; }
newer=$(find "$R/components" -path "$R/components/metal" -prune -o -path "$R/components/debug/appwatch.m" -prune -o -path "$R/components/debug/hangwatch.c" -prune -o -path "$R/components/debug/sdfwatch.m" -prune -o \( -name '*.m' -o -name '*.c' -o -name '*.h' \) -newer "$OBJ/libhakios-homescreen.dylib" -print | head -3)
[ -z "$newer" ] || { echo "the libraries are older than: $newer -- darwin/userland/inj26.sh first" >&2; exit 1; }
[ -n "${ONLY_SYSTEM:-}" ] || bash "$R/darwin/userland/root26-darwin.sh"
echo "small image: done"
[ -z "${ONLY_SMALL:-}" ] || exit 0
FACEID_V165=none LAUNCHDAEMONS=$IOS/jobs26 python3 "$R/darwin/tools/mkimage26.py" --prune "$IOS/system27-ram.apfs"
echo "system image: done"
