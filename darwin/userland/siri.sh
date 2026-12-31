#!/bin/bash
# darwin/userland/siri.sh: libhakios-assistantd.dylib, for assistantd, into $OBJ: it does not wait for fairplayd
# (components/siri/inject_assistantd.c). Siri gets no answer. Called by inj26.sh.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=env.sh
. "$HERE/env.sh"
SIRI=$HERE/../../components/siri
Q=$OBJ/libhakios-assistantd.dylib
$DYN -dynamiclib -install_name /hakios/lib/libhakios-assistantd.dylib -o "$Q" "$SIRI/inject_assistantd.c"
