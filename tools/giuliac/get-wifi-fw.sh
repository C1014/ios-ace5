#!/bin/bash
# get-wifi-fw.sh ROM: the OnePlus Ace 5's own Wi-Fi firmware (WCN7850), from its unpacked ROM, into firmware/giuliac/fw (git-ignored:
# Qualcomm's and OnePlus's files, not ours to pass on). ROM: the folder with giuliac-ota/ (odm unpacked) and firmware/modem.img.
# Names: kiwi_ and what Linux's ath12k asks for (drivers/board/nw.c peach_file); which file is which, from OnePlus's cnss2 (qmi.c, pci.c).
set -euo pipefail
ROM=${1:?usage: get-wifi-fw.sh ROM}; OUT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/firmware/giuliac/fw
M=$ROM/firmware/modem.img; W=$ROM/giuliac-ota/odm/etc/wifi/kiwi; mkdir -p "$OUT"
get() { mcopy -n -o -i "$M" "::/image/kiwi/$1" "$OUT/kiwi_$2"; }
get amss20.bin amss.bin                         # the chip's revision 2
get phy_ucode20.elf m3.bin
# The board says 0xff, "not told": OnePlus's cnss2 (qmi.c, cnss_get_oplus_bdf_file_name) then goes by the phone's region, China b0c for
# the PKG110; bdwlan.elf is for a region it does not know -- with it 2.4 GHz worked and 5 GHz heard nothing (2026-12-28). REGION=b0i, b0e, b0a.
rm -f "$OUT"/kiwi_bdwlan.*
cp "$W/bdwlan.${REGION:-b0c}" "$OUT/kiwi_bdwlan.elf"
cp "$W/regdb.bin" "$OUT/kiwi_regdb.bin"
# an address of our own for the chip and en0 (locally administered, random), made once: the router then knows the phone again
[ -s "$OUT/kiwi_wlan_mac.bin" ] || printf 'wlan0=02%s\n' "$(od -An -N5 -tx1 /dev/urandom | tr -d ' \n')" > "$OUT/kiwi_wlan_mac.bin"
ls -la "$OUT"/kiwi_*
