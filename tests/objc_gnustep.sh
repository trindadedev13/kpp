#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Aquiles Trindade
#
# The Objective-C test in Linux. libobjc2 has the API of Apple's runtime (objc_msgSend, ARC), and
# GNUstep has Foundation. Needs clang:
#
#     tests/objc_gnustep.sh path/to/kpp <libobjc2 prefix> <gnustep-base include> <gnustep-base lib>
set -eu
kpp=$1 objc=$2 include=$3 lib=$4
here=$(cd "$(dirname "$0")" && pwd)
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

"${CLANG:-clang}" -fobjc-runtime=gnustep-2.0 -fobjc-arc -fblocks -fexceptions -fobjc-exceptions \
    -fconstant-string-class=NSConstantString -D_NATIVE_OBJC_EXCEPTIONS -DGNUSTEP \
    -DGNUSTEP_BASE_LIBRARY=1 -I"$objc/include" -I"$include" -w -shared -fPIC -fuse-ld=lld \
    -o "$dir/libobjclib.so" "$here/native/objclib.m" \
    "$lib/libgnustep-base.so" "$objc/lib/libobjc.so"
LD_LIBRARY_PATH="$objc/lib:$lib" "$kpp" -I "$dir" "$here/native/objc.kpp"
echo "objc ok"
