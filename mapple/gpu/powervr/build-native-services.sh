#!/bin/bash
# Build the ELF-free BSD Services check using the same generated headers as PVRKM.
set -euo pipefail
if [[ $# != 2 ]]; then
    echo "usage: $0 (macosx|iphoneos) OUTPUT" >&2
    exit 2
fi
case "$1" in
    macosx) minimum=-mmacosx-version-min=13 ;;
    iphoneos) minimum=-miphoneos-version-min=16 ;;
    *) echo "unsupported SDK: $1" >&2; exit 2 ;;
esac
source_dir=$(cd "$(dirname "$0")" && pwd)
pvr="$source_dir/../../../kernel/mediatek/common/gpu/pvr"
includes=()
while IFS= read -r directory; do
    includes+=("-I$pvr/$directory")
done < "$pvr/xnu/ddk_includes.txt"
xcrun --sdk "$1" clang -arch arm64 "$minimum" -std=gnu11 -Wall -Wextra -Werror \
    -DPVR_XNU=1 -DSUPPORT_RGX=1 "${includes[@]}" "$source_dir/pvr-services-check.c" -o "$2"
