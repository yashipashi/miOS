#!/bin/bash
# CC, CPPFLAGS and CFLAGS may select an SDK. Requires Vulkan headers and glslc.
set -euo pipefail
dir=$(cd "$(dirname "$0")" && pwd)
output=${1:?pass the output executable path}
objects=$(mktemp -d)
trap 'rm -rf "$objects"' EXIT
for stage in vert frag; do
    glslc --target-env=vulkan1.0 -O -mfmt=c "$dir/vulkan-pixel.$stage" -o "$objects/$stage.inc"
done
"${CC:-cc}" ${CPPFLAGS:-} ${CFLAGS:-} -std=c11 -O2 -Wall -Wextra -Werror \
    -I"$objects" "$dir/vulkan-pixel-check.c" ${LDFLAGS:-} -o "$output"
