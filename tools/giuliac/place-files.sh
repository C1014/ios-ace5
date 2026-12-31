#!/bin/bash
# tools/giuliac/place-files.sh OUT: what pull-phone.sh brought, put where the build looks for it: firmware/giuliac/fw and drivers/board/own_*.h in
# this checkout (git ignores both), out/fw-audio, out/sensors.pack and out/phone-backup beside it. Nothing here is to be published.
# REGION=b0c (China, PKG110), b0i, b0e, b0a: the Wi-Fi board data; with the wrong one 5 GHz hears nothing.
set -euo pipefail
IN=$(cd "${1:?usage: place-files.sh OUT}" && pwd); R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd); P=$(cd "$R/.." && pwd)
FW=$R/firmware/giuliac/fw; mkdir -p "$FW" "$P/out/fw-audio" "$P/out/phone-backup"
cp -f "$IN"/vendor/firmware/{gmu_gen70900.bin,gen70900_sqe.fw,gen70900_zap.mbn} "$FW/"
[ ! -s "$IN/vendor/firmware/vpu33_4v.mbn" ] || cp -f "$IN/vendor/firmware/vpu33_4v.mbn" "$FW/"      # the video chip's (vidc=; not in files brought before)
W=$IN/vendor/firmware_mnt/image/kiwi; cp -f "$W/amss20.bin" "$FW/kiwi_amss.bin"; cp -f "$W/phy_ucode20.elf" "$FW/kiwi_m3.bin"
B=$IN/odm/etc/wifi/kiwi; [ -f "$B/bdwlan.${REGION:-b0c}" ] || { echo "place-files.sh: no Wi-Fi board data for ${REGION:-b0c} ($(cd "$B" && ls -d bdwlan.* | tr '\n' ' '))" >&2; exit 1; }
cp -f "$B/bdwlan.${REGION:-b0c}" "$FW/kiwi_bdwlan.elf"; cp -f "$B/regdb.bin" "$FW/kiwi_regdb.bin"
# addresses of your own for Wi-Fi and Bluetooth (locally administered, random), made once: the router and the headphones then know the phone again
[ -s "$FW/kiwi_wlan_mac.bin" ] || printf 'wlan0=02%s\n' "$(od -An -N5 -tx1 /dev/urandom | tr -d ' \n')" > "$FW/kiwi_wlan_mac.bin"
A=$P/out/bt/address.txt; mkdir -p "$P/out/bt"       # (bt-nvm.py turns the 00 into 02: locally administered)
[ -s "$A" ] || printf '00:%s\n' "$(od -An -N5 -tx1 /dev/urandom | sed 's/^ *//; s/ /:/g')" > "$A"
python3 -I "$R/tools/giuliac/bt-nvm.py" "$IN/vendor/bt_firmware/image/hmtnv20.bin" "$A" "$FW/hmtnv20.nvm" > /dev/null
cp -f "$IN/vendor/bt_firmware/image/hmtbtfw20.tlv" "$FW/"
cp -f "$IN"/vendor/firmware_mnt/image/adsp* "$P/out/fw-audio/"
S=$(mktemp -d); trap 'rm -rf "$S"' EXIT
mkdir -p "$S/persist"; ln -s "$IN/odm/etc/sensor" "$S/odm-etc-sensor"; ln -s "$IN/vendor/etc/sensors" "$S/vendor-etc-sensors"
ln -s "$IN/mnt/vendor/persist/sensors" "$S/persist/sensors"; ln -s "$IN/sys/devices/soc0" "$S/soc0"
python3 "$R/components/sensors/mkpack.py" "$S" "$P/out/sensors.pack"
cp -f "$IN"/partitions/{vendor_boot_b-32M.img,dtbo_b.img} "$P/out/phone-backup/"
[ ! -s "$IN/SLOT.txt" ] || cp -f "$IN/SLOT.txt" "$P/out/slot.txt"
python3 "$R/tools/giuliac/phone-tables.py" "$IN"
python3 "$R/tools/giuliac/empty-adsp-tables.py"
echo "place-files.sh: done"
