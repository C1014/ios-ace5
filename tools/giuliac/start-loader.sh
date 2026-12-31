#!/bin/bash
# start-loader.sh: the Ace 5 into the loader, from RAM (nothing is written to the phone); then ./bench works.
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
product() { timeout 5 fastboot getvar product 2>&1 | sed -n 's/^product: *//p'; }
if ! fastboot devices | grep -q .; then
	# Never ask Android to restart before it has finished starting: at 21 s into its start (2026-12-28) the shutdown locked up,
	# vold waiting for a service init no longer starts, and the phone stood at a black screen until init's own 5 minute limit.
	ask() { timeout 4 adb shell getprop "$1" < /dev/null 2> /dev/null | tr -d '\r' || true; }
	for _ in $(seq 60); do [ "$(ask sys.boot_completed)" = 1 ] && break; sleep 1; done
	[ "$(ask sys.boot_completed)" = 1 ] || { echo "Android has not finished starting: not touched"; exit 1; }
	device=$(ask ro.product.device)
	[ "$device" = OP5D2BL1 ] || { echo "no Ace 5 on adb (${device:-no answer})"; exit 1; }
	up=$(timeout 4 adb shell cat /proc/uptime < /dev/null | cut -d. -f1)
	[ "${up:-0}" -ge 60 ] || sleep $((60 - ${up:-0}))
	timeout 10 adb reboot bootloader || true
	for _ in $(seq 40); do timeout 3 fastboot devices | grep -q . && break; sleep 1; done
fi
case $(product) in
xnuloader) echo "the loader is already up"; exit 0 ;;
pineapple) ;;
*) echo "the bootloader is not this phone's"; exit 1 ;;
esac
for try in 1 2; do
	timeout 40 fastboot boot "${LOADER_IMG:-$P/out/test-raw.img}" 2>&1 | tail -2
	sleep 12
	for _ in $(seq 15); do [ "$(product)" = xnuloader ] && { touch "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ours"; rm -f "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ran"; echo "the loader is up"; exit 0; }; sleep 2; done
	# (12-29 17:30: one start stayed in the bootloader; the same image came up at the next try)
	[ "$(product)" = pineapple ] || break
done
echo "the loader did not come up"; exit 1
