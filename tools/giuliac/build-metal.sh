#!/bin/bash
# build-metal.sh: Metal on Vulkan (external/metal2vulkan), then iOS's Metal plug-in (metal27.sh); after build-turnip.sh
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export THEOS=$P/theos IOS=$P/ios27 OBJ=$P/ios27/obj BOARD=giuliac HAKIOS_BOARD=giuliac LLVM=/usr/bin
export EXT=$P/external PIP_CACHE_DIR=$P/external/pip-cache XNUDEPS=${XNUDEPS:-$P/xnu-12377-hakios-deps}
export RUSTUP_HOME=$P/rust/rustup CARGO_HOME=$P/rust/cargo PATH=$P/rust/cargo/bin:$P/tools:$PATH
[ "${1:-}" = plugin ] || nice -n 10 bash "$P/ios-ace5/external/metal2vulkan/build.sh"
nice -n 10 bash "$P/ios-ace5/darwin/userland/metal27.sh"
