#!/bin/bash
# uefi/build-giuliac.sh MU OUT.fd: the OnePlus Ace 5's UEFI (Mu-Silicium's own giuliaPkg, at the commit of BASE.txt) with
# this repository's XNU loader hook. MU: a clean Mu-Silicium checkout at that commit, submodules included.
#
# What differs from the Xiaomi 17 Pro Max's: the payload is at 0xE2000000. The phone's live tree gives RAM at
# 0xE1BB0000-0xFF7FFFFF, with trust_ui_vm_region from 0xF3800000; 0xF0000000 and 0xE0600000 (the other ports') are inside
# giuliaPkg's TZApps_Reserved, and the second is not RAM the phone lists. TZApps_Reserved is cut to end at 0xE1B00000.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
die() { echo "uefi/build-giuliac.sh: $*" >&2; exit 1; }
[ $# = 2 ] || die "usage: uefi/build-giuliac.sh MU OUT.fd"
MU=$(realpath "$1"); OUT=$(realpath -m "$2")
for t in git python3 clang lld-link llvm-objcopy make curl unzip; do command -v $t > /dev/null || die "no $t"; done
PIN=$(awk '$1 == "Mu-Silicium" {print $3}' "$HERE/BASE.txt")
[ "$(git -C "$MU" rev-parse HEAD)" = "$PIN" ] || die "$MU is not at $PIN"
if [ ! -f "$MU/.giuliac-patched" ]; then
	git -C "$MU" apply "$HERE/patches/mu-silicium.patch"
	git -C "$MU/Mu_Basecore" apply "$HERE/patches/mu-basecore.patch"
	python3 -I - "$MU" <<'PY'
import sys
def edit(path, old, new):
    s = open(path).read()
    if s.count(old) != 1:
        sys.exit(f'{path}: {old!r} is there {s.count(old)} times')
    open(path, 'w').write(s.replace(old, new))
mu = sys.argv[1]
edit(mu + '/Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/XnuLoader.h',
     '#define XNU_PAYLOAD_BASE      0xE0600000ULL', '#define XNU_PAYLOAD_BASE      0xE2000000ULL')
edit(mu + '/Platforms/OnePlus/giuliaPkg/Library/MemoryMapLib/MemoryMapLib.c',
     '  {"TZApps_Reserved",     0xD8800000, 0x1B000000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},\n',
     '  {"TZApps_Reserved",     0xD8800000, 0x09300000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},\n'
     '  {"XNU Payload",         0xE2000000, 0x04000000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},\n')
edit(mu + '/Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/BootManager.c',
     '  BootManagerFlag = EnterBootManager ();\n',
     '  // (OnePlus Ace 5) never the menu: in some starts it came up with no key pressed as far as is known, and the phone stood there for ever\n'
     '  BootManagerFlag = FALSE;\n')
edit(mu + '/Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib/FrameBufferSerialPortLib.c',
     '''  // Get Frame Buffer Memory
  Status = GetFrameBufferMemory (&FbBase, &FbLength);
''', '''  // (ios-hyper, OnePlus Ace 5) Nothing on the screen but what a UEFI that stops has to say: an exception, a failed assertion
  STATIC BOOLEAN Loud = FALSE;

  for (UINTN i = 0; !Loud && i + 6 <= NumberOfBytes; i++) {
    Loud = CompareMem (Buffer + i, "ASSERT", 6) == 0 || CompareMem (Buffer + i, "Except", 6) == 0;
  }

  if (!Loud) {
    return NumberOfBytes;
  }

  // Get Frame Buffer Memory
  Status = GetFrameBufferMemory (&FbBase, &FbLength);
''')
PY
	touch "$MU/.giuliac-patched"
fi
[ -x "$MU/.venv/bin/python3" ] || { python3 -m venv "$MU/.venv"; "$MU/.venv/bin/pip" -q install -r "$MU/pip-requirements.txt"; }
# No system packages needed beyond LLVM: LLVM's objcopy under the GNU name (BootShim's Makefile uses it as well), and nasm --
# which stuart would fetch with NuGet under Mono -- as uefi/build.sh does it: the same file and checksum, in a NuGet folder here.
TOOLS=$MU/.giuliac-tools; mkdir -p "$TOOLS"
ln -sf "$(command -v llvm-objcopy)" "$TOOLS/aarch64-linux-gnu-objcopy"
export PATH=$TOOLS:$PATH CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu- NUGET_PACKAGES=$MU/.nuget-packages
val() { sed -n "s/^$1=//p" "$HERE/build.sh" | head -1; }
NASM=$(val NASM) NASM_SHA=$(val NASM_SHA) NASM_URL=$(val NASM_URL)
NASM_DIR=$NUGET_PACKAGES/mu_nasm/$NASM
if [ ! -d "$NASM_DIR/mu_nasm" ]; then
	mkdir -p "$NASM_DIR"
	curl -fsSL --retry 3 -o "$NASM_DIR/mu_nasm.nupkg" "$NASM_URL/mu_nasm/$NASM/mu_nasm.$NASM.nupkg" || die "could not download mu_nasm"
	echo "$NASM_SHA  $NASM_DIR/mu_nasm.nupkg" | sha256sum -c --quiet || die "mu_nasm is not the expected file"
	unzip -q "$NASM_DIR/mu_nasm.nupkg" 'mu_nasm/*' -d "$NASM_DIR"
	chmod +x "$NASM_DIR"/mu_nasm/Linux-*/*
fi
# (as stuart leaves a package it has installed: the folder and its version beside the descriptor; then it asks for no Mono)
EXT=$MU/Mu_Basecore/BaseTools/Bin/mu_nasm_extdep
[ -f "$EXT/extdep_state.yaml" ] || { rm -rf "$EXT"; cp -r "$NASM_DIR/mu_nasm" "$EXT"; echo "version: $NASM" > "$EXT/extdep_state.yaml"; }
cd "$MU"
.venv/bin/python3 Platforms/OnePlus/giuliaPkg/DeviceBuild.py --update -t DEBUG > update-giulia.log 2>&1 ||
	{ tail -25 update-giulia.log; die "stuart update failed"; }
.venv/bin/python3 build_uefi.py -d giulia -r DEBUG > build-giulia.log 2>&1 || { tail -25 build-giulia.log; die "the UEFI build failed"; }
FD=$MU/Build/giuliaPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd
[ "$(stat -c %s "$FD")" = $((0x300000)) ] || die "$FD is not 3 MB"
mkdir -p "$(dirname "$OUT")"; cp "$FD" "$OUT"; echo "UEFI: $OUT"
