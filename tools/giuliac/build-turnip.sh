#!/bin/bash
# build-turnip.sh: Mesa's Vulkan driver for the Adreno, for iOS (external/turnip), everything inside this folder
set -euo pipefail
P=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export THEOS=$P/theos IOS=$P/ios27 OBJ=$P/ios27/obj BOARD=giuliac HAKIOS_BOARD=giuliac LLVM=/usr/bin
export EXT=$P/external PIP_CACHE_DIR=$P/external/pip-cache XNUDEPS=${XNUDEPS:-$P/xnu-12377-hakios-deps} PATH=$P/tools:$PATH
nice -n 10 bash "$P/ios-ace5/external/turnip/build.sh"
