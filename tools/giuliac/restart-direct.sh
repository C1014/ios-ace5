#!/bin/bash
# restart-direct.sh: ends iOS cleanly, then the phone into its bootloader without Android (restart_note=1, board/buttons.c). Nothing else.
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); cd "$P/ios-ace5" || exit 1
BENCH_BOARD=giuliac timeout 15 ./bench stop 2>&1 | tail -1
for _ in $(seq 20); do r=$(timeout 4 fastboot getvar result 2>&1 | grep '^result:'); case "$r" in *returned*) break ;; esac
	# (12-29 17:54: an iOS started from Recovery itself has no PC to go back to: it ends in some 6 s and the phone restarts into Android by itself)
	adb devices | sed -n 2p | grep -q device && { echo "in Android: iOS had been started from Recovery and ended by itself"; exit 0; }
	sleep 2; done
echo "stopped: $r"; case "$r" in *returned*) ;; *) echo "iOS did not end cleanly: not restarted"; exit 1 ;; esac
sleep 3; timeout 10 fastboot reboot > /dev/null 2>&1; sleep 3
for _ in $(seq 60); do
	p=$(timeout 2 fastboot getvar product 2>&1 | sed -n 's/^product: *//p')
	[ "$p" = pineapple ] && { echo "in the bootloader"; exit 0; }
	adb devices | sed -n 2p | grep -q device && { echo "in Android"; exit 0; }
	sleep 1
done
echo "the phone is not seen"; exit 1
