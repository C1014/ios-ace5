#!/bin/bash
# run-ios.sh NAME SECONDS "ARGS": iOS 27 wholly from the phone's RAM: the loader, the system image, the run. Core 0 stays the
# loader's, so the log (every 5 s) and screenshots work while it runs. Nothing is written to the phone.
set -uo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); cd "$P/ios-ace5"
# SENT=1: the image is in the phone's RAM already (send-system.sh); IMAGE=FILE: another image than the software-drawn one
[ -n "${SENT:-}" ] || { "$P/start-loader.sh" | tail -1 && "$P/send-system.sh" ${IMAGE:+"$IMAGE"}; } || exit 1
rm -f logs/*-run.log.live
# too hot (100 C on any sensor, as the kernel's guard has it; Android's cores go to 108, in the live log): the kernel is asked to come back
(while sleep 4; do
	h=$(cat logs/*-run.log.live 2> /dev/null | grep -aoE 'hottest (sensor )?[0-9.]+' | tail -1 | awk '{v=$NF; if (v !~ /[.]/) v/=10; print int(v)}')
	[ "${h:-0}" -lt 100 ] || { echo "TOO HOT: $h C, stopping"; BENCH_BOARD=giuliac timeout 12 ./bench stop; break; }
done) & W=$!
# the screen every SHOTS seconds (3; each costs the phone memory bandwidth, so more when it is speed that counts), kept only when it changed: logs/shots-NAME/SECONDS.png
S=$P/logs/shots-$1; rm -rf "$S"; mkdir -p "$S"
(t0=$(date +%s); last=; until ls logs/*-run.log.live > /dev/null 2>&1; do sleep 2; done
while sleep "${SHOTS:-3}"; do n=$(printf %03d $(($(date +%s) - t0))); BENCH_BOARD=giuliac timeout 30 ./bench screenshot "$S/full.png" > /dev/null 2>&1 || continue
	sum=$(sha256sum < "$S/full.png"); [ "$sum" = "$last" ] || { last=$sum; magick "$S/full.png" -resize 33% "$S/$n.png"; }; done) & C=$!
trap 'kill $W $C 2> /dev/null' EXIT
# this phone's own made-up serial number and chip ID, the same at every start (kept in ~/.config/hakios/identity): without it the loader takes
# random ones, and iOS is on another iPhone at each
ID=$(python3 -I tools/identity.py giuliac | grep -oE 'identity=[0-9a-f]{16}' | head -1); [ -n "$ID" ] || { echo "no identity"; exit 1; }
# (the modem's firmware is read from slot b's partition unless told: out/slot.txt, from pull-phone.sh)
SLOT=; [ "$(cat "$P/out/slot.txt" 2> /dev/null)" != _a ] || SLOT="modem_slot=0 "
BENCH_BOARD=giuliac BENCH_DEFCONFIG=${DEFCONFIG:-phone_quiet} BENCH_CMDLINE="bootcpu=1 cpus=7 rtc=0 ufs=0 cpufreq=0 ${CPU-cpu_cap=1500 thermal=2} buttons=1 $SLOT$ID ${3:-}" BENCH_RAMDISK=${ROOT_IMG:-$P/ios27/root26-darwin.apfs} \
	BENCH_SECS=$2 BENCH_FOLLOW=${FOLLOW:-5} timeout $(($2 + 60)) ./bench run
echo "run ended rc=$?"; L=$(ls -t logs/*-run.log logs/*-run.log.live 2> /dev/null | head -1); cp "$L" "$P/logs/ios-$1.log"
