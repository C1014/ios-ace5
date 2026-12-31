#!/bin/bash
# trial.sh NAME SECONDS "ARGS": one kernel-only run from RAM with those boot arguments, core 0 left to the loader (live log)
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); cd "$P/ios-ace5"
up=$("$P/start-loader.sh" | tail -1); echo "$up"; case $up in *"is up"|*"already up") ;; *) exit 1 ;; esac; rm -f logs/*-run.log.live
timeout 8 fastboot oem ramdisk 2>&1 | grep -q OKAY && timeout 20 fastboot stage "$P/ios27/flashboot.apfs" 2>&1 | grep -q OKAY && echo "startup disk sent"
BENCH_BOARD=giuliac BENCH_DEFCONFIG=phone_first BENCH_CMDLINE="bootcpu=1 cpus=7 rtc=0 ufs=0 thermal=0 $3" BENCH_RAMDISK=$P/ios27/root26-darwin.apfs BENCH_SECS=$2 BENCH_FOLLOW=2 \
	timeout $(($2 + 18)) ./bench run 2>&1 | grep -vE 'nothing here|Identity|no small' | cut -c1-230
L=$(ls -t logs/*-run.log logs/*-run.log.live 2> /dev/null | head -1); cp "$L" "$P/logs/trial-$1.log"; echo "log: trial-$1.log ($(wc -l < "$L") lines)"
grep -aE 'cpufreq|cpu_gov|thermal|hottest|[Pp]anic|board: |root device|stage0|init: |SError|all started|expired' "$P/logs/trial-$1.log" | sort -u | tail -24 | cut -c1-200
# NEXT=1: the loader left up, ready for another trial (its own restart always ends in Android); else back into Android
rm -f "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ran"
[ -n "${NEXT:-}" ] || { timeout 5 fastboot reboot > /dev/null 2>&1; rm -f "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ours"; }
