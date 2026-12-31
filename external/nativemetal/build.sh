#!/bin/bash
# external/nativemetal/build.sh: NativeMetal, Metal straight on the Adreno with no Vulkan between, as the library the Metal plug-in loads for the
# window server and the applications (components/metal/plugin/plugin/HakiosMetalCA.m)
#   -> $OBJ/libhakios-nativemetal.dylib
#
# Sources (fetched): https://github.com/UniXNU/NativeMetal 2ff51c4 (BSD-2-Clause-Patent) with nativemetal-2ff51c4.patch, and the header of its kernel
# interface from https://github.com/UniXNU/Adreno740 9bf9160 (MIT). hakios_adapter.cpp here carries its calls to this kernel's GPU driver.
# After external/turnip/build.sh: NativeMetal takes the shader compiler out of the same Mesa.
set -euo pipefail
export DARWIN_LD=/nonexistent-use-lld    # (linked by LLVM below: pac_strip() then makes the arm64 file arm64e)
# shellcheck source=../lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/../lib.sh"
HERE=$EXT_DIR/nativemetal; NM=$EXT/nativemetal; O=$NM/obj; M=$EXT/turnip/mesa; BD=$EXT/turnip/build/tu
ext_need sdk git cargo
[ -d "$BD/src/freedreno" ] || ext_die "no Mesa in $EXT/turnip: external/turnip/build.sh first"
ext_git https://github.com/UniXNU/NativeMetal.git 2ff51c48d99817a3ae586108388e8a3af4cd219b "$NM/src" "$HERE/nativemetal-2ff51c4.patch"
ext_git https://github.com/UniXNU/Adreno740.git 9bf9160945029173f2c64a688f8caed8d74927c5 "$NM/adreno740"
export CARGO_TARGET_DIR=$NM/target
rm -rf "$O"; mkdir -p "$O"; cd "$NM/src"
CXX=("$LLVM/clang++" -target arm64-apple-ios16.0 -isysroot "$SDK" -std=c++20 -Wno-everything
	-Icpp/air-to-nir/include -Icpp/pm4-a740/include -Icpp/compiler-shim/include -Ischema/include)
MESA=(-DNM_AIR_HAS_MESA=1 -DNM_COMPILER_HAS_MESA=1 -DHAVE_FUNC_ATTRIBUTE_PACKED=1 -DNDEBUG -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0
	-DHAVE_PTHREAD=1 -DHAVE_TIMESPEC_GET=1 -DHAVE_STRUCT_TIMESPEC=1 -Icpp/air-to-nir/src -I"$M/include")
for d in src src/compiler src/compiler/nir src/freedreno src/freedreno/ir3 src/freedreno/common; do MESA+=(-I"$M/$d" -I"$BD/$d"); done
MESA+=(-I"$BD/src/freedreno/registers" -I"$BD/src/freedreno/registers/adreno")
PM4=(); while IFS= read -r d; do PM4+=(-I"$d"); done < <(find cpp/pm4-a740/third_party -maxdepth 3 -type d)
one() { local n=$1; shift; "${CXX[@]}" "$@" -o "$O/$n.o" 2> "$O/$n.err" || echo "$n: $(grep -m2 'error:' "$O/$n.err" | cut -c1-240)" >> "$O/failed"; }
one front -O2 -fobjc-arc -fblocks -ferror-limit=0 -x objective-c++ -include "$HERE/metal_names.h" -Iobjc/NativeAdrenoMetalV2 -c objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm &
one adapter -O2 -I"$NM/adreno740" -c "$HERE/hakios_adapter.cpp" &
for f in cpp/air-to-nir/src/*.cpp cpp/compiler-shim/src/*.cpp; do one "$(basename "$f" .cpp)" -O2 "${MESA[@]}" -c "$f" & done
for f in cpp/pm4-a740/src/*.cpp; do one "pm4_$(basename "$f" .cpp)" -O2 "${PM4[@]}" -c "$f" & done
wait
[ ! -s "$O/failed" ] || { cat "$O/failed" >&2; ext_die "NativeMetal did not compile ($O/*.err)"; }
cargo build --release --target aarch64-apple-ios -p native-metal-v2-ffi > "$O/cargo.log" 2>&1 || { grep -m3 '^error' "$O/cargo.log" >&2; ext_die "its Rust core did not build ($O/cargo.log)"; }
A=(); for a in libfreedreno_ir3.a libir3encode.a libir3decode.a libisaspec.a libnir.a libvtn.a libcompiler.a libmesa_util.a libblake3.a libmesa_util_c11.a \
	libmesa_util_simd.a libfreedreno_common.a; do f=$(find "$BD" -name "$a" | head -1); [ -z "$f" ] || A+=("$f"); done
# shellcheck disable=SC2016
"$LLVM/clang" -target arm64-apple-ios16.0 -isysroot "$SDK" -fuse-ld=lld -Wl,--error-limit=0 -Wl,-dead_strip \
	'-Wl,-U,_OBJC_CLASS_$_MTLFunctionReflection' '-Wl,-U,_OBJC_METACLASS_$_MTLFunctionReflection' "$O"/*.o "$CARGO_TARGET_DIR/aarch64-apple-ios/release/libnative_metal_v2_ffi.a" "${A[@]}" \
	-framework Foundation -framework Metal -framework IOKit -framework IOSurface -framework QuartzCore -framework CoreFoundation -framework CoreGraphics \
	-lobjc -lc++ -lz -dynamiclib -Wl,-install_name,/hakios/lib/libhakios-nativemetal.dylib '-Wl,-exported_symbol,_OBJC_CLASS_$_NativeAdrenoMetalDevice' \
	-o "$NM/libhakios-nativemetal.dylib" 2> "$O/link.err" || { grep -oE 'undefined symbol: .*|error: .*' "$O/link.err" | sort -u | head -20 >&2; ext_die "NativeMetal did not link ($O/link.err)"; }
L=$OBJ/libhakios-nativemetal.dylib
"$LLVM/llvm-strip" -x "$NM/libhakios-nativemetal.dylib" -o "$L"
pac_strip "$L"; "$LDID" -S "$L"
echo "  NativeMetal: $L ($(stat -c %s "$L") bytes)"
