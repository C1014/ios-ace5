#!/bin/bash
# start-ios.sh NAME SECONDS ["ARGS"] (usually: start-ios.sh NAME 3600): iOS from the 128 GB image on the phone's storage (install-system.sh made it). The kernel and the
# small image go into RAM as before; the system is read from the storage, and iOS's own data is kept there.
# WRITES to the storage: iOS's data, inside that image only (READONLY=1: nothing; iOS then forgets everything, as from RAM).
# (stop it with ./bench stop, not by holding the keys: the last seconds of iOS's data are written at the end)
set -uo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# (nothing is kept: then no modem either, or a text that comes is confirmed to the operator and lost with the run, as on 12-29 at 11:05)
if [ -n "${READONLY:-}" ]; then case " ${3:-} " in *" cell=1 "*) echo "READONLY with cell=1: a text that comes now would be lost; not started"; exit 1 ;; esac; set -- "$1" "$2" "cell=0 ${3:-}"; fi
"$P/start-loader.sh" | tail -1
timeout 8 fastboot oem dsu > /dev/null 2>&1 || { echo "the loader finds no iOS image on the storage"; exit 1; }
timeout 8 fastboot oem ramdisk 2>&1 | grep -q OKAY && timeout 20 fastboot stage "$P/ios27/flashboot.apfs" 2>&1 | grep -q OKAY || { echo "startup disk not sent"; exit 1; }
printf '%s\t%s\t%s\n' "$P/ios-ace5" "$P/ios27/flashboot.apfs" "$(stat -c %s "$P/ios27/flashboot.apfs")" > "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ramdisk"
rm -f "${XDG_RUNTIME_DIR:-/tmp}/hakios-phone.ran"
# The usual options are the kernel's own for this phone (pexpert/arm/pe_bootargs.c, "giuliac"): the loader takes a line of 607 characters,
# its own words included, and a start on a longer one ended in a reset. One named in ARGS wins over the kernel's.
# (the same ARGS and the same SECONDS from start to start: on any other line iOS makes its MobileGestalt cache anew, and the home screen's
# process ends once more while everything is starting: init/init.c, mg_cache_fresh())
store="ufs_write=1 var_flash=ufs"; [ -z "${READONLY:-}" ] || store=
SENT=1 SHOTS=${SHOTS:-20} CPU= "$P/run-ios.sh" "$1" "$2" "ufs=2 root_apfs=ufs_darwin $store nw=1 systrace=0 touchscreen=1 gpu=1 metal=1 backlight=2 adsp=1 restart_note=1 cam=5 torch=3 ${3:-}"
