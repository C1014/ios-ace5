#!/bin/bash
# build-kernel.sh: the kernel with the giuliac package in it. Log: logs/kernel-build.log
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export THEOS=$P/theos TOOLCHAIN=cctools PEACH_OBJECT=${PEACH_OBJECT-$P/external/ath12k/out/ath12k.o} JOBS=${JOBS:-12}
# the system clang: Android's prebuilt one has a stdatomic.h that includes Bionic's and clashes with the kernel's types
export XNU_CLANG_DIR=${XNU_CLANG_DIR:-/usr/bin}
until [ -x "$THEOS/toolchain/linux/iphone/bin/ld" ] && [ -d "$THEOS/sdks/iPhoneOS16.5.sdk/usr/include" ]; do sleep 2; done
mkdir -p "$P/logs"
rc=0; nice -n 5 bash "$P/ios-ace5/kernel/build.sh" > "$P/logs/kernel-build.log" 2>&1 || rc=$?
echo "kernel build rc=$rc"
grep -nE 'error:|build.sh:' "$P/logs/kernel-build.log" | tail -20 | cut -c1-260 || true
find "$P" -maxdepth 5 -name 'mach.development.bcm2837' -path '*BUILD/obj*' -exec ls -lL {} + 2> /dev/null | head -2
exit $rc
