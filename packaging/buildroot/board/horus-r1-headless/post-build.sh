#!/bin/sh
set -eu

board=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
target=$(realpath -e -- "$1")
test "$target" != /
test -d "${SBK_R1_MODULES:?}/6.1.118"
test -f "$SBK_R1_MODULES/6.1.118/modules.dep"
test ! -L "$target/usr" && test ! -L "$target/usr/lib"
test ! -L "$target/usr/lib/modules"
install -d "$target/usr/lib/modules"
rsync -a --no-owner --no-group "$SBK_R1_MODULES/" "$target/usr/lib/modules/"

# The OS state, serial console and lab access policy are shared with R2.
exec sh "$board/../sbk-edge-horus/post-build.sh" "$target"
